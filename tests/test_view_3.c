// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for view layout, item geometry/sorting/grouping, tags, SID/tracker/movie audio/text/Short,
// media presentation, other screen, Commodore 64, and Explore/Faces views (ported from test_view.cpp lines
// 7927-11847).

#include "test_runner.h"

#include "app_command_ids.h"
#include "app_commands.h"
#include "app_icons.h"
#include "app_settings.h"
#include "app_sidebar.h"
#include "app_text.h"
#include "app_text_ids.h"
#include "app_toolbar.h"
#include "av_format.h"
#include "av_sid.h"
#include "av_tracker.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "ui_document.h"
#include "lib64/host/session.h"
#include "lib64/listing.h"
#include "lib64/roms.h"
#include "lib64/sid_render.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/test_host.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/sys/console.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "app.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"
#include "libdesktop/ui/controls.h"
#include "model.h"
#include "model_dates.h"
#include "model_display.h"
#include "model_explore.h"
#include "model_index.h"
#include "model_items.h"
#include "model_location.h"
#include "model_movie.h"
#include "model_property.h"
#include "model_related.h"
#include "model_search.h"
#include "model_tags.h"
#include "model_zoom.h"
#include "test.h"
#include "test_fixtures.h"
#include "ui_c64.h"
#include "ui_controls.h"
#include "ui_elements.h"
#include "ui_music.h"
#include "libdesktop/draw/list.h"
#include "ui_sid.h"
#include "ui_tracker.h"
#include "ui_view.h"
#include "util_zip.h"
#include "view_explore.h"
#include "view_faces.h"
#include "view_items.h"
#include "view_list.h"
#include "view_locate.h"
#include "view_media.h"
#include "view_movie.h"
#include "view_movie_audio.h"
#include "view_selector.h"
#include "view_tag_review.h"
#include "view_tags.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Static helpers ------------------------------------------------------------------------------------------ */

static inline int32_t rect_w(ld_rect r)
{
	return r.right - r.left;
}

static inline int32_t rect_h(ld_rect r)
{
	return r.bottom - r.top;
}

static inline bool rect_contains_pt(ld_rect r, ld_point pt)
{
	return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
}

static dd_string scan_file_tags_str(df_files* ff, dd_string path, dd_slice_u8 out)
{
	df_file_scan_result sr = df_files_scan_file(ff, path, false, df_files_file_type_from_name(path), df_string_empty(),
	                                            (ld_size){0, 0}, LF_SCAN_INTENT_INDEX, false);
	df_item_metadata md;
	memset(&md, 0, sizeof md);
	df_file_scan_result_to_props(&sr, &md);
	df_tag_set ts;
	df_tag_set_init(&ts);
	(void)df_tag_set_parse(&ts, df_interned_text(md.tags));
	const dd_string res = df_tag_set_to_string(&ts, df_cs(" "), false, out);
	df_tag_set_free(&ts);
	df_file_scan_result_free(&sr);
	return res;
}

static int64_t make_utc_date(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second)
{
	txt_day d = {year, month, day, hour, minute, second};
	return (int64_t)txt_date_from_day(d).intervals;
}

static dd_string path_combine(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

static df_index_folder* make_single_file_folder(dd_string folder_path, dd_string name, const df_item_metadata* md,
                                                uint64_t size)
{
	df_index_folder* folder = df_index_folder_make(1, 0);
	if (folder == NULL)
	{
		return NULL;
	}
	folder->path = df_intern(folder_path);
	folder->name = df_intern(sys_path_file_name(folder_path));
	df_index_file* files = df_index_folder_files_to_fill(folder);
	files[0].name = df_interned_of(name);
	files[0].ft = df_files_file_type_from_name(df_interned_text(files[0].name));
	files[0].size = size;
	if (md != NULL)
	{
		files[0].has_metadata = true;
		files[0].metadata = *md;
	}
	df_index_file_calc_search_presence(&files[0]);
	df_index_folder_reset_search_presence(folder);
	return folder;
}

static dd_status add_test_item_to_set(df_item_set* set, dd_string folder_path, dd_string name,
                                      const df_item_metadata* md, uint64_t size)
{
	df_index_folder* folder = make_single_file_folder(folder_path, name, md, size);
	if (folder == NULL)
	{
		return DD_NO_MEMORY;
	}
	df_item item;
	df_item_init_file(&item, folder, &folder->files[0]);
	const dd_status st = df_item_set_add(set, &item);
	df_index_folder_release(folder);
	return st;
}

static dd_status make_thumbnail_test_item(df_item* out_item, df_index_folder** out_folder, dd_string name,
                                          const df_image* thumbnail)
{
	df_index_folder* folder = make_single_file_folder(df_cs("c:"), name, NULL, 0);
	if (folder == NULL)
	{
		return DD_NO_MEMORY;
	}
	df_item_init_file(out_item, folder, &folder->files[0]);
	df_item_refresh_layout_dims(out_item, NULL, thumbnail);
	*out_folder = folder;
	return DD_OK;
}

static void set_test_display(df_test_fixture* fx, df_display_state* display)
{
	if (fx->state.display != display)
	{
		df_display_state_release(fx->state.display);
		(void)df_display_state_retain(display);
		fx->state.display = display;
	}
}

static void select_test_item_in_state(df_test_fixture* fx, df_display_state* display, const df_item* item)
{
	display->item1_key = item->key;
	df_item_set set;
	df_item_set_init(&set);
	(void)df_item_set_add(&set, item);
	dd_view_string empty_sel = {NULL, 0};
	df_view_state_append_items(&fx->state, &set, empty_sel, true, true);
	df_item_set_free(&set);
	df_view_state_select_item(&fx->state, item->key, false, false, false);
	df_view_state_update_selection(&fx->state);
}

static void select_new_test_item(df_test_fixture* fx, df_display_state* display, dd_string folder, dd_string name,
                                 const df_item_metadata* md, uint64_t size)
{
	df_item_set set;
	df_item_set_init(&set);
	(void)add_test_item_to_set(&set, folder, name, md, size);
	const df_item* added = df_item_set_at(&set, 0);
	const uint64_t key = added != NULL ? added->key : 0;
	display->item1_key = key;
	dd_view_string empty_sel = {NULL, 0};
	df_view_state_append_items(&fx->state, &set, empty_sel, true, true);
	df_item_set_free(&set);
	if (key != 0)
	{
		df_view_state_select_item(&fx->state, key, false, false, false);
	}
	df_view_state_update_selection(&fx->state);
}

static void load_item_into_index(df_index_state* index, dd_string path)
{
	const dd_string folder_path = sys_path_folder(path);
	const df_validate_folder_result v = df_index_state_validate_folder(index, folder_path, true, sys_utc_now());
	if (v.folder != NULL)
	{
		const df_index_file* file = df_index_folder_find_file(v.folder, sys_path_file_name(path));
		if (file != NULL)
		{
			df_item item;
			df_item_init_file(&item, v.folder, file);
			df_index_state_scan_listed_item(index, &item, false, true);
		}
		df_index_folder_release(v.folder);
	}
}

static dd_string listing_order_names(const df_listing* listing, dd_slice_u8 out)
{
	char buf[DF_MESSAGE_CAP];
	size_t pos = 0;
	for (size_t i = 0; i < listing->order.count; ++i)
	{
		const df_item* item = df_listing_at_order(listing, i);
		if (item == NULL)
		{
			continue;
		}
		if (i > 0 && pos < sizeof buf - 1)
		{
			buf[pos++] = ',';
		}
		const size_t avail = sizeof buf - 1 - pos;
		const size_t copy_len = item->name.len < avail ? item->name.len : avail;
		if (copy_len > 0)
		{
			memcpy(buf + pos, item->name.p, copy_len);
			pos += copy_len;
		}
	}
	buf[pos] = '\0';
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, pos));
}

static dd_string group_titles_joined(const df_listing* listing, dd_slice_u8 out)
{
	char buf[DF_MESSAGE_CAP];
	size_t pos = 0;
	for (size_t i = 0; i < listing->groups.count; ++i)
	{
		const df_item_group* g = (const df_item_group*)df_array_at(&listing->groups, i);
		if (i > 0 && pos < sizeof buf - 1)
		{
			buf[pos++] = ',';
		}
		const size_t avail = sizeof buf - 1 - pos;
		const size_t copy_len = g->title.len < avail ? g->title.len : avail;
		if (copy_len > 0)
		{
			memcpy(buf + pos, g->title.p, copy_len);
			pos += copy_len;
		}
	}
	buf[pos] = '\0';
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, pos));
}

static draw_text_cache* create_test_text_cache(dd_test* t, draw_text_host* out_host)
{
	*out_host = draw_test_host();
	draw_text_cache_config cfg;
	memset(&cfg, 0, sizeof cfg);
	cfg.fonts = 32;
	cfg.entries = 256;
	cfg.arena_bytes = 65536;
	cfg.scratch_glyphs = 1024;
	cfg.scratch_lines = 128;
	draw_text_cache* cache = NULL;
	if (!DD_EXPECT_OK(t, draw_text_cache_create(out_host, &cfg, df_alloc(), &cache)))
	{
		return NULL;
	}
	return cache;
}

typedef struct test_c64_texture
{
	const df_image* expected;
	uint64_t key;
	draw_texture_ref ref;
	uint32_t puts;
	uint32_t drops;
	bool matches;
} test_c64_texture;

typedef struct test_ui_host_ctx
{
	draw_text_host text_host;
	draw_text_cache* text_cache;
	dd_arena scratch;
	double now_sec;
	char clipboard[4096];
	size_t clipboard_len;
	uint32_t last_cursor;
	test_c64_texture* c64_texture;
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
	(void)ctx;
	(void)w;
	(void)popup;
	(void)desc;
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

static bool check_frame_block(dd_test* t, ui_window* w, uint32_t slot, ui_view* view, const char* name)
{
	char note[96];
	(void)snprintf(note, sizeof note, "    First show: %s\n", name);
	(void)sys_console_write_text(SYS_STREAM_OUT, df_cs(note), NULL);
	if (!dd_test_expect(t, view != NULL && !ui_view_shown(view), name, __FILE__, __LINE__))
	{
		return false;
	}
	/* A detached block takes the production validator path. No app callback or activation runs. */
	DD_EXPECT_OK(t, ui_window_set_view(w, slot, view, NULL, NULL));
	DD_EXPECT(t, ui_view_shown(view));
	DD_EXPECT_OK(t, ui_window_set_view(w, slot, NULL, NULL, NULL));
	return DD_EXPECT(t, !ui_view_shown(view));
}

/* The title and its chevron fold the same list without replacing its records. */
static void check_sidebar_fold(dd_test* t, ui_view* view)
{
	uint32_t heading = 0;
	uint32_t chevron = 0;
	uint32_t list = 0;
	for (uint32_t i = 0; i < view->count; ++i)
	{
		const ui_def* d = &view->def[i];
		if (d->kind == UI_LABEL && d->label == DF_T_TAGS_TITLE && i > 0)
		{
			heading = d->id;
			chevron = view->def[i - 1].id;
		}
		if (heading != 0 && d->kind == UI_LIST)
		{
			list = d->id;
			break;
		}
	}
	if (!DD_EXPECT(t, heading != 0 && chevron != 0 && list != 0))
	{
		return;
	}
	static const ui_field fields[] = {{.use = UI_USE_KEY, .type = UI_TYPE_U64}};
	uint64_t key = 42;
	ui_list_state* rows = ui_state(view, list);
	const ui_button_state* button = ui_state(view, chevron);
	DD_EXPECT_OK(
		t,
		ui_bind(view, list,
	            (ui_binding){.fields = fields, .field_count = 1, .records = &key, .count = 1, .stride = sizeof key}));
	ui_event press = {.type = UI_EV_PRESS, .id = heading};
	DD_EXPECT_EQ_U64(t, UI_DONE, df_sidebar_fn(NULL, view, &press, NULL));
	DD_EXPECT(t, (rows->control.flags & UI_HIDDEN) != 0 && (button->control.flags & UI_HIDDEN) == 0);
	const uint32_t closed = button->icon;
	press.id = chevron;
	DD_EXPECT_EQ_U64(t, UI_DONE, df_sidebar_fn(NULL, view, &press, NULL));
	DD_EXPECT(t, (rows->control.flags & UI_HIDDEN) == 0 && button->icon != closed);
	DD_EXPECT(t, rows->items.binding.records == &key);
	ui_unbind(view, list);
}

static bool bar_shown(ui_view* view, uint32_t id)
{
	const ui_control* control = ui_state(view, id);
	return (control->flags & UI_HIDDEN) == 0;
}

/* A narrow frame used to lose the menu while keeping the brand's empty width. */
static void check_responsive_bars(dd_test* t)
{
	ui_view* title = df_toolbar_title_view();
	ui_view* status = df_toolbar_status_view();
	const df_view_bars* items = df_view_items_ops.bars(NULL);
	df_toolbar_layout_for_test(items, false, 400);
	DD_EXPECT(t, bar_shown(title, DF_TITLE_BRAND_ICON) && !bar_shown(title, DF_TITLE_BRAND_NAME));
	DD_EXPECT(t, bar_shown(title, DF_TITLE_BACK) && bar_shown(title, DF_TITLE_ADDRESS) &&
	                 bar_shown(title, DF_TITLE_MENU) && bar_shown(title, DF_TITLE_CLOSE));
	DD_EXPECT(t, bar_shown(status, DF_STATUS_PLAYBACK) && bar_shown(status, DF_STATUS_ITEM_FILTER));
	DD_EXPECT(t, !bar_shown(status, DF_STATUS_TOTALS) && !bar_shown(status, DF_STATUS_TOOLS));
	df_toolbar_layout_for_test(items, false, 780);
	DD_EXPECT(t, !bar_shown(title, DF_TITLE_BRAND_NAME) && bar_shown(title, DF_TITLE_FACES));
	df_toolbar_layout_for_test(items, false, 2000);
	DD_EXPECT(t, bar_shown(title, DF_TITLE_BRAND_NAME) && bar_shown(title, DF_TITLE_NEXT_FOLDER));
	DD_EXPECT(t, bar_shown(status, DF_STATUS_TOTALS) && bar_shown(status, DF_STATUS_TOOLS));
	const df_view_bars task = df_task_view_bars((df_bar_entry_view){0});
	df_toolbar_layout_for_test(&task, true, 320);
	DD_EXPECT(t, !bar_shown(title, DF_TITLE_ADDRESS) && bar_shown(title, DF_TITLE_CLOSE_VIEW));
	DD_EXPECT(t, bar_shown(status, DF_STATUS_PROGRESS) && bar_shown(status, DF_STATUS_CANCEL) &&
	                 !bar_shown(status, DF_STATUS_PLAYBACK));
	df_toolbar_layout_for_test(items, false, 2000);
	DD_EXPECT(t, !bar_shown(status, DF_STATUS_PROGRESS) && !bar_shown(status, DF_STATUS_CANCEL));
}

/* The leading lens and zoom pairs must count against the same width as trailing actions. */
static void check_explore_bar(dd_test* t, ui_window* w)
{
	static const ui_slot slot = {.slot = DF_SLOT_STATUS, .dock = UI_FILL};
	ui_window_set_slots(w, (ui_slot_list){&slot, 1});
	ui_view* status = df_toolbar_status_view();
	DD_EXPECT_OK(t, ui_window_set_view(w, DF_SLOT_STATUS, status, NULL, NULL));
	ui_window_resize(w, (ld_size){640, 36}, 1.0f);
	df_view_bars explore = {
		.bottom_leading = {{.command = DF_CMD_EXPLORE_PLACES},
	                       {.command = DF_CMD_EXPLORE_CALENDAR},
	                       {.command = DF_CMD_VIEW_ZOOM_OUT},
	                       {.command = DF_CMD_VIEW_ZOOM_IN}},
		.bottom_leading_count = 4,
		.bottom = {{.command = DF_CMD_OPTIONS}, {.command = DF_CMD_VIEW_HELP}, {.command = DF_CMD_VIEW_CLOSE}},
		.bottom_count = 3,
	};
	df_toolbar_layout_for_test(&explore, false, 640);
	ui_update_view(status);
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 16 * 1024);
	ui_frame frame;
	DD_EXPECT(t, ui_window_frame(w, &arena, &frame));
	const uint32_t ids[] = {DF_STATUS_EXPLORE_PLACES, DF_STATUS_EXPLORE_CALENDAR, DF_STATUS_ZOOM_OUT, DF_STATUS_ZOOM_IN,
	                        DF_STATUS_BOTTOM_REPEAT};
	float edge = 0;
	for (size_t i = 0; i < sizeof ids / sizeof ids[0]; ++i)
	{
		const ui_control* control = ui_state(status, ids[i]);
		const ld_rectf bounds = control->bounds;
		DD_EXPECT(t, bounds.width > 0 && bounds.x >= edge && bounds.x + bounds.width <= 640);
		edge = bounds.x + bounds.width;
	}
	/* Find the first fit without the lenses, independently of the host's font. */
	explore.bottom_leading_count = 0;
	int32_t width = 64;
	for (; width <= 640; width += 16)
	{
		df_toolbar_layout_for_test(&explore, false, (float)width);
		if (df_commands_overflow_list_for_test().len == 0)
		{
			break;
		}
	}
	DD_EXPECT(t, width <= 640);
	explore.bottom_leading_count = 4;
	df_toolbar_layout_for_test(&explore, false, (float)width);
	DD_EXPECT(t, bar_shown(status, DF_STATUS_MORE) && df_commands_overflow_list_for_test().len > 0);
	df_toolbar_layout_for_test(df_view_items_ops.bars(NULL), false, 1000);
	DD_EXPECT_OK(t, ui_window_set_view(w, DF_SLOT_STATUS, NULL, NULL, NULL));
	dd_arena_free(&arena);
}

/* Task panels: a drag belongs to this view, not to the window size or the next task. */
static void check_rename_tools(dd_test* t, ui_window* w, dd_arena* scratch)
{
	df_settings* settings = dd_alloc(t->alloc, sizeof *settings);
	if (!DD_EXPECT(t, settings != NULL))
	{
		return;
	}
	memset(settings, 0, sizeof *settings);
	df_settings_set_test_instance(settings);
	df_settings_set_view_splitter(settings, DF_VIEW_TYPE_RENAME, 340);
	df_settings_set_view_splitter(settings, DF_VIEW_TYPE_IMPORT, 410);
	const df_view_ops* ops = df_frame_view_ops(DF_VIEW_TYPE_RENAME);
	ui_view* view = ops->view();
	ui_window_resize(w, (ld_size){1000, 1400}, 1.0f);
	if (DD_EXPECT_OK(t, ui_window_set_view(w, DF_SLOT_CLIENT, view, ops->fn, NULL)))
	{
		ui_frame frame;
		(void)ui_window_frame(w, scratch, &frame);
		const ui_control* panel = NULL;
		const ui_control* icon = NULL;
		const ui_control* title = NULL;
		const ui_control* text = NULL;
		for (uint32_t i = 0; i < view->count; ++i)
		{
			const ui_def* d = &view->def[i];
			if (d->kind == UI_SCROLL)
			{
				panel = ui_state(view, d->id);
			}
			else if (d->icon == DF_ICON_RENAME)
			{
				icon = ui_state(view, d->id);
			}
			else if (d->label == DF_T_COMMAND_RENAME_FILES)
			{
				title = ui_state(view, d->id);
			}
			else if (d->label == DF_T_RENAME_INFO)
			{
				text = ui_state(view, d->id);
			}
		}
		if (DD_EXPECT(t, panel != NULL && fabsf(panel->bounds.width - 340.0f) < 0.1f))
		{
			DD_EXPECT(t, icon != NULL && title != NULL && text != NULL && icon->bounds.y < 24.0f &&
			                 icon->bounds.x + icon->bounds.width <= title->bounds.x &&
			                 text->bounds.y >= icon->bounds.y + icon->bounds.height &&
			                 text->bounds.x == icon->bounds.x && text->bounds.width > title->bounds.width);
			ui_input in = {.kind = UI_IN_POINTER_DOWN,
			               .via = UI_VIA_POINTER,
			               .button = UI_POINTER_LEFT,
			               .clicks = 1,
			               .at = {panel->bounds.x - 2.0f, 20.0f}};
			(void)ui_window_input(w, &in);
			in.kind = UI_IN_POINTER_MOVE;
			in.at.x -= 60.0f;
			(void)ui_window_input(w, &in);
			in.kind = UI_IN_POINTER_UP;
			(void)ui_window_input(w, &in);
			DD_EXPECT(t, df_settings_view_splitter(settings, DF_VIEW_TYPE_RENAME) == 400);
			DD_EXPECT(t, df_settings_view_splitter(settings, DF_VIEW_TYPE_IMPORT) == 410);
			ui_window_resize(w, (ld_size){480, 900}, 1.0f);
			(void)ui_window_frame(w, scratch, &frame);
			DD_EXPECT(t, panel->bounds.width > 200.0f && panel->bounds.width < 250.0f);
			ui_window_resize(w, (ld_size){1200, 900}, 1.0f);
			(void)ui_window_frame(w, scratch, &frame);
			DD_EXPECT(t, fabsf(panel->bounds.width - 400.0f) < 0.1f);
		}
		DD_EXPECT_OK(t, ui_window_set_view(w, DF_SLOT_CLIENT, NULL, NULL, NULL));
	}
	df_settings_set_test_instance(NULL);
	dd_free(t->alloc, settings, sizeof *settings);
}

static void should_validate_frame_view_definitions_on_first_show(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		return;
	}
	static const ui_slot slots[] = {
		{.slot = DF_SLOT_TITLE, .dock = UI_FILL},   {.slot = DF_SLOT_STATUS, .dock = UI_FILL},
		{.slot = DF_SLOT_SIDEBAR, .dock = UI_FILL}, {.slot = DF_SLOT_STRIP, .dock = UI_FILL},
		{.slot = DF_SLOT_TOOLS, .dock = UI_FILL},   {.slot = DF_SLOT_CLIENT, .dock = UI_FILL},
	};
	const ui_window_config cfg = {
		.host = &host,
		.tables = df_ui_app(),
		.scratch = &hc.scratch,
		.size = {1000, 700},
		.scale = 1.0f,
		.slots = sizeof slots / sizeof slots[0],
	};
	const size_t size = ui_window_size(&cfg);
	uint8_t* const mem = dd_alloc(t->alloc, size);
	ui_window* w = NULL;
	if (DD_EXPECT(t, mem != NULL) && DD_EXPECT_OK(t, ui_window_init(dd_slice_of(mem, size), &cfg, &w)))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, sizeof slots / sizeof slots[0]});
		check_frame_block(t, w, DF_SLOT_TITLE, df_toolbar_title_view(), "Title");
		check_frame_block(t, w, DF_SLOT_STATUS, df_toolbar_status_view(), "Status");
		check_responsive_bars(t);
		if (check_frame_block(t, w, DF_SLOT_SIDEBAR, df_sidebar_view(), "Sidebar"))
		{
			check_sidebar_fold(t, df_sidebar_view());
		}
		check_frame_block(t, w, DF_SLOT_STRIP, df_view_selector_view(), "Selector strip");
		check_frame_block(t, w, DF_SLOT_TOOLS, df_view_faces_panel_view(), "Faces tools");

		/* Explore's getter can initialise settings from the user's known folders. */
		static const struct
		{
			df_view_type type;
			const char* name;
		} modes[] = {
			{DF_VIEW_TYPE_ITEMS, "Items"},   {DF_VIEW_TYPE_MEDIA, "Media"},   {DF_VIEW_TYPE_EDIT, "Edit"},
			{DF_VIEW_TYPE_MOVIE, "Movie"},   {DF_VIEW_TYPE_RENAME, "Rename"}, {DF_VIEW_TYPE_BATCH, "Batch/Convert"},
			{DF_VIEW_TYPE_IMPORT, "Import"}, {DF_VIEW_TYPE_SYNC, "Sync"},     {DF_VIEW_TYPE_LOCATE, "Locate"},
			{DF_VIEW_TYPE_TAGS, "Tags"},     {DF_VIEW_TYPE_FACES, "Faces"},   {DF_VIEW_TYPE_OPTIONS, "Options"},
		};
		for (size_t i = 0; i < sizeof modes / sizeof modes[0]; ++i)
		{
			const df_view_type type = modes[i].type;
			const df_view_ops* const ops = df_frame_view_ops(type);
			if (DD_EXPECT(t, ops != NULL && ops->view != NULL) &&
			    (type != DF_VIEW_TYPE_TAGS || DD_EXPECT(t, !df_tag_review_is_open())))
			{
				const bool detached = check_frame_block(t, w, DF_SLOT_CLIENT, ops->view(), modes[i].name);
				if (detached && type == DF_VIEW_TYPE_LOCATE)
				{
					df_locate_view_reset();
				}
			}
		}
		check_frame_block(t, w, DF_SLOT_CLIENT, df_view_presentation_ops.view(), "Presentation");
		check_rename_tools(t, w, &hc.scratch);
		check_explore_bar(t, w);
		ui_window_close(w);
	}
	dd_free(t->alloc, mem, size);
	test_ui_host_destroy(t, &hc);
}

static bool copy_test_photo(dd_string folder, dd_string name, dd_slice_u8 out_path)
{
	uint8_t src_dir_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string src_dir = df_test_files_folder(dd_slice_of(src_dir_buf, sizeof src_dir_buf));
	const dd_string src = path_combine(src_dir, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string dst = path_combine(folder, name, out_path);
	df_array bytes;
	df_array_init(&bytes, sizeof(uint8_t));
	if (df_test_read_file(src, &bytes) != DD_OK)
	{
		df_array_free(&bytes);
		return false;
	}
	const bool ok = df_test_write_file(dst, df_array_bytes(&bytes));
	df_array_free(&bytes);
	return ok;
}

static bool bar_has_entries(const df_bar_entry* entries, uint32_t count, const df_bar_entry* expected,
                            size_t expected_count)
{
	if ((size_t)count != expected_count)
	{
		return false;
	}
	for (size_t i = 0; i < expected_count; ++i)
	{
		if (entries[i].command != expected[i].command || entries[i].control != expected[i].control)
		{
			return false;
		}
	}
	return true;
}

/* ---- Tests --------------------------------------------------------------------------------------------------- */

// A flex line measures a picture again at the width it has just given it. Holding the picture's longer side to the
// width offered shrank a portrait on that second pass, and a bubble drew it squashed into a square.
static void should_keep_a_pictures_shape_in_a_flex_line(dd_test* t)
{
	const bool kept_rotated = df_setting()->show_rotated;
	df_setting()->show_rotated = true;

	const struct
	{
		ld_size stored;
		dd_orientation orientation;
		int32_t width;
		const char* expected;
		const char* msg;
	} cases_data[] = {
		{{60, 80}, DD_ORIENTATION_TOP_LEFT, 100, "30x40", "a portrait keeps its shape"},
		{{80, 60},
	     DD_ORIENTATION_LEFT_BOTTOM,
	     100,
	     "30x40",
	     "as does one stored on its side, turned as its pixels say"},
		{{80, 60}, DD_ORIENTATION_TOP_LEFT, 100, "40x30", "a landscape keeps its shape"},
		{{60, 80}, DD_ORIENTATION_TOP_LEFT, 15, "15x20", "a portrait wider than the line is as wide as the line"},
	};

	for (size_t i = 0; i < sizeof cases_data / sizeof cases_data[0]; ++i)
	{
		df_image* img = df_image_create(DD_PIXEL_BGRA8, cases_data[i].stored.width, cases_data[i].stored.height);
		if (!DD_EXPECT(t, img != NULL))
		{
			df_setting()->show_rotated = kept_rotated;
			return;
		}
		img->orientation = cases_data[i].orientation;
		const ld_size oriented = dd_orientation_swaps_axes(img->orientation)
		                             ? (ld_size){cases_data[i].stored.height, cases_data[i].stored.width}
		                             : cases_data[i].stored;
		const ld_sizef limit = {(float)(cases_data[i].width < 40 ? cases_data[i].width : 40), 40.0f};
		const double scale = df_calc_thumb_scale((ld_sizef){(float)oriented.width, (float)oriented.height}, limit,
		                                         false);
		const int32_t w = df_round_i32((double)oriented.width * scale);
		const int32_t h = df_round_i32((double)oriented.height * scale);
		char actual[32];
		(void)snprintf(actual, sizeof actual, "%dx%d", w, h);
		df_expect_text_ieq(t, df_cs(cases_data[i].expected), df_cs(actual), cases_data[i].msg, __FILE__, __LINE__);
		df_image_release(img);
	}

	df_setting()->show_rotated = kept_rotated;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Item tile geometry
///////////////////////////////////////////////////////////////////////////////////////////////////

// selection-controls.md: comparison is like with like, decided from stable traits alone.
static void should_limit_comparison_to_like_pairs(dd_test* t)
{
	const df_file_type_ref jpg = df_files_file_type_from_name(df_cs("a.jpg"));
	const df_file_type_ref png = df_files_file_type_from_name(df_cs("b.png"));
	const df_file_type_ref mp4 = df_files_file_type_from_name(df_cs("a.mp4"));
	const df_file_type_ref mp3 = df_files_file_type_from_name(df_cs("a.mp3"));
	const df_file_type_ref txt = df_files_file_type_from_name(df_cs("a.txt"));

	df_expect_bool_eq(t, true, df_can_compare_file_types(jpg, png), "two images compare", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_can_compare_file_types(mp4, mp4), "two previewable videos compare", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_can_compare_file_types(jpg, mp4), "image and video do not compare", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_can_compare_file_types(mp3, mp3), "two audio files compare", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_can_compare_file_types(txt, txt), "two documents do not compare", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_can_compare_file_types(&df_file_type_folder, &df_file_type_folder),
	                  "two folders do not compare", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_can_compare_file_types(NULL, jpg), "an unknown type does not compare", __FILE__,
	                  __LINE__);
}

// A video with embedded cover art draws the cover art on its tile, so the tile has to be the shape
// of the art. Sizing it from the video's own dimensions letterboxed the art inside a frame-shaped
// tile, and the republish that follows every scan pass used to revert it to the video shape.
static void should_shape_the_tile_by_what_it_draws(dd_test* t)
{
	df_item_metadata md;
	memset(&md, 0, sizeof md);
	md.width = 1920;
	md.height = 1080;

	df_index_folder* folder = make_single_file_folder(df_cs("c:"), df_cs("clip.mp4"), &md, 0);
	if (!DD_EXPECT(t, folder != NULL))
	{
		return;
	}

	df_item item;
	df_item_init_file(&item, folder, &folder->files[0]);

	df_expect_u32_eq(t, 1920, item.width, "video width shapes the tile before cover art arrives", __FILE__, __LINE__);
	df_expect_u32_eq(t, 1080, item.height, "video height shapes the tile before cover art arrives", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (item.flags & DF_ITEM_LAYOUT_ASPECT_KNOWN) != 0,
	                  "indexed dimensions are an exact aspect", __FILE__, __LINE__);

	uint8_t dummy[16];
	memset(dummy, 0, sizeof dummy);
	df_encoded_image* cover_art = df_encoded_image_make(dd_view_of(dummy, sizeof dummy), (ld_size){600, 600},
	                                                    DF_IMAGE_FORMAT_JPEG, DD_ORIENTATION_TOP_LEFT);
	if (!DD_EXPECT(t, cover_art != NULL))
	{
		df_index_folder_release(folder);
		return;
	}
	df_item_set_thumbnail(&item, NULL, cover_art, 0);

	df_expect_u32_eq(t, 600, item.width, "cover art width shapes the tile that draws it", __FILE__, __LINE__);
	df_expect_u32_eq(t, 600, item.height, "cover art height shapes the tile that draws it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (item.flags & DF_ITEM_LAYOUT_ASPECT_KNOWN) != 0,
	                  "a cover art aspect is exact, so the tile may justify", __FILE__, __LINE__);

	// scan_items republishes every displayed item on every pass.
	const bool republished = df_item_update(&item, folder, &folder->files[0]);

	df_expect_u32_eq(t, 600, item.width, "a republish does not revert the tile to the video shape", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, republished, "an unchanged republish asks for no layout pass", __FILE__, __LINE__);

	df_item_set_thumbnail(&item, NULL, NULL, 0);
	df_encoded_image_release(cover_art);
	df_index_folder_release(folder);
}

// A thumbnail is a downscaled stand-in, so it may shape a tile whose real aspect is unknown but must
// never earn the row justification that a known aspect does.
static void should_not_justify_a_tile_shaped_by_a_thumbnail(dd_test* t)
{
	df_index_folder* folder = make_single_file_folder(df_cs("c:"), df_cs("unscanned.jpg"), NULL, 0);
	if (!DD_EXPECT(t, folder != NULL))
	{
		return;
	}

	df_item item;
	df_item_init_file(&item, folder, &folder->files[0]);
	df_expect_bool_eq(t, false, (item.flags & DF_ITEM_LAYOUT_ASPECT_KNOWN) != 0, "nothing known before a scan",
	                  __FILE__, __LINE__);

	df_image* thumb = df_image_create(DD_PIXEL_BGRA8, 160, 120);
	if (!DD_EXPECT(t, thumb != NULL))
	{
		df_index_folder_release(folder);
		return;
	}
	df_item_refresh_layout_dims(&item, NULL, thumb);

	df_expect_u32_eq(t, 160, item.width, "the thumbnail stands in for an unknown aspect", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, (item.flags & DF_ITEM_LAYOUT_ASPECT_KNOWN) != 0, "a stand-in aspect is never justified",
	                  __FILE__, __LINE__);

	// The scan lands and the index now knows the real size, which outranks the thumbnail.
	df_item_metadata md;
	memset(&md, 0, sizeof md);
	md.width = 4000;
	md.height = 3000;
	df_index_folder* folder2 = make_single_file_folder(df_cs("c:"), df_cs("unscanned.jpg"), &md, 0);
	if (!DD_EXPECT(t, folder2 != NULL))
	{
		df_image_release(thumb);
		df_index_folder_release(folder);
		return;
	}

	df_expect_bool_eq(t, true, df_item_update(&item, folder2, &folder2->files[0]),
	                  "a newly scanned size asks for a layout pass", __FILE__, __LINE__);
	df_expect_u32_eq(t, 4000, item.width, "the indexed size outranks the thumbnail", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (item.flags & DF_ITEM_LAYOUT_ASPECT_KNOWN) != 0, "the real aspect is now known",
	                  __FILE__, __LINE__);

	df_index_folder_release(folder2);
	df_image_release(thumb);
	df_index_folder_release(folder);
}

// A show plays in season and episode order, a special ahead of its season's first episode; an album in disc and
// track order - whatever the files are named. Unnumbered items follow by name.
static void should_order_shows_and_albums_by_number(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	df_item_set shows;
	df_item_set_init(&shows);
	df_item_metadata md;

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, show, df_interned_of(df_cs("Show")));
	(void)add_test_item_to_set(&shows, df_cs("c:"), df_cs("c.mkv"), &md, 0);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, show, df_interned_of(df_cs("Show")));
	df_test_set_detail(&md, season, 2);
	df_test_set_detail(&md, episode, df_number_pair(1, 0));
	md.kind = DF_MEDIA_KIND_EPISODE;
	(void)add_test_item_to_set(&shows, df_cs("c:"), df_cs("b.mkv"), &md, 0);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, show, df_interned_of(df_cs("Show")));
	df_test_set_detail(&md, season, 1);
	df_test_set_detail(&md, episode, df_number_pair(2, 0));
	md.kind = DF_MEDIA_KIND_EPISODE;
	(void)add_test_item_to_set(&shows, df_cs("c:"), df_cs("a.mkv"), &md, 0);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, show, df_interned_of(df_cs("Show")));
	df_test_set_detail(&md, season, 2);
	df_test_set_detail(&md, episode, df_number_pair(0, 0));
	md.is_special = true;
	md.kind = DF_MEDIA_KIND_EPISODE;
	(void)add_test_item_to_set(&shows, df_cs("c:"), df_cs("m.mkv"), &md, 0);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, show, df_interned_of(df_cs("Show")));
	df_test_set_detail(&md, season, 1);
	df_test_set_detail(&md, episode, df_number_pair(1, 0));
	md.kind = DF_MEDIA_KIND_EPISODE;
	(void)add_test_item_to_set(&shows, df_cs("c:"), df_cs("z.mkv"), &md, 0);

	df_listing listing;
	df_listing_init(&listing);
	for (size_t i = 0; i < df_item_set_count(&shows); ++i)
	{
		const df_item* src = df_item_set_at(&shows, i);
		df_item* dst = (df_item*)df_array_push(&listing.items);
		uint32_t* idx = (uint32_t*)df_array_push(&listing.order);
		if (dst != NULL && idx != NULL)
		{
			*dst = *src;
			*idx = (uint32_t)(listing.items.count - 1);
		}
	}
	df_item_group* sg = (df_item_group*)df_array_push(&listing.groups);
	if (sg != NULL)
	{
		memset(sg, 0, sizeof *sg);
		sg->count = (uint32_t)listing.order.count;
		sg->display = DF_ITEM_GROUP_DISPLAY_ICONS;
	}
	(void)df_item_group_sort(&listing, 0, DF_GROUP_BY_ALBUM_SHOW, DF_SORT_BY_DEF, false, false, NULL);

	uint8_t buf[DF_MESSAGE_CAP];
	df_expect_text_ieq(t, df_cs("z.mkv,a.mkv,m.mkv,b.mkv,c.mkv"),
	                   listing_order_names(&listing, dd_slice_of(buf, sizeof buf)),
	                   "episodes in season order, the special first", __FILE__, __LINE__);
	df_listing_free(&listing);
	df_item_set_free(&shows);

	df_item_set tracks;
	df_item_set_init(&tracks);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, album, df_interned_of(df_cs("Album")));
	df_test_set_detail(&md, disk, df_number_pair(2, 0));
	df_test_set_detail(&md, track, df_number_pair(1, 0));
	(void)add_test_item_to_set(&tracks, df_cs("c:"), df_cs("Sun.mp3"), &md, 0);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, album, df_interned_of(df_cs("Album")));
	df_test_set_detail(&md, disk, df_number_pair(1, 0));
	df_test_set_detail(&md, track, df_number_pair(2, 0));
	(void)add_test_item_to_set(&tracks, df_cs("c:"), df_cs("Rain.mp3"), &md, 0);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, album, df_interned_of(df_cs("Album")));
	df_test_set_detail(&md, disk, df_number_pair(1, 0));
	df_test_set_detail(&md, track, df_number_pair(1, 0));
	(void)add_test_item_to_set(&tracks, df_cs("c:"), df_cs("Wind.mp3"), &md, 0);

	dd_view_string empty_sel = {NULL, 0};
	df_view_state_set_group_order(&fx->state, true, DF_GROUP_BY_ALBUM_SHOW, true, DF_SORT_BY_DEF);
	df_view_state_append_items(&fx->state, &tracks, empty_sel, true, true);
	df_view_state_update_item_groups(&fx->state);

	df_expect_text_ieq(t, df_cs("Wind.mp3,Rain.mp3,Sun.mp3"),
	                   listing_order_names(&fx->state.listing, dd_slice_of(buf, sizeof buf)), "tracks in disc order",
	                   __FILE__, __LINE__);
	df_item_set_free(&tracks);
	df_test_fixture_destroy(fx);
}

// Issue #195 and #271 - name and size each keep their own direction, which turns the items within a group around, a
// tie keeping its names' order; a shuffle and a related search keep their own.
static void should_keep_each_sorts_own_direction(dd_test* t)
{
	struct
	{
		uint8_t buf[DF_MESSAGE_CAP];
		uint8_t shuffled_buf[DF_MESSAGE_CAP];
		uint8_t related_buf[DF_MESSAGE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	const bool names_descending = df_setting()->sort_names_descending;
	const bool sizes_ascending = df_setting()->sort_sizes_ascending;

	df_item_set items;
	df_item_set_init(&items);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("b.jpg"), NULL, 300);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("a10.jpg"), NULL, 100);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("a2.jpg"), NULL, 300);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("c.jpg"), NULL, 200);

	dd_view_string empty_sel = {NULL, 0};
	df_view_state_append_items(&fx->state, &items, empty_sel, true, true);
	df_item_set_free(&items);

	df_setting()->sort_names_descending = false;
	df_setting()->sort_sizes_ascending = false;
	df_view_state_set_group_order(&fx->state, true, DF_GROUP_BY_FILE_TYPE, true, DF_SORT_BY_NAME);
	df_view_state_update_item_groups(&fx->state);
	df_expect_text_ieq(t, df_cs("a2.jpg,a10.jpg,b.jpg,c.jpg"),
	                   listing_order_names(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "names run A to Z", __FILE__, __LINE__);

	(void)df_item_group_sort(&fx->state.listing, 0, DF_GROUP_BY_FILE_TYPE, DF_SORT_BY_SIZE, false, false, NULL);
	df_expect_text_ieq(t, df_cs("a2.jpg,b.jpg,c.jpg,a10.jpg"),
	                   listing_order_names(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "sizes largest first", __FILE__, __LINE__);

	(void)df_item_group_sort(&fx->state.listing, 0, DF_GROUP_BY_SHUFFLE, DF_SORT_BY_NAME, false, false, NULL);
	const dd_string shuffled = listing_order_names(&fx->state.listing,
	                                               dd_slice_of(fixture_scratch->shuffled_buf,
	                                                           sizeof fixture_scratch->shuffled_buf));

	(void)df_item_group_sort(&fx->state.listing, 0, DF_GROUP_BY_RELATED, DF_SORT_BY_SIZE, false, false, NULL);
	const dd_string related = listing_order_names(&fx->state.listing, dd_slice_of(fixture_scratch->related_buf,
	                                                                              sizeof fixture_scratch->related_buf));

	df_setting()->sort_names_descending = true;
	(void)df_item_group_sort(&fx->state.listing, 0, DF_GROUP_BY_FILE_TYPE, DF_SORT_BY_NAME, false, false, NULL);
	df_expect_text_ieq(t, df_cs("c.jpg,b.jpg,a10.jpg,a2.jpg"),
	                   listing_order_names(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "names run Z to A", __FILE__, __LINE__);

	(void)df_item_group_sort(&fx->state.listing, 0, DF_GROUP_BY_FILE_TYPE, DF_SORT_BY_SIZE, false, false, NULL);
	df_expect_text_ieq(t, df_cs("a2.jpg,b.jpg,c.jpg,a10.jpg"),
	                   listing_order_names(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "which leaves the size order as it was", __FILE__, __LINE__);

	df_setting()->sort_sizes_ascending = true;
	(void)df_item_group_sort(&fx->state.listing, 0, DF_GROUP_BY_FILE_TYPE, DF_SORT_BY_SIZE, false, false, NULL);
	df_expect_text_ieq(t, df_cs("a10.jpg,c.jpg,a2.jpg,b.jpg"),
	                   listing_order_names(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "sizes smallest first, a tie by name A to Z", __FILE__, __LINE__);

	(void)df_item_group_sort(&fx->state.listing, 0, DF_GROUP_BY_SIZE, DF_SORT_BY_DEF, false, false, NULL);
	df_expect_text_ieq(t, df_cs("a10.jpg,c.jpg,a2.jpg,b.jpg"),
	                   listing_order_names(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "as a size group's items are with no sort chosen", __FILE__, __LINE__);

	(void)df_item_group_sort(&fx->state.listing, 0, DF_GROUP_BY_SHUFFLE, DF_SORT_BY_NAME, false, false, NULL);
	df_expect_text_ieq(t, shuffled,
	                   listing_order_names(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "a shuffle keeps its own order", __FILE__, __LINE__);

	(void)df_item_group_sort(&fx->state.listing, 0, DF_GROUP_BY_RELATED, DF_SORT_BY_SIZE, false, false, NULL);
	df_expect_text_ieq(t, related,
	                   listing_order_names(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "and a related search its own", __FILE__, __LINE__);

	df_setting()->sort_sizes_ascending = false;
	(void)df_item_group_sort(&fx->state.listing, 0, DF_GROUP_BY_SIZE, DF_SORT_BY_DEF, false, false, NULL);
	df_expect_text_ieq(t, df_cs("a2.jpg,b.jpg,c.jpg,a10.jpg"),
	                   listing_order_names(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "and largest first when it is not ticked", __FILE__, __LINE__);

	df_setting()->sort_names_descending = names_descending;
	df_setting()->sort_sizes_ascending = sizes_ascending;
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Issue #147 and #113 - grouped by Year, Artist or Genre, items fall under what their files state, the artist else
// the album's, and those stating none under Unspecified; Year follows the date direction, and a genre naming two
// links to each.
static void should_group_by_year_artist_and_genre(dd_test* t)
{
	struct
	{
		char expected[DF_MESSAGE_CAP];
		uint8_t buf[DF_MESSAGE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	const bool dates_descending = df_setting()->sort_dates_descending;

	df_item_set items;
	df_item_set_init(&items);
	df_item_metadata md;

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, artist, df_interned_of(df_cs("Queen")));
	df_test_set_detail(&md, genre, df_interned_of(df_cs("Rock; Pop")));
	md.year = 1998;
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("one.mp3"), &md, 0);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, album_artist, df_interned_of(df_cs("Queen")));
	md.year = 2005;
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("two.mp3"), &md, 0);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, artist, df_interned_of(df_cs("ABBA")));
	df_test_set_detail(&md, genre, df_interned_of(df_cs("Pop")));
	md.year = 2005;
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("three.mp3"), &md, 0);

	memset(&md, 0, sizeof md);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("four.jpg"), &md, 0);

	dd_view_string empty_sel = {NULL, 0};
	df_view_state_append_items(&fx->state, &items, empty_sel, true, true);
	df_item_set_free(&items);

	const dd_string unspecified = df_tt(DF_T_GROUP_TITLE_UNSPECIFIED);

	df_view_state_set_group_order(&fx->state, true, DF_GROUP_BY_ARTIST, false, DF_SORT_BY_DEF);
	df_view_state_update_item_groups(&fx->state);
	(void)snprintf(fixture_scratch->expected, sizeof fixture_scratch->expected, "ABBA,Queen,%.*s", (int)unspecified.len,
	               (const char*)unspecified.p);
	df_expect_text_ieq(t, df_cs(fixture_scratch->expected),
	                   group_titles_joined(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "by artist, else the album's artist", __FILE__, __LINE__);
	if (DD_EXPECT(t, fx->state.listing.groups.count >= 2))
	{
		const df_item_group* queen = (const df_item_group*)df_array_at(&fx->state.listing.groups, 1);
		df_expect_u32_eq(t, 2, queen->count, "an artist's own and its album's together", __FILE__, __LINE__);
	}

	df_view_state_set_group_order(&fx->state, true, DF_GROUP_BY_GENRE, false, DF_SORT_BY_DEF);
	df_view_state_update_item_groups(&fx->state);
	(void)snprintf(fixture_scratch->expected, sizeof fixture_scratch->expected, "Pop,Rock; Pop,%.*s",
	               (int)unspecified.len, (const char*)unspecified.p);
	df_expect_text_ieq(t, df_cs(fixture_scratch->expected),
	                   group_titles_joined(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "by genre, each named in a file naming two", __FILE__, __LINE__);

	df_setting()->sort_dates_descending = true;
	df_view_state_set_group_order(&fx->state, true, DF_GROUP_BY_YEAR, false, DF_SORT_BY_DEF);
	df_view_state_update_item_groups(&fx->state);
	(void)snprintf(fixture_scratch->expected, sizeof fixture_scratch->expected, "2005,1998,%.*s", (int)unspecified.len,
	               (const char*)unspecified.p);
	df_expect_text_ieq(t, df_cs(fixture_scratch->expected),
	                   group_titles_joined(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "by Year, newest first", __FILE__, __LINE__);

	df_setting()->sort_dates_descending = false;
	df_view_state_update_item_groups(&fx->state);
	(void)snprintf(fixture_scratch->expected, sizeof fixture_scratch->expected, "1998,2005,%.*s", (int)unspecified.len,
	               (const char*)unspecified.p);
	df_expect_text_ieq(t, df_cs(fixture_scratch->expected),
	                   group_titles_joined(&fx->state.listing,
	                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
	                   "or oldest first, as dates are", __FILE__, __LINE__);

	df_setting()->sort_dates_descending = dates_descending;
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Issue #271 - grouped by size, the groups and the items in them run largest first unless Show smallest items first
// is ticked, as a sort by size does.
static void should_group_by_size_in_the_size_direction(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	const bool sizes_ascending = df_setting()->sort_sizes_ascending;

	df_item_set items;
	df_item_set_init(&items);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("big.jpg"), NULL, 5000000);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("tiny.jpg"), NULL, 700);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("mid.jpg"), NULL, 400000);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("tiny2.jpg"), NULL, 800);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("empty.jpg"), NULL, 0);

	dd_view_string empty_sel = {NULL, 0};
	df_view_state_append_items(&fx->state, &items, empty_sel, true, true);
	df_item_set_free(&items);

	uint8_t buf[DF_MESSAGE_CAP];
	df_setting()->sort_sizes_ascending = false;
	df_view_state_set_group_order(&fx->state, true, DF_GROUP_BY_SIZE, false, DF_SORT_BY_DEF);
	df_view_state_update_item_groups(&fx->state);
	df_expect_size_eq(t, 4, fx->state.listing.groups.count,
	                  "the two small items share a group, and a file of no size has its own", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("big.jpg,mid.jpg,tiny2.jpg,tiny.jpg,empty.jpg"),
	                   listing_order_names(&fx->state.listing, dd_slice_of(buf, sizeof buf)),
	                   "largest first, the groups and the items in them, with the file of no size last", __FILE__,
	                   __LINE__);

	df_setting()->sort_sizes_ascending = true;
	df_view_state_update_item_groups(&fx->state);
	df_expect_text_ieq(t, df_cs("tiny.jpg,tiny2.jpg,mid.jpg,big.jpg,empty.jpg"),
	                   listing_order_names(&fx->state.listing, dd_slice_of(buf, sizeof buf)),
	                   "and smallest first when it is ticked, the file of no size last still", __FILE__, __LINE__);

	df_setting()->sort_sizes_ascending = sizes_ascending;
	df_test_fixture_destroy(fx);
}

// A detail group is headed by its columns, which sort that group alone - its own way first, then the other - and
// size their columns, the name taking up the room; a sort from the toolbar sets the headings' sorts aside.
static void should_sort_and_size_a_detail_group_from_its_headings(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	df_group_key audio;
	memset(&audio, 0, sizeof audio);
	audio.type = DF_GROUP_KEY_AUDIO;

	df_group_key other;
	memset(&other, 0, sizeof other);
	other.type = DF_GROUP_KEY_OTHER;

	df_item_set items;
	df_item_set_init(&items);
	df_item_metadata md;

	memset(&md, 0, sizeof md);
	md.duration = 30;
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("b.mp3"), &md, 30000);
	memset(&md, 0, sizeof md);
	md.duration = 200;
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("c.mp3"), &md, 200000);
	memset(&md, 0, sizeof md);
	md.duration = 90;
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("a.mp3"), &md, 90000);

	dd_view_string empty_sel = {NULL, 0};
	df_view_state_set_group_order(&fx->state, true, DF_GROUP_BY_FILE_TYPE, true, DF_SORT_BY_NAME);
	df_view_state_append_items(&fx->state, &items, empty_sel, true, true);
	df_item_set_free(&items);
	df_view_state_update_item_groups(&fx->state);

	if (!DD_EXPECT(t, fx->state.listing.groups.count > 0))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	audio = ((const df_item_group*)df_array_at(&fx->state.listing.groups, 0))->key;

	uint8_t buf[DF_MESSAGE_CAP];
	df_expect_text_ieq(t, df_cs("a.mp3,b.mp3,c.mp3"),
	                   listing_order_names(&fx->state.listing, dd_slice_of(buf, sizeof buf)),
	                   "the toolbar's order until a heading is clicked", __FILE__, __LINE__);

	df_expect_bool_eq(t, false, df_view_state_take_items_scroll_hold(&fx->state),
	                  "a rebuild keeps the middle row where it is", __FILE__, __LINE__);

	df_view_state_sort_detail_group(&fx->state, &audio, DF_DETAIL_COLUMN_DURATION, false);
	df_expect_bool_eq(t, true, df_view_state_take_items_scroll_hold(&fx->state),
	                  "but one for a heading's sort keeps the listing's place instead", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_state_take_items_scroll_hold(&fx->state), "for that rebuild alone", __FILE__,
	                  __LINE__);
	const df_detail_group_choice* audio_choice = df_view_state_detail_choice(&fx->state, &audio);
	df_expect_i32_eq(t, (int32_t)DF_DETAIL_COLUMN_DURATION, audio_choice != NULL ? audio_choice->sort_column : -1,
	                 "a heading answers a click", __FILE__, __LINE__);
	const df_detail_group_choice* other_choice = df_view_state_detail_choice(&fx->state, &other);
	df_expect_i32_eq(t, -1, other_choice != NULL ? other_choice->sort_column : -1,
	                 "and only the group whose heading it is", __FILE__, __LINE__);
	df_view_state_update_item_groups(&fx->state);
	df_expect_text_ieq(t, df_cs("c.mp3,a.mp3,b.mp3"),
	                   listing_order_names(&fx->state.listing, dd_slice_of(buf, sizeof buf)),
	                   "a length sorts longest first", __FILE__, __LINE__);

	df_view_state_sort_detail_group(&fx->state, &audio, DF_DETAIL_COLUMN_DURATION, false);
	(void)df_view_state_take_items_scroll_hold(&fx->state);
	df_view_state_update_item_groups(&fx->state);
	df_expect_text_ieq(t, df_cs("b.mp3,a.mp3,c.mp3"),
	                   listing_order_names(&fx->state.listing, dd_slice_of(buf, sizeof buf)),
	                   "a second click sorts the other way", __FILE__, __LINE__);
	df_view_state_update_item_groups(&fx->state);
	df_expect_text_ieq(t, df_cs("b.mp3,a.mp3,c.mp3"),
	                   listing_order_names(&fx->state.listing, dd_slice_of(buf, sizeof buf)),
	                   "a group built again for the same key keeps its sort", __FILE__, __LINE__);

	df_view_state_sort_detail_group(&fx->state, &audio, DF_DETAIL_COLUMN_DURATION, false);
	(void)df_view_state_take_items_scroll_hold(&fx->state);
	df_view_state_update_item_groups(&fx->state);
	df_expect_text_ieq(t, df_cs("a.mp3,b.mp3,c.mp3"),
	                   listing_order_names(&fx->state.listing, dd_slice_of(buf, sizeof buf)),
	                   "and a third gives the group back the toolbar's order", __FILE__, __LINE__);
	df_expect_i32_eq(t, -1, df_view_state_detail_choice(&fx->state, &audio)->sort_column,
	                 "with no heading's sort shown", __FILE__, __LINE__);

	df_view_state_sort_detail_group(&fx->state, &audio, DF_DETAIL_COLUMN_DURATION, false);
	(void)df_view_state_take_items_scroll_hold(&fx->state);
	df_view_state_sort_detail_group(&fx->state, &audio, DF_DETAIL_COLUMN_DURATION, false);
	(void)df_view_state_take_items_scroll_hold(&fx->state);
	df_view_state_update_item_groups(&fx->state);
	df_expect_text_ieq(t, df_cs("b.mp3,a.mp3,c.mp3"),
	                   listing_order_names(&fx->state.listing, dd_slice_of(buf, sizeof buf)),
	                   "a fourth click starts again from the column's own way", __FILE__, __LINE__);

	df_view_state_size_detail_column(&fx->state, &audio, DF_DETAIL_COLUMN_DURATION, 120.0);
	df_expect_f64_eq(t, 120.0, df_view_state_detail_choice(&fx->state, &audio)->widths[DF_DETAIL_COLUMN_DURATION],
	                 "dragged towards the name, the column widens", __FILE__, __LINE__);
	df_view_state_size_detail_column(&fx->state, &audio, DF_DETAIL_COLUMN_DURATION, 0.0);
	df_expect_f64_eq(t, 0.0, df_view_state_detail_choice(&fx->state, &audio)->widths[DF_DETAIL_COLUMN_DURATION],
	                 "a double-click fits it to what it holds again", __FILE__, __LINE__);

	df_view_state_set_group_order(&fx->state, false, DF_GROUP_BY_FILE_TYPE, true, DF_SORT_BY_NAME);
	df_view_state_update_item_groups(&fx->state);
	df_expect_text_ieq(t, df_cs("a.mp3,b.mp3,c.mp3"),
	                   listing_order_names(&fx->state.listing, dd_slice_of(buf, sizeof buf)),
	                   "a sort from the toolbar is every group's", __FILE__, __LINE__);
	df_expect_i32_eq(t, -1, df_view_state_detail_choice(&fx->state, &audio)->sort_column,
	                 "and sets the headings' sorts aside", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// docs/product.md#application-structure: a detail group's headings open a menu of its columns, each ticked while it is
// shown; one hidden there leaves every details list of that type until it is shown again or the columns are reset (#275).
static void should_hide_a_details_column_from_its_headings(dd_test* t)
{
	char saved[DF_LINE_CAP];
	df_text_copy(dd_slice_of(saved, sizeof saved), df_cs(df_setting()->detail_columns));
	df_setting()->detail_columns[0] = '\0';

	const uint32_t audio = 1u << DF_DETAIL_TYPE_AUDIO;
	const uint32_t photo = 1u << DF_DETAIL_TYPE_PHOTO;
	const uint32_t size = df_detail_column_bit(DF_DETAIL_COLUMN_FILE_SIZE);
	const uint32_t bitrate = df_detail_column_bit(DF_DETAIL_COLUMN_BITRATE);
	const uint32_t audio_default = df_shown_detail_columns(audio);
	const uint32_t photo_default = df_shown_detail_columns(photo);

	df_show_detail_column(audio, DF_DETAIL_COLUMN_FILE_SIZE, false);
	df_show_detail_column(audio, DF_DETAIL_COLUMN_BITRATE, true);
	df_show_detail_column(audio, DF_DETAIL_COLUMN_TITLE, false);
	DD_EXPECT_EQ_U64(t, (audio_default & ~size) | bitrate, df_shown_detail_columns(audio));
	DD_EXPECT_EQ_U64(t, photo_default, df_shown_detail_columns(photo));
	DD_EXPECT_EQ_U64(t, audio_default | bitrate | photo_default, df_shown_detail_columns(audio | photo));
	DD_EXPECT_STR(t, "audio -size +bitrate", df_cs(df_setting()->detail_columns));

	df_show_detail_column(photo, DF_DETAIL_COLUMN_SIDECARS, true);
	df_reset_detail_columns(audio);
	DD_EXPECT_EQ_U64(t, audio_default, df_shown_detail_columns(audio));
	DD_EXPECT_STR(t, "photo +sidecars", df_cs(df_setting()->detail_columns));

	/* The longest choice, every column of every type changed, fits the setting. */
	for (uint32_t type = 0; type < DF_DETAIL_TYPE_COUNT; ++type)
	{
		df_reset_detail_columns(1u << type);
		const uint32_t shown = df_shown_detail_columns(1u << type);
		for (int32_t i = 0; i < DF_DETAIL_COLUMN_COUNT; ++i)
		{
			const df_detail_column column = (df_detail_column)i;
			df_show_detail_column(1u << type, column, (shown & df_detail_column_bit(column)) == 0);
		}
	}
	DD_EXPECT_EQ_U64(t, 0,
	                 df_shown_detail_columns(audio) & audio_default & ~df_detail_column_bit(DF_DETAIL_COLUMN_TITLE));

	df_text_copy(dd_slice_of(df_setting()->detail_columns, sizeof df_setting()->detail_columns), df_cs(saved));
}

// The item under the pointer is marked at once: a fade trails a pointer moving down a list.
static void should_mark_the_hovered_item_at_once(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	df_item_set items;
	df_item_set_init(&items);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("first.mp3"), NULL, 0);
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("second.mp3"), NULL, 0);

	dd_view_string empty_sel = {NULL, 0};
	df_view_state_append_items(&fx->state, &items, empty_sel, true, true);
	df_item_set_free(&items);
	df_view_state_update_item_groups(&fx->state);

	const df_item* first = df_listing_at_order(&fx->state.listing, 0);
	const df_item* second = df_listing_at_order(&fx->state.listing, 1);
	if (!DD_EXPECT(t, first != NULL && second != NULL))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	(void)df_frame_take_invalid_view();
	df_view_state_hover_item(&fx->state, first->key, true);
	df_expect_u64_eq(t, first->key, fx->state.hover_key, "the hovered item is marked the moment the pointer arrives",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, true, "with no fade to wait for", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (df_frame_take_invalid_view() & DF_VIEW_INVALID_VIEW_REDRAW) != 0,
	                  "and the view repaints to show it", __FILE__, __LINE__);

	df_view_state_hover_item(&fx->state, second->key, true);
	df_expect_bool_eq(t, true, fx->state.hover_key != first->key, "the item left is unmarked at once", __FILE__,
	                  __LINE__);
	df_expect_u64_eq(t, second->key, fx->state.hover_key, "as the next is marked", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, true, "neither fades", __FILE__, __LINE__);

	df_view_state_hover_item(&fx->state, second->key, false);
	df_expect_u64_eq(t, 0, fx->state.hover_key, "and the last when the pointer leaves", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// Play goes on to the show's next episode by season and number: not to another copy of the one that ended, as the
// 1080p file kept beside the 720p one is.
static void should_play_on_to_the_next_episode(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	df_item_set items;
	df_item_set_init(&items);
	df_item_metadata md;

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, show, df_interned_of(df_cs("Show")));
	df_test_set_detail(&md, season, 1);
	df_test_set_detail(&md, episode, df_number_pair(5, 0));
	md.kind = DF_MEDIA_KIND_EPISODE;
	df_date_pack_add_utc(&md.dates, DF_DATE_SOURCE_FILE_CREATED, make_utc_date(2020, 1, 1, 0, 0, 0));
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("Show.S01E05.720p.mkv"), &md, 0);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, show, df_interned_of(df_cs("Show")));
	df_test_set_detail(&md, season, 1);
	df_test_set_detail(&md, episode, df_number_pair(5, 0));
	md.kind = DF_MEDIA_KIND_EPISODE;
	df_date_pack_add_utc(&md.dates, DF_DATE_SOURCE_FILE_CREATED, make_utc_date(2021, 1, 1, 0, 0, 0));
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("Show.S01E05.1080p.mkv"), &md, 0);

	memset(&md, 0, sizeof md);
	df_test_set_detail(&md, show, df_interned_of(df_cs("Show")));
	df_test_set_detail(&md, season, 1);
	df_test_set_detail(&md, episode, df_number_pair(6, 0));
	md.kind = DF_MEDIA_KIND_EPISODE;
	df_date_pack_add_utc(&md.dates, DF_DATE_SOURCE_FILE_CREATED, make_utc_date(2019, 1, 1, 0, 0, 0));
	(void)add_test_item_to_set(&items, df_cs("c:"), df_cs("Show.S01E06.720p.mkv"), &md, 0);

	dd_view_string empty_sel = {NULL, 0};
	df_view_state_append_items(&fx->state, &items, empty_sel, true, true);
	df_item_set_free(&items);

	const df_item* sd = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("Show.S01E05.720p.mkv"));
	const df_item* hd = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("Show.S01E05.1080p.mkv"));
	const df_item* six = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("Show.S01E06.720p.mkv"));
	if (!DD_EXPECT(t, sd != NULL && hd != NULL && six != NULL))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	df_expect_bool_eq(t, true, df_view_state_next_episode(&fx->state, sd) == six,
	                  "the next episode, not another copy of this one", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_state_next_episode(&fx->state, hd) == six, "from either copy", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_view_state_next_episode(&fx->state, six) == NULL, "and none after the last", __FILE__,
	                  __LINE__);

	df_test_fixture_destroy(fx);
}

static dd_status tile_aspect_host_font(void* ctx, uint32_t face, float scale, uint32_t zoom, draw_font* out)
{
	(void)face;
	draw_text_cache* tc = (draw_text_cache*)ctx;
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = df_cs("Test Sans");
	desc.size = 13.0f * (scale > 0.0f ? scale : 1.0f) * (float)(zoom > 0 ? zoom : 100) / 100.0f;
	desc.weight = 400;
	return draw_font_make(tc, &desc, out);
}

static void should_keep_tile_aspect_when_laying_out_a_row(dd_test* t)
{
	const struct
	{
		ld_size dims[3];
		size_t count;
		const char* name;
	} rows[] = {
		{{{2000, 3000}}, 1, "one portrait"},
		{{{2000, 3000}, {2000, 3000}}, 2, "two portraits"},
		{{{3000, 2000}, {2000, 3000}, {4000, 3000}}, 3, "mixed row"},
		{{{400, 400}, {64, 64}}, 2, "small squares"},
		{{{12000, 1000}}, 1, "panorama"},
	};

	draw_text_host thost;
	draw_text_cache* tc = create_test_text_cache(t, &thost);
	if (tc == NULL)
	{
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 16 * 1024);
	ui_host host;
	memset(&host, 0, sizeof host);
	host.ctx = tc;
	host.text = tc;
	host.font = tile_aspect_host_font;

	typedef struct tile_row_view
	{
		ui_view view;
		ui_tiles_state tiles;
	} tile_row_view;

	static const ui_def defs[] = {
		{.kind = UI_TILES, .id = 1, .style = UI_TILES_JUSTIFIED, .state = offsetof(tile_row_view, tiles)},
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
		.scratch = &scratch,
		.size = {1200, 300},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		tile_row_view v;
		memset(&v, 0, sizeof v);
		v.view.def = defs;
		v.view.count = 1;
		v.view.size = (uint32_t)sizeof v;
		v.view.name = df_cs("tiles");
		v.tiles.zoom = 160.0f;
		(void)ui_window_set_view(w, 1, &v.view, NULL, NULL);

		for (size_t r = 0; r < sizeof rows / sizeof rows[0]; ++r)
		{
			df_item items[3];
			uint32_t order[3] = {0, 1, 2};
			memset(items, 0, sizeof items);
			for (size_t i = 0; i < rows[r].count; ++i)
			{
				items[i].key = (uint64_t)(i + 1);
				items[i].width = (uint32_t)rows[r].dims[i].width;
				items[i].height = (uint32_t)rows[r].dims[i].height;
			}
			const ui_binding b = {
				.fields = fields,
				.field_count = 2,
				.records = items,
				.count = (uint32_t)rows[r].count,
				.stride = (uint32_t)sizeof items[0],
				.order = order,
				.order_count = (uint32_t)rows[r].count,
				.generation = (uint32_t)(r + 1),
			};
			(void)ui_bind(&v.view, 1, b);
			ui_frame frame;
			(void)ui_window_frame(w, &scratch, &frame);

			dd_pack pack;
			memset(&pack, 0, sizeof pack);
			pack.alloc = t->alloc;
			const ui_snapshot* snap = NULL;
			if (dd_test_expect_status(t, DD_OK, ui_window_snapshot(w, &pack, &snap), "snapshot", __FILE__, __LINE__))
			{
				const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
				const ui_snapshot_node* tile_nodes[3] = {0};
				size_t n = 0;
				for (size_t i = 0; i < nodes.len; ++i)
				{
					if (nodes.p[i].role == UI_ROLE_LIST_ITEM && n < 3)
					{
						tile_nodes[n++] = &nodes.p[i];
					}
				}
				df_expect_size_eq(t, rows[r].count, n, "a cell for every item", __FILE__, __LINE__);
				for (size_t i = 0; i < n; ++i)
				{
					const int32_t tw = tile_nodes[i]->width;
					const int32_t th = tile_nodes[i]->height;
					df_expect_bool_eq(t, true, tw > 0 && th > 0, rows[r].name, __FILE__, __LINE__);
					const double img_aspect = (double)rows[r].dims[i].width / (double)rows[r].dims[i].height;
					const double cell_aspect = (double)tw / (double)th;
					const double max_a = img_aspect > cell_aspect ? img_aspect : cell_aspect;
					const double min_a = img_aspect < cell_aspect ? img_aspect : cell_aspect;
					const double hidden = 1.0 - min_a / max_a;
					df_expect_bool_eq(t, true, hidden <= 0.36 || img_aspect > 4.0, "tile keeps its aspect", __FILE__,
					                  __LINE__);
					df_expect_bool_eq(t, true, (tile_nodes[i]->x + tw) <= 1200, "tile stays inside the row", __FILE__,
					                  __LINE__);
				}
				if (pack.allocated)
				{
					dd_block_free(&snap->block, t->alloc);
				}
			}
		}
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	dd_arena_free(&scratch);
	draw_text_cache_destroy(tc, df_alloc());
}

// A header sort reorders the reviewed rows while the run stays in plan order, so progress and
// results must resolve a work index by identity. Indexing by display position reports one file's
// outcome against another.
static void should_resolve_list_rows_by_work_index(dd_test* t)
{
	struct
	{
		df_list_row rows_buf[5];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	ui_view dummy_view;
	memset(&dummy_view, 0, sizeof dummy_view);
	df_view_list list;
	df_view_list_init(&list, &dummy_view, 1, 1);

	const int32_t in_order_vals[] = {0, 1, 2, 3};
	memset(fixture_scratch->rows_buf, 0, sizeof fixture_scratch->rows_buf);
	for (size_t i = 0; i < 4; ++i)
	{
		fixture_scratch->rows_buf[i].work_index = in_order_vals[i];
	}
	(void)df_view_list_review_rows(&list, (df_list_row_view){fixture_scratch->rows_buf, 4});
	df_expect_i32_eq(t, 0, df_view_list_row_for_work_index(&list, 0), "in order work 0", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, df_view_list_row_for_work_index(&list, 2), "in order work 2", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, df_view_list_row_for_work_index(&list, 3), "in order work 3", __FILE__, __LINE__);
	df_expect_i32_eq(t, -1, df_view_list_row_for_work_index(&list, 4), "in order beyond the run", __FILE__, __LINE__);

	const int32_t sorted_vals[] = {2, 0, 3, 1};
	for (size_t i = 0; i < 4; ++i)
	{
		fixture_scratch->rows_buf[i].work_index = sorted_vals[i];
	}
	(void)df_view_list_review_rows(&list, (df_list_row_view){fixture_scratch->rows_buf, 4});
	df_expect_i32_eq(t, 1, df_view_list_row_for_work_index(&list, 0), "sorted work 0", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, df_view_list_row_for_work_index(&list, 1), "sorted work 1", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_view_list_row_for_work_index(&list, 2), "sorted work 2", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, df_view_list_row_for_work_index(&list, 3), "sorted work 3", __FILE__, __LINE__);

	const int32_t skipped_vals[] = {-1, -1, 0, -1, 1};
	for (size_t i = 0; i < 5; ++i)
	{
		fixture_scratch->rows_buf[i].work_index = skipped_vals[i];
	}
	(void)df_view_list_review_rows(&list, (df_list_row_view){fixture_scratch->rows_buf, 5});
	df_expect_i32_eq(t, 2, df_view_list_row_for_work_index(&list, 0), "first acting row", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, df_view_list_row_for_work_index(&list, 1), "second acting row", __FILE__, __LINE__);
	df_expect_i32_eq(t, -1, df_view_list_row_for_work_index(&list, 2), "work index beyond the run", __FILE__, __LINE__);

	(void)df_view_list_review_rows(&list, (df_list_row_view){NULL, 0});
	df_expect_i32_eq(t, -1, df_view_list_row_for_work_index(&list, 0), "no rows", __FILE__, __LINE__);

	df_view_list_free(&list);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Issue #103 - every favourite tag is offered in the Tags task, however many there are: they wrap onto as many rows as
// they need, and the panel scrolls. Twenty were offered and the rest left out.
static void should_offer_every_favourite_tag_in_the_tags_task(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	char saved[DF_TAGS_TEXT_CAP];
	df_text_copy(dd_slice_of((uint8_t*)saved, sizeof saved), df_cs(df_setting()->favorite_tags));

	char favs[DF_TAGS_TEXT_CAP];
	size_t pos = 0;
	for (int32_t i = 0; i < 30; ++i)
	{
		const int n = snprintf(favs + pos, sizeof favs - pos, "%sfavourite%02d", i > 0 ? " " : "", i);
		if (n > 0 && pos + (size_t)n < sizeof favs)
		{
			pos += (size_t)n;
		}
	}
	df_text_copy(dd_slice_of((uint8_t*)df_setting()->favorite_tags, sizeof df_setting()->favorite_tags), df_cs(favs));

	df_tags_reset();
	df_view_tags_ops.activate(&fx->state, (ld_size){800, 600});
	df_array vocab;
	df_array_init(&vocab, sizeof(df_tag_vocab_entry));
	(void)df_collection_tag_vocabulary(&fx->state, df_string_empty(), &vocab);

	size_t offered = 0;
	for (size_t i = 0; i < vocab.count; ++i)
	{
		const df_tag_vocab_entry* e = (const df_tag_vocab_entry*)df_array_at(&vocab, i);
		if (txt_str_starts(e->tag, df_cs("favourite")))
		{
			++offered;
		}
	}
	df_expect_size_eq(t, 30, offered, "every favourite tag is offered, past the twenty it stopped at", __FILE__,
	                  __LINE__);

	df_array_free(&vocab);
	df_view_tags_ops.deactivate(&fx->state);
	df_tags_reset();
	df_text_copy(dd_slice_of((uint8_t*)df_setting()->favorite_tags, sizeof df_setting()->favorite_tags), df_cs(saved));
	df_test_fixture_destroy(fx);
}

// The row being processed is held, not indexed. Reordering the reviewed list mid-run used to clear
// whichever row had since moved into the stored slot, leaving the real one highlighted for good.
static void should_track_the_active_row_across_a_reorder(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	if (!DD_EXPECT(t, df_test_fixture_browse(fx, df_string_empty())))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	df_view_state_select_all(&fx->state);
	df_view_state_update_selection(&fx->state);
	df_expect_bool_eq(t, true, df_item_set_count(&fx->state.selected) > 2, "test folder has a selection to review",
	                  __FILE__, __LINE__);

	ui_view dummy_view;
	memset(&dummy_view, 0, sizeof dummy_view);
	df_view_list list;
	df_view_list_init(&list, &dummy_view, 1, 1);

	df_array rows;
	df_array_init(&rows, sizeof(df_list_row));
	for (size_t i = 0; i < df_item_set_count(&fx->state.selected); ++i)
	{
		df_list_row* r = (df_list_row*)df_array_push(&rows);
		if (r != NULL)
		{
			r->work_index = (int32_t)i;
			df_text_copy(dd_slice_of((uint8_t*)r->col[0], sizeof r->col[0]),
			             df_item_set_at(&fx->state.selected, i)->name);
		}
	}
	(void)df_view_list_review_rows(&list, (df_list_row_view){(const df_list_row*)rows.p, rows.count});
	df_array_free(&rows);
	df_expect_bool_eq(t, true, list.rows.count > 2, "test folder fills the reviewed list", __FILE__, __LINE__);

	df_view_list_begin_processing(&list, list.rows.count);
	df_view_list_processing_work_item(&list, 0, 1);
	df_expect_i32_eq(t, 0, list.active_work_index, "one row is marked in progress", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_view_list_row_for_work_index(&list, 0), "the row the run named is the marked one",
	                 __FILE__, __LINE__);

	/* Reverse list.rows to simulate a mid-run reorder. */
	for (size_t i = 0; i < list.rows.count / 2; ++i)
	{
		df_list_row* a = (df_list_row*)df_array_at(&list.rows, i);
		df_list_row* b = (df_list_row*)df_array_at(&list.rows, list.rows.count - 1 - i);
		const df_list_row tmp = *a;
		*a = *b;
		*b = tmp;
	}
	df_view_list_processing_work_item(&list, 0, 2);
	df_expect_i32_eq(t, (int32_t)(list.rows.count - 1), df_view_list_row_for_work_index(&list, 0),
	                 "the active row is tracked by work index even after it moved", __FILE__, __LINE__);

	const df_list_row* front_row = (const df_list_row*)df_array_at(&list.rows, 0);
	const int32_t front_work = front_row->work_index;
	df_view_list_processing_work_item(&list, (size_t)front_work, 3);
	size_t marked_count = 0;
	for (size_t i = 0; i < list.rows.count; ++i)
	{
		const df_list_row* r = (const df_list_row*)df_array_at(&list.rows, i);
		if (r->work_index == list.active_work_index)
		{
			++marked_count;
		}
	}
	df_expect_size_eq(t, 1, marked_count, "the previous row is cleared even though it moved", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_view_list_row_for_work_index(&list, (size_t)list.active_work_index),
	                 "the newly named row is the marked one", __FILE__, __LINE__);

	df_view_list_end_processing(&list);
	df_expect_i32_eq(t, -1, list.active_work_index, "no row stays marked once the run ends", __FILE__, __LINE__);

	df_view_list_free(&list);
	df_test_fixture_destroy(fx);
}

// docs/product.md#a-tag-everywhere: what renaming a tag, or taking it off, does to one item. The item's own spelling is
// what goes and comes back; a new name it holds already joins it, keeping its spelling, so putting it back takes
// nothing of that name away; a change of case is a rename; an item not holding the tag, or left as it is, has none.
static void should_plan_a_tag_renamed_or_taken_off_everywhere(dd_test* t)
{
	struct
	{
		uint8_t buf[DF_TAGS_TEXT_CAP];
		df_tag_review_edit edit;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_tag_review_edit_init(&fixture_scratch->edit);
	const bool has_renamed = df_plan_tag_review(df_cs("beach Keep"), df_cs("beach"), df_cs("seaside"),
	                                            &fixture_scratch->edit);
	df_expect_bool_eq(t, true, has_renamed, "an item holding the tag is renamed", __FILE__, __LINE__);
	if (has_renamed)
	{
		df_tag_set expected_after;
		df_tag_set_init(&expected_after);
		(void)df_tag_set_parse(&expected_after, df_cs("Keep seaside"));
		df_expect_text_eq(t,
		                  df_tag_set_to_string(&expected_after, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
		                  df_cs(fixture_scratch->edit.after), "keeping its other tags", __FILE__, __LINE__);
		df_tag_set_free(&expected_after);

		df_expect_text_eq(t, df_cs("beach"),
		                  df_tag_set_to_string(&fixture_scratch->edit.written.remove_tags, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
		                  "taking the old name off", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("seaside"),
		                  df_tag_set_to_string(&fixture_scratch->edit.written.add_tags, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
		                  "and putting the new one on", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("beach"),
		                  df_tag_set_to_string(&fixture_scratch->edit.undo.add_tags, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
		                  "which putting it back reverses", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("seaside"),
		                  df_tag_set_to_string(&fixture_scratch->edit.undo.remove_tags, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
		                  "taking the new name off again", __FILE__, __LINE__);
	}
	df_tag_review_edit_free(&fixture_scratch->edit);

	df_tag_review_edit_init(&fixture_scratch->edit);
	const bool has_spelt = df_plan_tag_review(df_cs("BEACH Keep"), df_cs("beach"), df_string_empty(),
	                                          &fixture_scratch->edit);
	df_expect_bool_eq(t, true, has_spelt, "the tag is found however it is spelt", __FILE__, __LINE__);
	if (has_spelt)
	{
		df_expect_text_eq(t, df_cs("BEACH"),
		                  df_tag_set_to_string(&fixture_scratch->edit.written.remove_tags, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
		                  "and taken off as the item spells it", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("BEACH"),
		                  df_tag_set_to_string(&fixture_scratch->edit.undo.add_tags, df_cs(" "), false,
		                                       dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
		                  "and put back so", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Keep"), df_cs(fixture_scratch->edit.after), "an empty name taking it off", __FILE__,
		                  __LINE__);
	}
	df_tag_review_edit_free(&fixture_scratch->edit);

	df_tag_review_edit_init(&fixture_scratch->edit);
	const bool has_joined = df_plan_tag_review(df_cs("beach Seaside"), df_cs("beach"), df_cs("seaside"),
	                                           &fixture_scratch->edit);
	df_expect_bool_eq(t, true, has_joined, "a name the item holds already", __FILE__, __LINE__);
	if (has_joined)
	{
		df_expect_text_eq(t, df_cs("Seaside"), df_cs(fixture_scratch->edit.after),
		                  "joins the two, keeping the item's spelling", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  df_tag_set_is_empty(&fixture_scratch->edit.written.add_tags) &&
		                      df_tag_set_is_empty(&fixture_scratch->edit.undo.remove_tags),
		                  "so putting it back takes nothing of it away", __FILE__, __LINE__);
	}
	df_tag_review_edit_free(&fixture_scratch->edit);

	df_tag_review_edit_init(&fixture_scratch->edit);
	const bool has_recased = df_plan_tag_review(df_cs("beach"), df_cs("beach"), df_cs("Beach"), &fixture_scratch->edit);
	df_expect_bool_eq(t, true, has_recased && dd_string_eq(df_cs(fixture_scratch->edit.after), df_cs("Beach")),
	                  "a change of case is a rename", __FILE__, __LINE__);
	df_tag_review_edit_free(&fixture_scratch->edit);

	df_tag_review_edit_init(&fixture_scratch->edit);
	df_expect_bool_eq(t, false,
	                  df_plan_tag_review(df_cs("Keep"), df_cs("beach"), df_cs("seaside"), &fixture_scratch->edit),
	                  "an item without it has none", __FILE__, __LINE__);
	df_tag_review_edit_free(&fixture_scratch->edit);

	df_tag_review_edit_init(&fixture_scratch->edit);
	df_expect_bool_eq(t, false,
	                  df_plan_tag_review(df_cs("beach"), df_cs("beach"), df_cs("beach"), &fixture_scratch->edit),
	                  "nor one it leaves as it is", __FILE__, __LINE__);
	df_tag_review_edit_free(&fixture_scratch->edit);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Issue #157: a new name is completed from the collection's tags, as the face-naming popup completes names - those
// it begins first, then those with a later word it begins, the most held first - once the caret ends what is typed.
static void should_complete_a_tag_name_from_the_collections_tags(dd_test* t)
{
	const df_tag_vocab_entry known_entries[] = {
		{df_cs("beach"), 12},     {df_cs("Beachball"), 30}, {df_cs("national park"), 5},
		{df_cs("park bench"), 2}, {df_cs("sea"), 9},
	};
	const df_tag_vocab_view known = {known_entries, sizeof known_entries / sizeof known_entries[0]};

	df_array offers;
	df_array_init(&offers, sizeof(dd_string));
	size_t start = 0;

	(void)df_complete_tag_name(df_cs("bea"), 3, known, &start, &offers);
	df_expect_size_eq(t, 0, start, "the whole field is the word", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, offers.count, "two beach completions", __FILE__, __LINE__);
	if (offers.count == 2)
	{
		df_expect_text_eq(t, df_cs("Beachball"), *(const dd_string*)df_array_at(&offers, 0), "the most held first",
		                  __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("beach"), *(const dd_string*)df_array_at(&offers, 1), "then beach", __FILE__,
		                  __LINE__);
	}

	df_array_clear(&offers);
	(void)df_complete_tag_name(df_cs("park"), 4, known, &start, &offers);
	df_expect_size_eq(t, 2, offers.count, "two park completions", __FILE__, __LINE__);
	if (offers.count == 2)
	{
		df_expect_text_eq(t, df_cs("park bench"), *(const dd_string*)df_array_at(&offers, 0),
		                  "a name it begins before one with a later word it begins", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("national park"), *(const dd_string*)df_array_at(&offers, 1), "then national park",
		                  __FILE__, __LINE__);
	}

	df_array_clear(&offers);
	(void)df_complete_tag_name(df_cs("beach"), 5, known, &start, &offers);
	df_expect_size_eq(t, 1, offers.count, "a tag spelt exactly as typed is not offered", __FILE__, __LINE__);
	if (offers.count == 1)
	{
		df_expect_text_eq(t, df_cs("Beachball"), *(const dd_string*)df_array_at(&offers, 0), "Beachball offered",
		                  __FILE__, __LINE__);
	}

	df_array_clear(&offers);
	(void)df_complete_tag_name(df_cs("bea"), 1, known, &start, &offers);
	df_expect_size_eq(t, 0, offers.count, "nor anything in the middle of a word", __FILE__, __LINE__);

	df_array_clear(&offers);
	(void)df_complete_tag_name(df_cs("  se"), 4, known, &start, &offers);
	df_expect_size_eq(t, 2, start, "leading spaces are kept", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, offers.count, "and what follows them completed", __FILE__, __LINE__);
	if (offers.count == 1)
	{
		df_expect_text_eq(t, df_cs("sea"), *(const dd_string*)df_array_at(&offers, 0), "sea offered", __FILE__,
		                  __LINE__);
	}

	df_array_free(&offers);
}

// Issue #157: the Tags editor completes the tag being typed from the collection's tags and the favourite ones, as the
// rename field does - after a '-' taking it off, inside a quote still open, quoting one with a space in it - and only
// at the end of what is typed, so a word in the middle, or a quote closed, is left alone.
static void should_complete_a_tag_typed_in_the_tags_editor(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		char saved[DF_TAGS_TEXT_CAP];
		df_file_update_result res;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const df_tag_vocab_entry known_entries[] = {
		{df_cs("beach"), 12},
		{df_cs("Beachball"), 30},
		{df_cs("national park"), 5},
	};
	const df_tag_vocab_view known = {known_entries, sizeof known_entries / sizeof known_entries[0]};

	df_array offers;
	df_array_init(&offers, sizeof(dd_string));
	size_t start = 0;

	(void)df_complete_tag_at(df_cs("Keep -bea"), 9, known, &start, &offers);
	df_expect_size_eq(t, 6, start, "the tag after the '-' is replaced, not the '-'", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, offers.count, "two completions", __FILE__, __LINE__);
	if (offers.count == 2)
	{
		df_expect_text_eq(t, df_cs("Beachball"), *(const dd_string*)df_array_at(&offers, 0), "the most held first",
		                  __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("beach"), *(const dd_string*)df_array_at(&offers, 1), "then beach", __FILE__,
		                  __LINE__);
	}

	df_array_clear(&offers);
	(void)df_complete_tag_at(df_cs("#nat"), 4, known, &start, &offers);
	df_expect_size_eq(t, 1, offers.count, "a tag with a space in it is offered quoted, as the field reads it", __FILE__,
	                  __LINE__);
	if (offers.count == 1)
	{
		df_expect_text_eq(t, df_cs("\"national park\""), *(const dd_string*)df_array_at(&offers, 0),
		                  "quoted national park", __FILE__, __LINE__);
	}

	df_array_clear(&offers);
	(void)df_complete_tag_at(df_cs("\"national p"), 11, known, &start, &offers);
	df_expect_size_eq(t, 0, start, "a quote still open is replaced from the quote", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, offers.count, "and closed", __FILE__, __LINE__);
	if (offers.count == 1)
	{
		df_expect_text_eq(t, df_cs("\"national park\""), *(const dd_string*)df_array_at(&offers, 0),
		                  "quoted national park", __FILE__, __LINE__);
	}

	df_array_clear(&offers);
	(void)df_complete_tag_at(df_cs("\"bea\""), 5, known, &start, &offers);
	df_expect_size_eq(t, 0, offers.count, "a quote closed has finished its tag", __FILE__, __LINE__);

	df_array_clear(&offers);
	(void)df_complete_tag_at(df_cs("beach Keep"), 2, known, &start, &offers);
	df_expect_size_eq(t, 0, offers.count, "a word in the middle is left alone", __FILE__, __LINE__);

	df_array_clear(&offers);
	(void)df_complete_tag_at(df_cs("beach "), 6, known, &start, &offers);
	df_expect_size_eq(t, 0, offers.count, "as is a word not yet begun", __FILE__, __LINE__);

	const dd_string root = df_test_temps_next_folder(df_cs("tag-completion"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	if (!DD_EXPECT(t, copy_test_photo(root, df_cs("photo.jpg"),
	                                  dd_slice_of(fixture_scratch->photo_buf, sizeof fixture_scratch->photo_buf))))
	{
		df_array_free(&offers);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const dd_string photo = df_text_of(dd_view_of(fixture_scratch->photo_buf, sizeof fixture_scratch->photo_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_metadata_edits_init(&fixture_scratch->edits);
	(void)df_tag_set_parse(&fixture_scratch->edits.add_tags, df_cs("seaside"));
	fixture_scratch->res = df_files_update_in_place(&ff, photo, &fixture_scratch->edits, NULL, NULL, false,
	                                                df_string_empty(), NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->res.op), "the copy is tagged", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&fixture_scratch->res);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_files_free(&ff);

	df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->saved, sizeof fixture_scratch->saved),
	             df_cs(df_setting()->favorite_tags));
	df_text_copy(dd_slice_of((uint8_t*)df_setting()->favorite_tags, sizeof df_setting()->favorite_tags),
	             df_cs("seashell"));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		df_text_copy(dd_slice_of((uint8_t*)df_setting()->favorite_tags, sizeof df_setting()->favorite_tags),
		             df_cs(fixture_scratch->saved));
		df_array_free(&offers);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rf = (dd_string*)df_array_push(&roots.folders);
	if (rf != NULL)
	{
		*rf = df_intern(root);
	}
	df_index_state_index_roots(&fx->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fx->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&fx->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_summary(&fx->index, 0);
	df_index_roots_free(&roots);

	df_array vocab;
	df_array_init(&vocab, sizeof(df_tag_vocab_entry));
	(void)df_collection_tag_vocabulary(&fx->state, df_string_empty(), &vocab);
	df_array_clear(&offers);
	(void)df_complete_tag_at(df_cs("Keep sea"), 8, (df_tag_vocab_view){(const df_tag_vocab_entry*)vocab.p, vocab.count},
	                         &start, &offers);
	df_expect_size_eq(t, 5, start, "the Tags editor completes the tag being typed", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, offers.count, "two completions from collection and favourites", __FILE__, __LINE__);
	if (offers.count == 2)
	{
		df_expect_text_eq(t, df_cs("seaside"), *(const dd_string*)df_array_at(&offers, 0),
		                  "from the collection's tags, the most held first", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("seashell"), *(const dd_string*)df_array_at(&offers, 1), "then the favourite ones",
		                  __FILE__, __LINE__);
	}

	df_array_free(&vocab);
	df_test_fixture_destroy(fx);
	df_text_copy(dd_slice_of((uint8_t*)df_setting()->favorite_tags, sizeof df_setting()->favorite_tags),
	             df_cs(fixture_scratch->saved));
	df_array_free(&offers);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// docs/product.md#a-tag-everywhere and docs/product.md#undoing-a-bulk-change: taking a tag off everywhere lists every
// item of the collection holding it, however spelt, and only those, writes it off each, and offers Undo in its
// result, which puts each spelling back.
static void should_take_a_tag_off_everywhere_and_put_it_back(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t path_bufs[3][DF_PATH_CAP];
		df_metadata_edits edits;
		char before_buf[3][DF_TAGS_TEXT_CAP];
		uint8_t exp_buf[DF_TAGS_TEXT_CAP];
		uint8_t act_buf[DF_TAGS_TEXT_CAP];
		df_file_update_result res;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("tag-everywhere"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));

	const struct
	{
		const char* name;
		const char* tags;
	} copies[3] = {
		{"beach.jpg", "beach Keep"},
		{"shout.jpg", "BEACH"},
		{"other.jpg", "Keep"},
	};

	df_files ff;
	(void)df_files_init(&ff);
	dd_string paths[3];
	for (size_t i = 0; i < 3; ++i)
	{
		if (!DD_EXPECT(t, copy_test_photo(root, df_cs(copies[i].name),
		                                  dd_slice_of(fixture_scratch->path_bufs[i],
		                                              sizeof fixture_scratch->path_bufs[i]))))
		{
			df_files_free(&ff);
			dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
			return;
		}
		paths[i] = df_text_of(dd_view_of(fixture_scratch->path_bufs[i], sizeof fixture_scratch->path_bufs[i]));
		df_metadata_edits_init(&fixture_scratch->edits);
		(void)df_tag_set_parse(&fixture_scratch->edits.add_tags, df_cs(copies[i].tags));
		fixture_scratch->res = df_files_update_in_place(&ff, paths[i], &fixture_scratch->edits, NULL, NULL, false,
		                                                df_string_empty(), NULL);
		df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_scratch->res.op), "the copy is tagged", __FILE__,
		                  __LINE__);
		df_file_update_result_free(&fixture_scratch->res);
		df_metadata_edits_free(&fixture_scratch->edits);
	}

	dd_string before[3];
	for (size_t i = 0; i < 3; ++i)
	{
		before[i] = scan_file_tags_str(&ff, paths[i],
		                               dd_slice_of((uint8_t*)fixture_scratch->before_buf[i], DF_TAGS_TEXT_CAP));
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		df_files_free(&ff);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rf = (dd_string*)df_array_push(&roots.folders);
	if (rf != NULL)
	{
		*rf = df_intern(root);
	}
	df_index_state_index_roots(&fx->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fx->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&fx->index, &df_test_cancel, df_test_cancel_gen);
	df_index_roots_free(&roots);

	df_tag_review_reset();
	df_tag_review_tag(&fx->state, df_cs("beach"), false);
	df_tag_review_activate(&fx->state, (ld_size){100, 100});

	df_expect_size_eq(t, 2, df_tag_review_row_count_for_test(), "the items holding the tag are listed, however spelt",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_tag_review_can_run(), "ready to run", __FILE__, __LINE__);
	df_tag_review_run(&fx->state);
	df_expect_bool_eq(t, true, df_tag_review_reviews_undo() || df_tag_review_can_undo(&fx->state),
	                  "the run leaves its result", __FILE__, __LINE__);

	for (size_t i = 0; i < 2; ++i)
	{
		df_tag_set without;
		df_tag_set rm;
		df_tag_set_init(&without);
		df_tag_set_init(&rm);
		(void)df_tag_set_parse(&without, before[i]);
		(void)df_tag_set_parse(&rm, i == 0 ? df_cs("beach") : df_cs("BEACH"));
		(void)df_tag_set_remove(&without, &rm);
		const dd_string exp = df_tag_set_to_string(&without, df_cs(" "), false,
		                                           dd_slice_of(fixture_scratch->exp_buf,
		                                                       sizeof fixture_scratch->exp_buf));

		const dd_string act = scan_file_tags_str(&ff, paths[i],
		                                         dd_slice_of(fixture_scratch->act_buf,
		                                                     sizeof fixture_scratch->act_buf));
		df_expect_text_eq(t, exp, act, i == 0 ? "the tag is off one" : "and off the other", __FILE__, __LINE__);
		df_tag_set_free(&rm);
		df_tag_set_free(&without);
	}

	{
		const dd_string act = scan_file_tags_str(&ff, paths[2],
		                                         dd_slice_of(fixture_scratch->act_buf,
		                                                     sizeof fixture_scratch->act_buf));
		df_expect_text_eq(t, before[2], act, "an item without it is untouched", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true, df_tag_review_can_undo(&fx->state), "the result offers Undo", __FILE__, __LINE__);
	df_tag_review_do_undo(&fx->state);

	for (size_t i = 0; i < 2; ++i)
	{
		const dd_string act = scan_file_tags_str(&ff, paths[i],
		                                         dd_slice_of(fixture_scratch->act_buf,
		                                                     sizeof fixture_scratch->act_buf));
		df_expect_text_eq(t, before[i], act, i == 0 ? "which puts the tag back" : "as the item spelt it", __FILE__,
		                  __LINE__);
	}

	df_expect_bool_eq(t, false, df_tag_review_can_undo(&fx->state), "once", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fx->state.bulk_change == NULL, "leaving nothing to undo", __FILE__, __LINE__);

	df_tag_review_deactivate(&fx->state);
	df_tag_review_reset();
	df_test_fixture_destroy(fx);
	df_files_free(&ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The SID monitor's parts, as its clicks find them: panels of the stack, as wide as the column and parted by its
// gap, the voices side by side when there is room and stacked when not, the output over the filter beside the
// register grid in a column wide enough for two parts, the voices stacked beside the grid in a Short's upright frame,
// and a tune chip for each tune until there are too many to show. Drawn for a movie, it has no controls.
static bool rect_inside(ld_rect inner, ld_rect outer)
{
	return inner.left >= outer.left && inner.right <= outer.right && inner.top >= outer.top &&
	       inner.bottom <= outer.bottom;
}

static void should_lay_out_the_sid_monitor(dd_test* t)
{
	struct
	{
		df_sid_monitor_geometry wide;
		df_sid_monitor_geometry wide_no_reg;
		df_sid_monitor_geometry column;
		df_sid_monitor_geometry shrunk;
		df_sid_monitor_geometry frame;
		df_sid_monitor_geometry upright;
		df_sid_monitor_geometry no_grid;
		df_sid_monitor_geometry narrow;
		df_sid_monitor_geometry many;
		df_sid_monitor_geometry no_registers;
		df_sid_monitor_geometry no_filter;
		df_sid_monitor_geometry voices_only;
		df_sid_monitor_geometry compact;
		df_sid_monitor_geometry wrapped;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	draw_text_host host;
	draw_text_cache* tc = create_test_text_cache(t, &host);
	if (tc == NULL)
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const draw_font code_font = df_monitor_font_code(tc, 1.0f);

	fixture_scratch->wide = df_sid_layout_monitor((ld_rect){0, 0, 1200, 0}, 1.0, 3, tc, code_font, 4, 0, true, false);
	df_expect_i32_eq(t, 1200, rect_w(fixture_scratch->wide.panel),
	                 "the panels fill the column, as the stack's other panels do", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, fixture_scratch->wide.voices[0].left, "meeting its edges", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1200, fixture_scratch->wide.voices[2].right, "on both sides", __FILE__, __LINE__);
	df_expect_i32_eq(t, fixture_scratch->wide.voices[0].top, fixture_scratch->wide.voices[2].top,
	                 "three voices side by side", __FILE__, __LINE__);
	df_expect_size_eq(t, 3, fixture_scratch->wide.tune_chip_count, "a chip for each tune", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->wide.height > 0 &&
	                      fixture_scratch->wide.panel.bottom == fixture_scratch->wide.height,
	                  "the height is the panels'", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  rect_h(fixture_scratch->wide.tunes) > 0 && rect_h(fixture_scratch->wide.voices[0]) > 0 &&
	                      rect_h(fixture_scratch->wide.output) > 0,
	                  "sections are real children of the shared flex tree", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->wide.tunes.top == 0 &&
	                      rect_inside(fixture_scratch->wide.tune_chips[0], fixture_scratch->wide.tunes),
	                  "the tunes lead, in a panel of their own", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_MONITOR_PANEL_SPACING,
	                 fixture_scratch->wide.voices[0].top - fixture_scratch->wide.tunes.bottom,
	                 "parted from the voices by the stack's own gap", __FILE__, __LINE__);

	for (int v = 0; v < 3; ++v)
	{
		df_expect_bool_eq(t, true, rect_inside(fixture_scratch->wide.voices[v], fixture_scratch->wide.panel),
		                  "a voice sits in the panel", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  rect_inside(fixture_scratch->wide.mute[v], fixture_scratch->wide.voices[v]) &&
		                      rect_inside(fixture_scratch->wide.solo[v], fixture_scratch->wide.voices[v]),
		                  "its buttons sit in it", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fixture_scratch->wide.mute[v].right <= fixture_scratch->wide.solo[v].left,
		                  "mute and solo do not overlap", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true,
	                  fixture_scratch->wide.output.top >= fixture_scratch->wide.voices[0].bottom &&
	                      fixture_scratch->wide.filter.top > fixture_scratch->wide.output.bottom &&
	                      fixture_scratch->wide.filter.left == fixture_scratch->wide.output.left &&
	                      fixture_scratch->wide.registers.left > fixture_scratch->wide.output.right &&
	                      fixture_scratch->wide.registers.top == fixture_scratch->wide.output.top &&
	                      fixture_scratch->wide.registers.bottom == fixture_scratch->wide.filter.bottom &&
	                      rect_inside(fixture_scratch->wide.registers, fixture_scratch->wide.panel),
	                  "the output over the filter, beside the registers that stand as tall as both", __FILE__,
	                  __LINE__);

	fixture_scratch->wide_no_reg = df_sid_layout_monitor((ld_rect){0, 0, 1200, 0}, 1.0, 3, tc, code_font, 3, 0, true,
	                                                     false);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->wide_no_reg.filter.top == fixture_scratch->wide_no_reg.output.top &&
	                      fixture_scratch->wide_no_reg.filter.left > fixture_scratch->wide_no_reg.output.right,
	                  "without the grid, the output and the filter share a row", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->wide_no_reg.height < fixture_scratch->wide.height,
	                  "which is shorter still", __FILE__, __LINE__);

	fixture_scratch->column = df_sid_layout_monitor((ld_rect){0, 0, 1000, 0}, 1.0, 3, tc, code_font, 4, 0, true, false);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->column.output.top >= fixture_scratch->column.voices[0].bottom &&
	                      fixture_scratch->column.filter.top >= fixture_scratch->column.output.bottom &&
	                      fixture_scratch->column.registers.top >= fixture_scratch->column.filter.bottom &&
	                      rect_inside(fixture_scratch->column.registers, fixture_scratch->column.panel),
	                  "a narrower column has them follow one under another, in order", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->wide.height < fixture_scratch->column.height,
	                  "so the wide arrangement is the shorter", __FILE__, __LINE__);

	fixture_scratch->shrunk = df_sid_layout_monitor((ld_rect){0, 0, 1120, 0}, 0.9, 3, tc, code_font, 4, 0, true, false);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->shrunk.filter.top >= fixture_scratch->shrunk.output.bottom &&
	                      fixture_scratch->shrunk.registers.top >= fixture_scratch->shrunk.filter.bottom,
	                  "drawn smaller to fit, a monitor keeps the arrangement it has at full size", __FILE__, __LINE__);

	fixture_scratch->frame = df_sid_layout_monitor((ld_rect){0, 0, 1200, 0}, 1.0, 3, tc, code_font, 4, 0, false, false);
	df_expect_bool_eq(t, true, rect_w(fixture_scratch->frame.tunes) == 0 && fixture_scratch->frame.tune_chip_count == 0,
	                  "a frame shows no tune selector", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  rect_w(fixture_scratch->frame.mute[0]) == 0 && rect_w(fixture_scratch->frame.mute[1]) == 0 &&
	                      rect_w(fixture_scratch->frame.mute[2]) == 0 && rect_w(fixture_scratch->frame.solo[0]) == 0 &&
	                      rect_w(fixture_scratch->frame.solo[1]) == 0 && rect_w(fixture_scratch->frame.solo[2]) == 0,
	                  "nor mute and solo", __FILE__, __LINE__);
	df_expect_i32_eq(t, rect_h(fixture_scratch->wide.voices[0]), rect_h(fixture_scratch->frame.voices[0]),
	                 "the voices as tall as they are with them", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->frame.height < fixture_scratch->wide.height,
	                  "so the monitor is the tunes' panel shorter", __FILE__, __LINE__);

	fixture_scratch->upright = df_sid_layout_monitor((ld_rect){0, 0, 600, 0}, 1.0, 1, tc, code_font, 4, 0, false, true);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->upright.voices[1].top > fixture_scratch->upright.voices[0].bottom &&
	                      fixture_scratch->upright.voices[2].top > fixture_scratch->upright.voices[1].bottom,
	                  "upright, the voices stack", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->upright.voices[0].left == 0 && fixture_scratch->upright.voices[1].left == 0 &&
	                      fixture_scratch->upright.voices[2].left == 0 &&
	                      rect_w(fixture_scratch->upright.voices[0]) == rect_w(fixture_scratch->upright.voices[1]) &&
	                      rect_w(fixture_scratch->upright.voices[1]) == rect_w(fixture_scratch->upright.voices[2]),
	                  "all one width, from the column's edge", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->upright.registers_by_voice &&
	                      fixture_scratch->upright.registers.left > fixture_scratch->upright.voices[0].right &&
	                      fixture_scratch->upright.registers.right == 600 &&
	                      fixture_scratch->upright.registers.top == fixture_scratch->upright.voices[0].top &&
	                      fixture_scratch->upright.registers.bottom == fixture_scratch->upright.voices[2].bottom,
	                  "the register grid down their right side, as tall as them", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->upright.output.top > fixture_scratch->upright.voices[2].bottom &&
	                      fixture_scratch->upright.output.left == 0 && fixture_scratch->upright.output.right == 600 &&
	                      fixture_scratch->upright.filter.top > fixture_scratch->upright.output.bottom &&
	                      fixture_scratch->upright.filter.left == 0 && fixture_scratch->upright.filter.right == 600,
	                  "the output, then the filter, across the column below them", __FILE__, __LINE__);

	fixture_scratch->no_grid = df_sid_layout_monitor((ld_rect){0, 0, 600, 0}, 1.0, 1, tc, code_font, 3, 0, false, true);
	df_expect_bool_eq(t, true,
	                  rect_w(fixture_scratch->no_grid.registers) == 0 && !fixture_scratch->no_grid.registers_by_voice &&
	                      fixture_scratch->no_grid.voices[0].right == 600 &&
	                      fixture_scratch->no_grid.voices[1].top > fixture_scratch->no_grid.voices[0].bottom,
	                  "without the grid, the stacked voices take the column's width", __FILE__, __LINE__);

	fixture_scratch->narrow = df_sid_layout_monitor((ld_rect){0, 0, 360, 0}, 1.0, 1, tc, code_font, 4, 0, true, false);
	df_expect_bool_eq(t, true, fixture_scratch->narrow.voices[1].top > fixture_scratch->narrow.voices[0].bottom,
	                  "voices stack in a narrow column", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  rect_w(fixture_scratch->narrow.tunes) == 0 && fixture_scratch->narrow.tune_chip_count == 0,
	                  "one tune needs no selector", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->narrow.height > fixture_scratch->wide.height,
	                  "and the column grows to hold them", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->narrow.filter_wraps && !fixture_scratch->wide.filter_wraps,
	                  "the filter's badges wrap only when narrow", __FILE__, __LINE__);

	fixture_scratch->many = df_sid_layout_monitor((ld_rect){0, 0, 600, 0}, 1.0, 200, tc, code_font, 4, 0, true, false);
	DD_EXPECT(t, fixture_scratch->many.tune_chip_count > 1 && fixture_scratch->many.tune_chip_count < 200);

	fixture_scratch->no_registers = df_sid_layout_monitor((ld_rect){0, 0, 1000, 0}, 1.0, 3, tc, code_font, 3, 0, true,
	                                                      false);
	df_expect_bool_eq(t, true,
	                  rect_w(fixture_scratch->no_registers.registers) == 0 &&
	                      rect_w(fixture_scratch->no_registers.filter) > 0,
	                  "registers go first", __FILE__, __LINE__);
	fixture_scratch->no_filter = df_sid_layout_monitor((ld_rect){0, 0, 1000, 0}, 1.0, 3, tc, code_font, 2, 0, true,
	                                                   false);
	df_expect_bool_eq(t, true,
	                  rect_w(fixture_scratch->no_filter.filter) == 0 && rect_w(fixture_scratch->no_filter.output) > 0,
	                  "then the filter", __FILE__, __LINE__);
	fixture_scratch->voices_only = df_sid_layout_monitor((ld_rect){0, 0, 1000, 0}, 1.0, 3, tc, code_font, 1, 0, true,
	                                                     false);
	df_expect_bool_eq(t, true,
	                  rect_w(fixture_scratch->voices_only.output) == 0 && !fixture_scratch->voices_only.compact,
	                  "then the output", __FILE__, __LINE__);
	fixture_scratch->compact = df_sid_layout_monitor((ld_rect){0, 0, 1000, 0}, 1.0, 3, tc, code_font, 0, 0, true,
	                                                 false);
	df_expect_bool_eq(t, true, fixture_scratch->compact.compact, "compact keeps only the voices", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  rect_h(fixture_scratch->compact.voices[0]) < rect_h(fixture_scratch->voices_only.voices[0]),
	                  "without their ADSR row", __FILE__, __LINE__);
	df_expect_size_eq(t, 3, fixture_scratch->compact.tune_chip_count, "but keeps the tunes", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->compact.height < fixture_scratch->voices_only.height &&
	                      fixture_scratch->voices_only.height < fixture_scratch->no_filter.height &&
	                      fixture_scratch->no_filter.height < fixture_scratch->no_registers.height &&
	                      fixture_scratch->no_registers.height < fixture_scratch->column.height,
	                  "each step is shorter than the one before", __FILE__, __LINE__);

	fixture_scratch->wrapped = df_sid_layout_monitor((ld_rect){0, 0, 200, 0}, 1.0, 1, tc, code_font, 4, 90, true,
	                                                 false);
	df_expect_bool_eq(t, true, fixture_scratch->wrapped.buttons_wrap && !fixture_scratch->wide.buttons_wrap,
	                  "mute and solo wrap only when narrow", __FILE__, __LINE__);

	for (int v = 0; v < 3; ++v)
	{
		df_expect_bool_eq(t, true,
		                  rect_inside(fixture_scratch->wrapped.mute[v], fixture_scratch->wrapped.voices[v]) &&
		                      rect_inside(fixture_scratch->wrapped.solo[v], fixture_scratch->wrapped.voices[v]),
		                  "wrapped buttons sit in the voice", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  fixture_scratch->wrapped.mute[v].right <= fixture_scratch->wrapped.solo[v].left &&
		                      fixture_scratch->wrapped.mute[v].top == fixture_scratch->wrapped.solo[v].top,
		                  "side by side, without overlapping", __FILE__, __LINE__);
	}

	draw_text_cache_destroy(tc, df_alloc());
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The monitor is drawn as large as its space allows, down to three quarters of its size, before it gives up a
// part, and starts at the top of that space, reporting what it took so the stack closes up behind it. Text keeps
// its size as the rest shrinks, so a single step in proportion to the shortfall still overflowed: a space a
// little short of the whole monitor lost its register grid, and one a little short of that its filter, each
// leaving the gap of what went between the monitor and the controls below it.
static int32_t sid_detail_of(const df_sid_monitor_geometry* l)
{
	if (l->compact)
	{
		return 0;
	}
	if (rect_w(l->registers) > 0)
	{
		return 4;
	}
	if (rect_w(l->filter) > 0)
	{
		return 3;
	}
	return rect_w(l->output) == 0 ? 1 : 2;
}

static void should_fit_the_sid_monitor_to_its_space(dd_test* t)
{
	draw_text_host host;
	draw_text_cache* tc = create_test_text_cache(t, &host);
	if (tc == NULL)
	{
		return;
	}
	const draw_font code_font = df_monitor_font_code(tc, 1.0f);
	const int32_t top = 100;

	double scale = 0.0;
	const int32_t full_h = df_sid_layout_monitor((ld_rect){0, top, 700, top}, 1.0, 1, tc, code_font, 4, 0, true, false)
	                           .height;
	const ld_rect roomy = {0, top, 700, top + full_h + 100};
	const df_sid_monitor_geometry whole = df_sid_fit_monitor(roomy, 1.0, 1, tc, code_font, 0, &scale, true, false);
	df_expect_f64_eq(t, 1.0, scale, "with room to spare it is drawn at full size", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, sid_detail_of(&whole), "whole", __FILE__, __LINE__);
	df_expect_i32_eq(t, top + 50, whole.panel.top, "half the spare height above", __FILE__, __LINE__);
	df_expect_i32_eq(t, roomy.bottom - 50, whole.panel.bottom, "half below", __FILE__, __LINE__);
	const ld_rect large = {12, 35, 3012, 2035};
	const df_sid_monitor_geometry enlarged = df_sid_fit_monitor(large, 1.0, 3, tc, code_font, 0, &scale, true, false);
	DD_EXPECT(t, enlarged.fits && scale == 1.0 && rect_w(enlarged.panel) == 896);
	DD_EXPECT_NEAR(t, enlarged.panel.left - large.left, large.right - enlarged.panel.right, 1.0);
	DD_EXPECT_NEAR(t, enlarged.panel.top - large.top, large.bottom - enlarged.panel.bottom, 1.0);

	int32_t previous_detail = 4;
	for (int32_t height = full_h; height >= 40; height -= 3)
	{
		const ld_rect r = {0, top, 700, top + height};
		const df_sid_monitor_geometry l = df_sid_fit_monitor(r, 1.0, 1, tc, code_font, 0, &scale, true, false);
		const int32_t detail = sid_detail_of(&l);
		char at[64];
		(void)snprintf(at, sizeof at, "in %d pixels", height);

		df_expect_bool_eq(t, true, detail <= previous_detail, at, __FILE__, __LINE__);
		previous_detail = detail;

		if (detail < 4)
		{
			const int32_t bigger_h = df_sid_layout_monitor((ld_rect){0, top, 700, top}, 0.75, 1, tc, code_font,
			                                               detail + 1, 0, true, false)
			                             .height;
			df_expect_bool_eq(t, true, bigger_h > height, at, __FILE__, __LINE__);
		}

		df_expect_i32_eq(t, top + (l.fits ? (height - l.height) / 2 : 0), l.panel.top, at, __FILE__, __LINE__);

		if (l.height <= height)
		{
			df_expect_bool_eq(t, true, scale >= 0.75 && scale <= 1.0, at, __FILE__, __LINE__);
			if (scale < 1.0)
			{
				const double next_s = scale + 0.001 < 1.0 ? scale + 0.001 : 1.0;
				const int32_t next_h = df_sid_layout_monitor((ld_rect){0, top, 700, top}, next_s, 1, tc, code_font,
				                                             detail, 0, true, false)
				                           .height;
				df_expect_bool_eq(t, true, next_h > height, at, __FILE__, __LINE__);
			}
		}
		else
		{
			df_expect_bool_eq(t, true, detail == 0 && scale == 0.75, at, __FILE__, __LINE__);
		}
	}

	df_expect_i32_eq(t, 0, previous_detail, "a space too short for any of it leaves the compact monitor", __FILE__,
	                 __LINE__);
	draw_text_cache_destroy(tc, df_alloc());
}

static void should_fade_sid_register_activity(dd_test* t)
{
	c64_sid_frame_state frames[4];
	memset(frames, 0, sizeof frames);
	frames[1].regs[0] = 1; /* changed two frames before the one shown, and unchanged since */
	frames[2].regs[0] = 1;
	frames[3].regs[0] = 1;
	frames[3].regs[4] = 0x21; /* changed in the frame shown */

	const df_sid_activity activity = df_sid_register_activity(frames, 4);
	df_expect_bool_eq(t, true, activity.values[4] > 0.99f, "a register written with a new value glows", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, activity.values[0] > 0.0f && activity.values[0] < activity.values[4],
	                  "and fades in the frames after", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, activity.values[1] == 0.0f, "a register that never changed stays dark", __FILE__,
	                  __LINE__);
	const df_sid_activity single = df_sid_register_activity(frames, 1);
	df_expect_bool_eq(t, true, single.values[4] == 0.0f, "one frame alone shows no change", __FILE__, __LINE__);
}

static int32_t count_drawn_pixels(const df_image* img)
{
	const uint32_t* row0 = (const uint32_t*)img->pixels.pixels;
	const uint32_t background = row0[0] & UINT32_C(0xFFFFFF);
	int32_t count = 0;
	for (int32_t y = 0; y < img->pixels.height; ++y)
	{
		const uint32_t* row = (const uint32_t*)(img->pixels.pixels + (ptrdiff_t)y * img->pixels.stride);
		for (int32_t x = 0; x < img->pixels.width; ++x)
		{
			if ((row[x] & UINT32_C(0xFFFFFF)) != background)
			{
				++count;
			}
		}
	}
	return count;
}

static int32_t count_changed_pixels(const df_image* a, const df_image* b)
{
	int32_t count = 0;
	for (int32_t y = 0; y < a->pixels.height; ++y)
	{
		const uint32_t* ra = (const uint32_t*)(a->pixels.pixels + (ptrdiff_t)y * a->pixels.stride);
		const uint32_t* rb = (const uint32_t*)(b->pixels.pixels + (ptrdiff_t)y * b->pixels.stride);
		for (int32_t x = 0; x < a->pixels.width; ++x)
		{
			if (((ra[x] ^ rb[x]) & UINT32_C(0xFFFFFF)) != 0)
			{
				++count;
			}
		}
	}
	return count;
}

typedef struct movie_audio_worker_ctx
{
	dd_string path;
	double late;
	const df_image* frame;
} movie_audio_worker_ctx;

static void movie_audio_worker_fn(void* arg)
{
	movie_audio_worker_ctx* ctx = (movie_audio_worker_ctx*)arg;
	df_movie_audio_frames* frames = df_movie_audio_frames_create(ctx->path, 0);
	if (frames != NULL)
	{
		ctx->frame = df_movie_audio_frames_frame(frames, ctx->late, (ld_size){640, 640}, NULL, 0,
		                                         (ld_size){DF_MOVIE_AUDIO_EXTENT_CX, DF_MOVIE_AUDIO_EXTENT_CY});
		df_movie_audio_frames_destroy(frames);
	}
}

// Movie shows an audio clip as Diffractor plays it - a SID tune's or a tracker module's monitor, or the
// visualizer's bars - on a landscape frame under the file's title: frames that follow the music, at any size.
static void should_draw_an_audio_clip_for_a_movie(dd_test* t)
{
	struct
	{
		uint8_t sid_buf[DF_PATH_CAP];
		uint8_t mod_buf[DF_PATH_CAP];
		uint8_t mp3_dir_buf[DF_PATH_CAP];
		uint8_t mp3_buf[DF_PATH_CAP];
		uint8_t junk_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_array sid_bytes;
	df_array mod_bytes;
	df_array_init(&sid_bytes, sizeof(uint8_t));
	df_array_init(&mod_bytes, sizeof(uint8_t));
	(void)df_make_test_sid_tune(&sid_bytes);
	(void)df_make_test_tracker_module(6, &mod_bytes);

	const dd_string sid = df_test_temps_next_path(df_cs(".sid"), dd_slice_of(fixture_scratch->sid_buf,
	                                                                         sizeof fixture_scratch->sid_buf));
	const dd_string mod = df_test_temps_next_path(df_cs(".mod"), dd_slice_of(fixture_scratch->mod_buf,
	                                                                         sizeof fixture_scratch->mod_buf));
	const dd_string mp3_dir = df_test_files_folder(
		dd_slice_of(fixture_scratch->mp3_dir_buf, sizeof fixture_scratch->mp3_dir_buf));
	const dd_string mp3 = path_combine(mp3_dir, df_cs("Games Without Frontiers.mp3"),
	                                   dd_slice_of(fixture_scratch->mp3_buf, sizeof fixture_scratch->mp3_buf));

	df_expect_bool_eq(t, true, df_test_write_file(sid, df_array_bytes(&sid_bytes)), "the sid file is written", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_test_write_file(mod, df_array_bytes(&mod_bytes)), "the mod file is written", __FILE__,
	                  __LINE__);
	df_array_free(&sid_bytes);
	df_array_free(&mod_bytes);

	const struct
	{
		dd_string path;
		double early;
		double late;
	} clips[] = {
		{sid, 0.5, 1.5},
		{mod, 0.3, 2.0},
		{mp3, 5.0, 6.0},
	};

	const ld_size shape = {DF_MOVIE_AUDIO_EXTENT_CX, DF_MOVIE_AUDIO_EXTENT_CY};

	for (size_t i = 0; i < sizeof clips / sizeof clips[0]; ++i)
	{
		const dd_string ext = sys_path_extension(clips[i].path);
		char msg[256];
		(void)snprintf(msg, sizeof msg, "%.*s: Movie draws it", (int)ext.len, (const char*)ext.p);
		df_expect_bool_eq(t, true, df_is_movie_audio(clips[i].path), msg, __FILE__, __LINE__);

		(void)snprintf(msg, sizeof msg, "%.*s: for as long as it plays", (int)ext.len, (const char*)ext.p);
		df_expect_bool_eq(t, true, df_movie_audio_seconds(clips[i].path, 0) > clips[i].late, msg, __FILE__, __LINE__);

		df_movie_audio_frames* frames = df_movie_audio_frames_create(clips[i].path, 0);
		if (!DD_EXPECT(t, frames != NULL))
		{
			continue;
		}
		const df_image* first = df_movie_audio_frames_frame(frames, clips[i].early, (ld_size){960, 960}, NULL, 0,
		                                                    shape);
		const df_image* second = df_movie_audio_frames_frame(frames, clips[i].late, (ld_size){960, 960}, NULL, 0,
		                                                     shape);
		(void)snprintf(msg, sizeof msg, "%.*s: its frames are drawn", (int)ext.len, (const char*)ext.p);
		if (!df_expect_bool_eq(t, true, first != NULL && second != NULL, msg, __FILE__, __LINE__))
		{
			df_image_release(first);
			df_image_release(second);
			df_movie_audio_frames_destroy(frames);
			continue;
		}

		df_expect_bool_eq(t, true, first->pixels.width == 960 && first->pixels.height == 540,
		                  "landscape, as large as fits", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, count_drawn_pixels(first) > 960 * 540 / 20, "with something to see", __FILE__,
		                  __LINE__);
		const int32_t diff12 = count_changed_pixels(first, second);
		df_expect_bool_eq(t, true, diff12 > 200, "and moving with the music", __FILE__, __LINE__);

		const df_image* again = df_movie_audio_frames_frame(frames, clips[i].early, (ld_size){960, 960}, NULL, 0,
		                                                    shape);
		df_expect_bool_eq(t, true, again != NULL && count_changed_pixels(first, again) < diff12,
		                  "going back shows what was there", __FILE__, __LINE__);
		df_image_release(again);

		const df_image* tile = df_movie_audio_frames_frame(frames, clips[i].early, (ld_size){96, 96}, NULL, 0, shape);
		df_expect_bool_eq(t, true, tile != NULL && tile->pixels.width == 96 && tile->pixels.height == 54,
		                  "a tile is the frame made small", __FILE__, __LINE__);
		df_image_release(tile);
		df_image_release(first);
		df_image_release(second);
		df_movie_audio_frames_destroy(frames);

		movie_audio_worker_ctx wctx = {clips[i].path, clips[i].late, NULL};
		sys_thread worker;
		memset(&worker, 0, sizeof worker);
		if (DD_EXPECT_OK(t, sys_thread_start(&worker, movie_audio_worker_fn, &wctx, NULL)))
		{
			sys_thread_join(&worker);
		}
		df_expect_bool_eq(t, true, wctx.frame != NULL && count_drawn_pixels(wctx.frame) > 0, "and is drawn on a worker",
		                  __FILE__, __LINE__);
		df_image_release(wctx.frame);
	}

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (DD_EXPECT(t, decoder != NULL))
	{
		df_expect_bool_eq(t, true, df_open_movie_audio(decoder, sid, DF_MEDIA_INTENT_PLAYBACK, 0),
		                  "a tune's sound opens", __FILE__, __LINE__);
		df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
		const double span = df_av_format_decoder_end_time(decoder) - df_av_format_decoder_start_time(decoder);
		df_expect_bool_eq(t, true, fabs(span - df_movie_audio_seconds(sid, 0)) < 0.1, "spanning the clip", __FILE__,
		                  __LINE__);
		df_av_format_decoder_destroy(decoder);
	}

	const df_movie_audio_tunes tunes = df_movie_audio_songs(sid);
	df_expect_bool_eq(t, true, tunes.count == 3 && tunes.start == 2, "the file's tunes, and the one it starts on",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_movie_audio_seconds(sid, 3) > 0.0, "another of them plays too", __FILE__, __LINE__);

	df_movie_audio_frames* f3 = df_movie_audio_frames_create(sid, 3);
	df_movie_audio_frames* f2 = df_movie_audio_frames_create(sid, 2);
	if (f3 != NULL && f2 != NULL)
	{
		const df_image* tune_frame = df_movie_audio_frames_frame(f3, 0.5, (ld_size){960, 960}, NULL, 0, shape);
		const df_image* start_frame = df_movie_audio_frames_frame(f2, 0.5, (ld_size){960, 960}, NULL, 0, shape);
		df_expect_bool_eq(t, true,
		                  tune_frame != NULL && start_frame != NULL &&
		                      count_changed_pixels(tune_frame, start_frame) > 0,
		                  "and is drawn as itself, named for its number", __FILE__, __LINE__);
		df_image_release(tune_frame);
		df_image_release(start_frame);
	}
	df_movie_audio_frames_destroy(f3);
	df_movie_audio_frames_destroy(f2);

	const dd_string junk_path = df_test_temps_next_path(df_cs(".sid"), dd_slice_of(fixture_scratch->junk_buf,
	                                                                               sizeof fixture_scratch->junk_buf));
	const char junk[] = "not a tune";
	df_expect_bool_eq(t, true, df_test_write_file(junk_path, dd_view_u8_make((const uint8_t*)junk, sizeof junk - 1)),
	                  "write junk sid", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, df_movie_audio_seconds(junk_path, 0), "a file nothing plays has no length", __FILE__,
	                 __LINE__);

	df_movie_audio_shutdown();
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

typedef struct movie_text_worker_ctx
{
	df_movie_text_layer layer;
} movie_text_worker_ctx;

static void movie_text_worker_fn(void* arg)
{
	movie_text_worker_ctx* ctx = (movie_text_worker_ctx*)arg;
	ctx->layer = df_draw_movie_text(df_cs("Lukla"), DF_MOVIE_TEXT_CAPTION, (ld_size){1280, 720}, DF_MOVIE_KIND_MOVIE);
}

// A text screen's words sit in the middle of the frame and a caption in its lower band, white over a soft black
// shadow - a copy of the letters blurred wide behind them, cast in no direction - so either reads over any picture.
// The preview and the render both draw them this way, the render on a worker.
static void should_draw_movie_text_screens_and_captions(dd_test* t)
{
	const ld_size frame = {1920, 1080};

	df_movie_text_layer title = df_draw_movie_text(df_cs("Hiking to\nEverest"), DF_MOVIE_TEXT_SCREEN, frame,
	                                               DF_MOVIE_KIND_MOVIE);
	if (!df_expect_bool_eq(t, true, title.surface != NULL, "a screen's words are drawn", __FILE__, __LINE__))
	{
		return;
	}

	const ld_size size = {title.surface->pixels.width, title.surface->pixels.height};
	df_expect_bool_eq(t, true, abs(title.at.x + size.width / 2 - frame.width / 2) <= 1, "centred across the frame",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, abs(title.at.y + size.height / 2 - frame.height / 2) <= 1, "and down it", __FILE__,
	                  __LINE__);

	int32_t dark = 0;
	int32_t deep = 0;
	int32_t white = 0;
	bool edge_clear = true;
	uint8_t seen_alpha[256];
	memset(seen_alpha, 0, sizeof seen_alpha);

	for (int32_t y = 0; y < size.height; ++y)
	{
		const uint32_t* row = (const uint32_t*)(title.surface->pixels.pixels +
		                                        (ptrdiff_t)y * title.surface->pixels.stride);
		for (int32_t x = 0; x < size.width; ++x)
		{
			const uint32_t pixel = row[x];
			const uint32_t alpha = pixel >> 24;
			const uint32_t r = (pixel >> 16) & 0xFFu;
			const uint32_t g = (pixel >> 8) & 0xFFu;
			const uint32_t b = pixel & 0xFFu;
			const uint32_t brightest = r > g ? (r > b ? r : b) : (g > b ? g : b);
			const bool is_dark = alpha > 0 && brightest < 0x40u;
			if (is_dark)
			{
				++dark;
				seen_alpha[alpha] = 1;
			}
			if (alpha >= 0xC0u && (pixel & 0xFFFFFFu) == 0)
			{
				++deep;
			}
			if (alpha == 255 && (pixel & 0xFFFFFFu) == 0xFFFFFFu)
			{
				++white;
			}
			if ((x == 0 || y == 0 || x == size.width - 1 || y == size.height - 1) && alpha != 0)
			{
				edge_clear = false;
			}
		}
	}

	size_t shade_count = 0;
	for (size_t i = 0; i < 256; ++i)
	{
		shade_count += seen_alpha[i];
	}

	df_expect_bool_eq(t, true, white > 0, "its letters are white", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, dark > 0, "over a black shadow", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, deep > 0, "dark enough beside the letters to set them off a bright picture", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, shade_count >= 32, "soft, in many shades rather than an edge", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, edge_clear, "fading to nothing before the edge of what is drawn", __FILE__, __LINE__);
	df_movie_text_layer_free(&title);

	df_movie_text_layer caption = df_draw_movie_text(df_cs("Namche Bazaar"), DF_MOVIE_TEXT_CAPTION, frame,
	                                                 DF_MOVIE_KIND_MOVIE);
	if (!df_expect_bool_eq(t, true, caption.surface != NULL, "a caption is drawn", __FILE__, __LINE__))
	{
		return;
	}
	const int32_t caption_bottom = caption.at.y + caption.surface->pixels.height;
	df_expect_bool_eq(t, true, caption_bottom > frame.height * 9 / 10 && caption_bottom < frame.height,
	                  "in the frame's lower band", __FILE__, __LINE__);
	df_movie_text_layer_free(&caption);

	df_movie_text_layer heading = df_draw_movie_text(df_cs("Everest"), DF_MOVIE_TEXT_SCREEN, frame,
	                                                 DF_MOVIE_KIND_MOVIE);
	df_movie_text_layer under = df_draw_movie_text(df_cs("Everest"), DF_MOVIE_TEXT_CAPTION, frame, DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true,
	                  heading.surface != NULL && under.surface != NULL &&
	                      under.surface->pixels.height < heading.surface->pixels.height,
	                  "and smaller than a screen's words", __FILE__, __LINE__);

	df_movie_text_layer portrait = df_draw_movie_text(df_cs("Everest"), DF_MOVIE_TEXT_SCREEN, (ld_size){1080, 1920},
	                                                  DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true,
	                  portrait.surface != NULL && heading.surface != NULL &&
	                      portrait.surface->pixels.height == heading.surface->pixels.height,
	                  "sized by the frame's shorter side, so a portrait movie's text is as large", __FILE__, __LINE__);
	df_movie_text_layer_free(&heading);
	df_movie_text_layer_free(&under);
	df_movie_text_layer_free(&portrait);

	df_movie_text_layer empty = df_draw_movie_text(df_cs(""), DF_MOVIE_TEXT_CAPTION, frame, DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true, empty.surface == NULL, "no words draw nothing", __FILE__, __LINE__);
	df_movie_text_layer_free(&empty);

	const ld_size small = {640, 360};
	char credits[2048];
	size_t cpos = 0;
	for (int32_t line = 0; line < 16; ++line)
	{
		const char* s = line == 0 ? "DIRECTED BY" : "\nAlfie, Jana and Zac Walker";
		const size_t slen = strlen(s);
		memcpy(credits + cpos, s, slen);
		cpos += slen;
	}
	credits[cpos] = '\0';
	df_movie_text_layer rolled = df_draw_movie_text(dd_string_make((const uint8_t*)credits, cpos), DF_MOVIE_TEXT_SCREEN,
	                                                small, DF_MOVIE_KIND_MOVIE);
	if (df_expect_bool_eq(t, true, rolled.surface != NULL, "long credits are drawn", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true,
		                  rect_h(rolled.letters) <= small.height * 9 / 10 && rolled.at.y + rolled.letters.top > 0,
		                  "smaller, so every line is in the frame", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, rect_h(rolled.letters) > small.height / 2, "and no smaller than fitting needs",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, rolled.at.y >= 0 && rolled.at.y + rolled.surface->pixels.height <= small.height,
		                  "its shadow reaching no further than the frame", __FILE__, __LINE__);
	}
	df_movie_text_layer_free(&rolled);

	char wide_word[81];
	memset(wide_word, 'W', 80);
	wide_word[80] = '\0';
	df_movie_text_layer word = df_draw_movie_text(df_cs(wide_word), DF_MOVIE_TEXT_CAPTION, small, DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true,
	                  word.surface != NULL && word.at.x >= 0 && word.at.x + word.surface->pixels.width <= small.width,
	                  "a word too long to wrap is set small enough to fit across", __FILE__, __LINE__);
	df_movie_text_layer_free(&word);

	char roll[1024];
	size_t rpos = 0;
	for (int32_t line = 0; line < 80; ++line)
	{
		memcpy(roll + rpos, "Walker\n", 7);
		rpos += 7;
	}
	roll[rpos] = '\0';
	df_movie_text_layer long_roll = df_draw_movie_text(dd_string_make((const uint8_t*)roll, rpos), DF_MOVIE_TEXT_SCREEN,
	                                                   frame, DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true, long_roll.surface != NULL && long_roll.surface->pixels.height <= frame.height,
	                  "credits too tall to draw at their first size are set smaller, not left out", __FILE__, __LINE__);
	df_movie_text_layer_free(&long_roll);

	movie_text_worker_ctx wctx;
	memset(&wctx, 0, sizeof wctx);
	sys_thread worker;
	memset(&worker, 0, sizeof worker);
	if (DD_EXPECT_OK(t, sys_thread_start(&worker, movie_text_worker_fn, &wctx, NULL)))
	{
		sys_thread_join(&worker);
	}
	df_expect_bool_eq(t, true, wctx.layer.surface != NULL, "and the render draws them on its worker", __FILE__,
	                  __LINE__);
	df_movie_text_layer_free(&wctx.layer);

	df_image* screen = df_draw_movie_screen(df_cs("The End"), small, DF_MOVIE_KIND_MOVIE);
	if (!df_expect_bool_eq(t, true,
	                       screen != NULL && screen->pixels.width == small.width &&
	                           screen->pixels.height == small.height,
	                       "a text screen fills the movie's frame", __FILE__, __LINE__))
	{
		df_image_release(screen);
		return;
	}

	const uint32_t corner = ((const uint32_t*)screen->pixels.pixels)[0];
	df_expect_u32_eq(t, DF_MOVIE_SCREEN_BACKGROUND, corner, "its corners are opaque near black", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (DF_MOVIE_SCREEN_BACKGROUND & 0xFFu) <= 0x1Au, "a tenth of the way to white, no more",
	                  __FILE__, __LINE__);
	int32_t lit = 0;
	int32_t shaded = 0;
	const uint32_t* mid_row = (const uint32_t*)(screen->pixels.pixels +
	                                            (ptrdiff_t)(small.height / 2) * screen->pixels.stride);
	for (int32_t x = 0; x < small.width; ++x)
	{
		const uint32_t pixel = mid_row[x];
		if ((pixel & 0xFFFFFFu) == 0xFFFFFFu)
		{
			++lit;
		}
		if ((pixel & 0xFFu) < (DF_MOVIE_SCREEN_BACKGROUND & 0xFFu))
		{
			++shaded;
		}
	}
	df_expect_bool_eq(t, true, lit > 0, "and its words cross the middle in white", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, shaded > 0, "darker than the screen beside them, where the shadow lies", __FILE__,
	                  __LINE__);
	df_image_release(screen);

	df_image* blank_screen = df_draw_movie_screen(df_cs(" "), small, DF_MOVIE_KIND_MOVIE);
	if (DD_EXPECT(t, blank_screen != NULL))
	{
		df_expect_u32_eq(t, UINT32_C(0xff000000), ((const uint32_t*)blank_screen->pixels.pixels)[0],
		                 "a screen with no words is black", __FILE__, __LINE__);
		df_image_release(blank_screen);
	}
}

// docs/movie.md#youtube-shorts: a Short keeps its words clear of what YouTube lays over it - the fifth along its foot
// and the buttons down its right edge - fills its frame with an audio clip's monitor, as a video's picture fills it,
// and puts a picture of another shape whole over a blurred, darkened copy of itself rather than between black bars.
static void should_draw_a_youtube_short(dd_test* t)
{
	const df_movie_kind is_short = DF_MOVIE_KIND_YOUTUBE_SHORT;
	const ld_size frame = {DF_MOVIE_SHORT_EXTENT_CX, DF_MOVIE_SHORT_EXTENT_CY};
	const int32_t clear_below = (int32_t)((double)frame.height * (1.0 - DF_MOVIE_SHORT_BOTTOM_RESERVE));
	const int32_t clear_side = (int32_t)((double)frame.width * DF_MOVIE_SHORT_SIDE_RESERVE);

	df_movie_text_layer caption = df_draw_movie_text(df_cs("Namche Bazaar, on the way up"), DF_MOVIE_TEXT_CAPTION,
	                                                 frame, is_short);
	if (!df_expect_bool_eq(t, true, caption.surface != NULL, "a Short's caption is drawn", __FILE__, __LINE__))
	{
		return;
	}
	const int32_t caption_bottom = caption.at.y + caption.letters.bottom;
	df_expect_bool_eq(t, true, caption_bottom <= clear_below && caption_bottom > frame.height / 2,
	                  "above the fifth YouTube covers", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  caption.at.x + caption.letters.left >= clear_side - 1 &&
	                      caption.at.x + caption.letters.right <= frame.width - clear_side + 1,
	                  "and inside the width its buttons leave", __FILE__, __LINE__);

	df_movie_text_layer movie_caption = df_draw_movie_text(df_cs("Namche Bazaar, on the way up"), DF_MOVIE_TEXT_CAPTION,
	                                                       frame, DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true, movie_caption.surface != NULL && movie_caption.at.y > caption.at.y,
	                  "where a movie's sits lower, in its own lower band", __FILE__, __LINE__);
	df_movie_text_layer_free(&caption);
	df_movie_text_layer_free(&movie_caption);

	df_movie_text_layer words = df_draw_movie_text(df_cs("Everest"), DF_MOVIE_TEXT_SCREEN, frame, is_short);
	if (!df_expect_bool_eq(t, true, words.surface != NULL, "a Short's screen has its words", __FILE__, __LINE__))
	{
		return;
	}
	const int32_t middle = words.at.y + (words.letters.top + words.letters.bottom) / 2;
	df_expect_bool_eq(t, true, abs(middle - clear_below / 2) <= 2, "in the middle of what YouTube leaves clear",
	                  __FILE__, __LINE__);
	df_movie_text_layer_free(&words);

	df_expect_bool_eq(t, true, df_movie_needs_backdrop((ld_size){1920, 1080}, frame), "a landscape picture needs one",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_needs_backdrop((ld_size){720, 1280}, frame),
	                  "a picture of the Short's shape does not", __FILE__, __LINE__);

	df_image* wide = df_image_create(DD_PIXEL_BGRA8, 400, 100);
	if (!DD_EXPECT(t, wide != NULL))
	{
		return;
	}
	for (int32_t y = 0; y < 100; ++y)
	{
		uint32_t* row = (uint32_t*)(wide->pixels.pixels + (ptrdiff_t)y * wide->pixels.stride);
		for (int32_t x = 0; x < 400; ++x)
		{
			row[x] = x < 200 ? UINT32_C(0xffff4020) : UINT32_C(0xff20c0ff);
		}
	}

	df_image* backdrop = df_make_movie_backdrop(wide, frame);
	df_image_release(wide);
	if (!df_expect_bool_eq(t, true,
	                       backdrop != NULL && backdrop->pixels.width == frame.width / 16 &&
	                           backdrop->pixels.height == frame.height / 16,
	                       "a backdrop is made small, in the frame's shape", __FILE__, __LINE__))
	{
		df_image_release(backdrop);
		return;
	}

	uint32_t brightest = 0;
	int32_t lit = 0;
	for (int32_t y = 0; y < backdrop->pixels.height; ++y)
	{
		const uint32_t* row = (const uint32_t*)(backdrop->pixels.pixels + (ptrdiff_t)y * backdrop->pixels.stride);
		for (int32_t x = 0; x < backdrop->pixels.width; ++x)
		{
			const uint32_t pixel = row[x];
			const uint32_t r = (pixel >> 16) & 0xFFu;
			const uint32_t g = (pixel >> 8) & 0xFFu;
			const uint32_t b = pixel & 0xFFu;
			const uint32_t most = r > g ? (r > b ? r : b) : (g > b ? g : b);
			if (most > brightest)
			{
				brightest = most;
			}
			if (most > 0x20u)
			{
				++lit;
			}
		}
	}
	df_expect_bool_eq(t, true, brightest > 0 && brightest <= 0x80u, "dark", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, lit > backdrop->pixels.width * backdrop->pixels.height / 2,
	                  "but still the picture's own", __FILE__, __LINE__);
	df_image_release(backdrop);

	df_array sid_bytes;
	df_array_init(&sid_bytes, sizeof(uint8_t));
	(void)df_make_test_sid_tune(&sid_bytes);
	uint8_t sid_buf[DF_PATH_CAP];
	const dd_string sid = df_test_temps_next_path(df_cs(".sid"), dd_slice_of(sid_buf, sizeof sid_buf));
	df_expect_bool_eq(t, true, df_test_write_file(sid, df_array_bytes(&sid_bytes)), "the tune is written", __FILE__,
	                  __LINE__);
	df_array_free(&sid_bytes);

	df_movie_audio_frames* frames = df_movie_audio_frames_create(sid, 0);
	if (DD_EXPECT(t, frames != NULL))
	{
		const df_image* upright = df_movie_audio_frames_frame(frames, 0.5, (ld_size){960, 960}, NULL, 0, frame);
		if (df_expect_bool_eq(t, true, upright != NULL && upright->pixels.width == 540 && upright->pixels.height == 960,
		                      "an audio clip is drawn upright", __FILE__, __LINE__))
		{
			const int32_t w = upright->pixels.width;
			const int32_t h = upright->pixels.height;
			const uint32_t background = ((const uint32_t*)(upright->pixels.pixels +
			                                               (ptrdiff_t)(h - 1) * upright->pixels.stride))[0];
			int32_t left = w;
			int32_t top = h;
			int32_t right = 0;
			int32_t bottom = 0;
			for (int32_t y = 0; y < h; ++y)
			{
				const uint32_t* row = (const uint32_t*)(upright->pixels.pixels + (ptrdiff_t)y * upright->pixels.stride);
				for (int32_t x = 0; x < w; ++x)
				{
					if (row[x] == background)
					{
						continue;
					}
					if (x < left)
					{
						left = x;
					}
					if (y < top)
					{
						top = y;
					}
					if (x + 1 > right)
					{
						right = x + 1;
					}
					if (y + 1 > bottom)
					{
						bottom = y + 1;
					}
				}
			}
			df_expect_bool_eq(t, true, left <= w / 20 && right >= w - w / 20, "its monitor across the frame", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, true, top <= h / 10 && bottom >= h * 17 / 20, "and down it, title to foot", __FILE__,
			                  __LINE__);
		}
		df_image_release(upright);
		df_movie_audio_frames_destroy(frames);
	}

	df_movie_audio_shutdown();
}

// The monitor's moving parts are what the vertex buffer draws: each in its place, following the tune from
// present to present without the monitor drawing again, and asking for the scene to be rebuilt only when the
// text beside them has fallen behind or the tune has changed - and for nothing once the monitor is off screen.
static void should_move_the_sid_monitor_with_the_tune(dd_test* t)
{
	df_array sid_bytes;
	df_array_init(&sid_bytes, sizeof(uint8_t));
	(void)df_make_test_sid_tune(&sid_bytes);
	uint8_t sid_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".sid"), dd_slice_of(sid_buf, sizeof sid_buf));
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&sid_bytes)), "the tune is written", __FILE__,
	                  __LINE__);
	df_array_free(&sid_bytes);

	df_av_sid_render* render = df_own_sid_render(path, 0, 1.0);
	if (!DD_EXPECT(t, render != NULL))
	{
		return;
	}
	c64_sid_render* handle = df_av_sid_render_handle(render);

	{
		sys_file sf;
		memset(&sf, 0, sizeof sf);
		sys_open_mode om = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, true};
		if (DD_EXPECT(t, sys_file_open(path, om, &sf, NULL) == DD_OK))
		{
			const dd_file_reader reader = sys_file_reader(&sf);
			df_expect_bool_eq(t, true, c64_sid_render_load(handle, &reader) == DD_OK, "the tune loads", __FILE__,
			                  __LINE__);
			sys_file_close(&sf);
		}
	}

	df_array pcm;
	df_array_init(&pcm, sizeof(int16_t));
	(void)df_array_reserve(&pcm, C64_SID_SAMPLE_RATE / 2);
	pcm.count = C64_SID_SAMPLE_RATE / 2;
	size_t got = 0;
	df_expect_bool_eq(t, true,
	                  c64_sid_render_read(handle, 0, (dd_slice_i16){(int16_t*)pcm.p, pcm.count}, &got) == DD_OK &&
	                      got == pcm.count,
	                  "and plays", __FILE__, __LINE__);
	df_array_free(&pcm);

	const double position = 0.25;
	c64_sid_frame_state state;
	memset(&state, 0, sizeof state);
	df_expect_bool_eq(t, true, c64_sid_render_frame_at(handle, position, &state), "the frame shown has been played",
	                  __FILE__, __LINE__);

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	if (DD_EXPECT(t, display != NULL))
	{
		(void)df_av_sid_render_retain(render);
		display->sid = render;
		display->sid_mix.solo = -1;
		display->has_position_override = true;
		display->position_override = position;

		draw_text_host text_host;
		draw_text_cache* tc = create_test_text_cache(t, &text_host);
		if (tc != NULL)
		{
			typedef struct sid_test_block
			{
				ui_view view;
				ui_canvas_state canvas;
			} sid_test_block;
			static const ui_def sid_test_def[] = {
				{.kind = UI_CANVAS, .id = 1, .state = offsetof(sid_test_block, canvas)},
			};
			sid_test_block block;
			memset(&block, 0, sizeof block);
			block.view.def = sid_test_def;
			block.view.count = 1;
			block.view.size = sizeof block;

			df_sid_monitor_state mon;
			df_sid_monitor_init(&mon, display, true, false);
			mon.canvas.control.row = 1;

			draw_list list;
			memset(&list, 0, sizeof list);
			dd_arena draw_arena;
			dd_arena_init_growable(&draw_arena, t->alloc, 8192);
			dd_arena scratch;
			dd_arena_init_growable(&scratch, t->alloc, 4096);

			draw_recorder rec = draw_list_begin(&list, &draw_arena);
			ui_paint_event pe;
			memset(&pe, 0, sizeof pe);
			pe.rec = &rec;
			pe.text = tc;
			pe.scratch = &scratch;
			pe.pixels = (ld_rect){0, 0, 1200, 600};
			pe.scale = 1.0f;
			pe.now = 10.0;
			df_sid_monitor_paint(&mon, &block.view, &pe);
			(void)draw_list_end(&rec);

			const draw_cmd_view cmds = draw_list_commands(&list);
			df_expect_bool_eq(t, true, cmds.len > 0, "placing the parts draws them", __FILE__, __LINE__);

			int32_t v0_rects = 0;
			int32_t scope_rects = 0;
			for (size_t i = 0; i < cmds.len; ++i)
			{
				if (cmds.p[i].op == DRAW_OP_FILL_RECT)
				{
					const ld_rect r = cmds.p[i].p.rect.rect;
					if (r.left >= mon.drawn.voices[0].left && r.right <= mon.drawn.voices[0].right &&
					    r.top >= mon.drawn.voices[0].top && r.bottom <= mon.drawn.voices[0].bottom)
					{
						++v0_rects;
					}
					if (r.left >= mon.drawn.output.left && r.right <= mon.drawn.output.right &&
					    r.top >= mon.drawn.output.top && r.bottom <= mon.drawn.output.bottom)
					{
						++scope_rects;
					}
				}
			}
			df_expect_bool_eq(t, true, v0_rects > 100, "its waveform is traced where its shape goes", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, true, (state.regs[4] & 1u) != 0, "its gate is lit", __FILE__, __LINE__);
			df_expect_bool_eq(t, false, (state.regs[11] & 1u) != 0, "and the others' are not", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, scope_rects > 100, "the output is traced", __FILE__, __LINE__);
			df_expect_i32_eq(t, 15, (int32_t)(state.regs[0x18] & 0x0Fu), "all fifteen volume steps are lit", __FILE__,
			                 __LINE__);
			c64_sid_frame_state prev_state;
			memset(&prev_state, 0, sizeof prev_state);
			(void)c64_sid_render_frame_at(handle, position - 0.02, &prev_state);
			df_expect_bool_eq(t, true, state.regs[0] != prev_state.regs[0],
			                  "the register the tune writes every frame glows", __FILE__, __LINE__);
			df_expect_bool_eq(t, false, state.regs[1] != prev_state.regs[1], "one it set once and left does not",
			                  __FILE__, __LINE__);

			dd_arena_free(&draw_arena);

			const uint32_t updates_before = mon.canvas.updates;
			const uint32_t step_same = df_sid_monitor_step(&mon, &block.view, &(ui_step){.now = 10.01, .dt = 0.01f});
			df_expect_u32_eq(t, UI_DEFAULT, step_same, "nothing to do at the same position", __FILE__, __LINE__);
			df_expect_u32_eq(t, updates_before, mon.canvas.updates, "so nothing is drawn again", __FILE__, __LINE__);

			display->position_override = position + 0.02;
			const uint32_t step_move = df_sid_monitor_step(&mon, &block.view, &(ui_step){.now = 10.02, .dt = 0.01f});
			df_expect_u32_eq(t, UI_DONE, step_move, "a later position moves the parts", __FILE__, __LINE__);
			df_expect_u32_eq(t, updates_before + 1, mon.canvas.updates, "by drawing them again", __FILE__, __LINE__);

			display->position_override = mon.built_position;
			const uint32_t step_text = df_sid_monitor_step(&mon, &block.view, &(ui_step){.now = 10.15, .dt = 0.01f});
			df_expect_u32_eq(t, UI_DEFAULT, step_text, "values out of date for a tenth of a second rebuild the scene",
			                 __FILE__, __LINE__);

			df_sid_monitor_tune_changed(&mon, &block.view);
			df_expect_u32_eq(t, UI_DONE, df_sid_monitor_step(&mon, &block.view, &(ui_step){.now = 10.16, .dt = 0.01f}),
			                 "so does another tune, whose parts only the monitor can place", __FILE__, __LINE__);

			mon.text_time = 10.16;
			const uint32_t step_offscreen = df_sid_monitor_step(&mon, &block.view,
			                                                    &(ui_step){.now = 13.0, .dt = 0.01f});
			df_expect_u32_eq(t, UI_DEFAULT, step_offscreen,
			                 "a monitor not drawn for seconds is off screen, and asks for nothing", __FILE__, __LINE__);

			display->sid_mix.solo = 1;
			memset(&list, 0, sizeof list);
			dd_arena_init_growable(&draw_arena, t->alloc, 8192);
			rec = draw_list_begin(&list, &draw_arena);
			pe.rec = &rec;
			pe.now = 20.0;
			df_sid_monitor_paint(&mon, &block.view, &pe);
			(void)draw_list_end(&rec);
			const draw_cmd_view solo_cmds = draw_list_commands(&list);
			bool all_faded = true;
			for (size_t i = 0; i < solo_cmds.len; ++i)
			{
				if (solo_cmds.p[i].op == DRAW_OP_FILL_RECT)
				{
					const ld_rect r = solo_cmds.p[i].p.rect.rect;
					if (r.left >= mon.drawn.voices[0].left && r.right <= mon.drawn.voices[0].right &&
					    r.top > mon.drawn.voices[0].top + 10 && r.bottom < mon.drawn.voices[0].bottom - 10)
					{
						if (solo_cmds.p[i].p.rect.colour.a >= 128)
						{
							all_faded = false;
						}
					}
				}
			}
			df_expect_bool_eq(t, true, all_faded, "a voice the solo silences is drawn faded", __FILE__, __LINE__);
			dd_arena_free(&draw_arena);
			dd_arena_free(&scratch);
			draw_text_cache_destroy(tc, df_alloc());
		}
		df_display_state_release(display);
	}
	df_common_display_state_free(&common);
	df_av_sid_render_release(render);
}

// Mute and Solo act on release, and the panel can be rebuilt while the button is held - the tune ends, the
// folder refreshes - destroying the monitor the press was made on. The monitor here lives in storage that is
// cleared as it goes, so an action still holding the monitor finds a null display and faults at the release,
// rather than reading what a freed block usually still holds and passing. Capturing `this` again fails so.
static void should_keep_music_scrubbers_usable_in_narrow_panels(dd_test* t)
{
	const ld_rectf compact = {0.0f, 0.0f, 160.0f, 36.0f};
	const ld_rectf track = df_scrubber_track_bounds(compact, 40.0f);
	df_expect_f64_eq(t, 160.0, (double)track.width, "a narrow monitor retains its full seeking range", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, track.height < compact.height, "time labels have their own row below the track",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, compact.height >= 16.0f * 2.0f, "the stacked transport measures both rows", __FILE__,
	                  __LINE__);

	const ld_rectf wide = {0.0f, 0.0f, 600.0f, 24.0f};
	const ld_rectf wide_track = df_scrubber_track_bounds(wide, 40.0f);
	df_expect_bool_eq(t, true, wide_track.x > 0.0f && wide_track.x + wide_track.width < 600.0f,
	                  "wide transports keep the familiar inline time labels", __FILE__, __LINE__);
}

// A tracker channel shows less of each cell before any channel is scrolled away: the volume column goes first,
// then the effect, then the instrument, leaving the note - and only when even notes do not fit are the
// channels stepped through.
static void should_fit_every_tracker_channel_before_any_scrolls_away(dd_test* t)
{
	const dd_string cell = df_cs("C-5 01 v64 C20");
	uint8_t buf[64];

	df_expect_text_eq(t, df_cs("C-5 01 v64 C20"),
	                  df_tracker_cell_text(cell, DF_TRACKER_CELL_FULL, dd_slice_of(buf, sizeof buf)), "the whole cell",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("C-5 01 C20"),
	                  df_tracker_cell_text(cell, DF_TRACKER_CELL_EFFECT, dd_slice_of(buf, sizeof buf)),
	                  "without its volume", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("C-5 01"),
	                  df_tracker_cell_text(cell, DF_TRACKER_CELL_INSTRUMENT, dd_slice_of(buf, sizeof buf)),
	                  "its note and instrument", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("C-5"), df_tracker_cell_text(cell, DF_TRACKER_CELL_NOTE, dd_slice_of(buf, sizeof buf)),
	                  "its note alone", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("... .. ..."),
	                  df_tracker_cell_text(df_cs("... .. .. ..."), DF_TRACKER_CELL_EFFECT,
	                                       dd_slice_of(buf, sizeof buf)),
	                  "an empty cell is cut alike", __FILE__, __LINE__);

	df_tracker_grid_fit fit = df_tracker_fit_grid(cell, 4, 500.0, 8.0);
	df_expect_bool_eq(t, true, fit.detail == DF_TRACKER_CELL_FULL && fit.visible_channels == 4,
	                  "four channels fit whole in 500 pixels", __FILE__, __LINE__);
	df_expect_i32_eq(t, 14, fit.cell_chars, "at the cell's own width", __FILE__, __LINE__);

	fit = df_tracker_fit_grid(cell, 8, 500.0, 8.0);
	df_expect_bool_eq(t, true, fit.detail == DF_TRACKER_CELL_INSTRUMENT && fit.visible_channels == 8,
	                  "eight fit with their notes and instruments", __FILE__, __LINE__);

	fit = df_tracker_fit_grid(cell, 32, 500.0, 8.0);
	df_expect_bool_eq(t, true, fit.detail == DF_TRACKER_CELL_NOTE && fit.visible_channels == 15,
	                  "thirty-two show their notes, as many at once as fit", __FILE__, __LINE__);
}

static void should_keep_tracker_channel_headers_in_view(dd_test* t)
{
	struct
	{
		uint8_t mod_buf[DF_PATH_CAP];
		df_common_display_state common;
		df_tracker_monitor_state monitor;
		uint8_t arena_buf[65536];
		df_tracker_monitor_state frame_monitor;
		df_tracker_frame_state frame;
		df_tracker_bank_state bank;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_array mod_bytes;
	df_array_init(&mod_bytes, sizeof(uint8_t));
	(void)df_make_test_tracker_module(6, &mod_bytes);
	const dd_string path = df_test_temps_next_path(df_cs(".mod"), dd_slice_of(fixture_scratch->mod_buf,
	                                                                          sizeof fixture_scratch->mod_buf));
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&mod_bytes)),
	                  "the tracker UI fixture is written", __FILE__, __LINE__);
	df_array_free(&mod_bytes);

	df_tracker_tune_render* render = df_tracker_tune_render_create(path, NULL);
	if (!DD_EXPECT(t, render != NULL))
	{
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_expect_bool_eq(t, true, df_tracker_tune_render_load(render), "tracker loads", __FILE__, __LINE__);

	df_array pcm;
	df_array_init(&pcm, sizeof(float));
	(void)df_array_reserve(&pcm, DF_TRACKER_SAMPLE_RATE * 2);
	pcm.count = DF_TRACKER_SAMPLE_RATE * 2;
	const size_t read_frames = df_tracker_tune_render_read(render, 0, (dd_slice_f32){(float*)pcm.p, pcm.count});
	df_expect_size_eq(t, DF_TRACKER_SAMPLE_RATE, read_frames, "native playback publishes real pattern data for the UI",
	                  __FILE__, __LINE__);
	df_array_free(&pcm);

	const df_tracker_tune_details* details = df_tracker_tune_render_details(render);
	if (!DD_EXPECT(t, details != NULL && details->channels.count == 4))
	{
		df_tracker_tune_details_release(details);
		df_tracker_tune_render_release(render);
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_expect_size_eq(t, 4, details->empty_channels.count, "the module has four channels", __FILE__, __LINE__);
	if (details->empty_channels.count == 4)
	{
		const uint8_t* emp = (const uint8_t*)details->empty_channels.p;
		df_expect_bool_eq(t, true, emp[0] == 0 && emp[1] == 0 && emp[2] == 1 && emp[3] == 1,
		                  "the last two with nothing in any pattern", __FILE__, __LINE__);
	}

	df_common_display_state_init(&fixture_scratch->common);
	df_display_state* display = df_display_state_create(&fixture_scratch->common);
	if (!DD_EXPECT(t, display != NULL))
	{
		df_tracker_tune_details_release(details);
		df_tracker_tune_render_release(render);
		df_common_display_state_free(&fixture_scratch->common);
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	(void)df_tracker_tune_render_retain(render);
	display->tracker = render;
	display->tracker_follow = true;
	set_test_display(fx, display);

	draw_text_host thost;
	draw_text_cache* tc = create_test_text_cache(t, &thost);
	if (tc == NULL)
	{
		df_tracker_tune_details_release(details);
		df_tracker_tune_render_release(render);
		df_display_state_release(display);
		set_test_display(fx, NULL);
		df_common_display_state_free(&fixture_scratch->common);
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_tracker_monitor_init(&fixture_scratch->monitor, display, true);
	const int32_t nat_h = df_tracker_monitor_measure_height(&fixture_scratch->monitor, tc, 1.0f, 1000);
	df_expect_bool_eq(t, true, nat_h > 0, "monitor measures positive height", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, fixture_scratch->monitor.fit.visible_channels, "which the grid leaves out", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->monitor.fit.detail == DF_TRACKER_CELL_FULL, "whole, in a wide panel",
	                  __FILE__, __LINE__);

	dd_arena arena;
	dd_arena_init_growable_over(&arena, dd_slice_of(fixture_scratch->arena_buf, sizeof fixture_scratch->arena_buf),
	                            df_alloc(), 65536);
	draw_list dlist;
	memset(&dlist, 0, sizeof dlist);
	draw_recorder rec = draw_list_begin(&dlist, &arena);
	ui_paint_event pe;
	memset(&pe, 0, sizeof pe);
	pe.rec = &rec;
	pe.text = tc;
	pe.scratch = &arena;
	pe.scale = 1.0f;
	pe.pixels = (ld_rect){0, 0, 1000, nat_h};
	df_tracker_monitor_paint(&fixture_scratch->monitor, NULL, &pe);
	(void)draw_list_end(&rec);

	df_expect_bool_eq(t, true, fixture_scratch->monitor.header.bottom <= fixture_scratch->monitor.grid.top,
	                  "the header is above the rows", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, rect_w(fixture_scratch->monitor.grid) < rect_w(fixture_scratch->monitor.bounds) / 2,
	                  "two channels need less than the panel", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  abs((fixture_scratch->monitor.grid.left - fixture_scratch->monitor.bounds.left) -
	                      (fixture_scratch->monitor.bounds.right - fixture_scratch->monitor.grid.right)) <= 1,
	                  "so the table stands in its middle", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->monitor.header.left == fixture_scratch->monitor.grid.left &&
	                      fixture_scratch->monitor.header.right == fixture_scratch->monitor.grid.right,
	                  "its header over its rows", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, fixture_scratch->monitor.visible_header_count, "a header for each channel shown", __FILE__,
	                 __LINE__);
	for (int32_t c = 0; c < fixture_scratch->monitor.visible_header_count; ++c)
	{
		const ld_point mc = {fixture_scratch->monitor.mutes[c].left + rect_w(fixture_scratch->monitor.mutes[c]) / 2,
		                     fixture_scratch->monitor.mutes[c].top + rect_h(fixture_scratch->monitor.mutes[c]) / 2};
		const ld_point sc = {fixture_scratch->monitor.solos[c].left + rect_w(fixture_scratch->monitor.solos[c]) / 2,
		                     fixture_scratch->monitor.solos[c].top + rect_h(fixture_scratch->monitor.solos[c]) / 2};
		df_expect_bool_eq(t, true,
		                  rect_contains_pt(fixture_scratch->monitor.headers[c], mc) &&
		                      rect_contains_pt(fixture_scratch->monitor.headers[c], sc),
		                  "mute and solo are in the channel's header", __FILE__, __LINE__);
		if (c > 0)
		{
			df_expect_bool_eq(t, true,
			                  fixture_scratch->monitor.headers[c].left > fixture_scratch->monitor.headers[c - 1].right,
			                  "the channels do not overlap", __FILE__, __LINE__);
		}
	}
	bool has_ch2_label = false;
	const draw_cmd_view cmds = draw_list_commands(&dlist);
	for (size_t i = 0; i < cmds.len; ++i)
	{
		if (cmds.p[i].op == DRAW_OP_TEXT &&
		    rect_contains_pt(fixture_scratch->monitor.headers[1], cmds.p[i].p.text.origin))
		{
			has_ch2_label = true;
			break;
		}
	}
	df_expect_bool_eq(t, true, has_ch2_label && fixture_scratch->monitor.channels[1] == 1,
	                  "each channel is numbered in its header", __FILE__, __LINE__);

	df_tracker_monitor_init(&fixture_scratch->frame_monitor, display, false);
	const int32_t frame_h = df_tracker_monitor_measure_height(&fixture_scratch->frame_monitor, tc, 1.0f, 1000);
	df_expect_bool_eq(t, true, frame_h <= nat_h, "a frame's monitor has no controls", __FILE__, __LINE__);
	memset(&dlist, 0, sizeof dlist);
	rec = draw_list_begin(&dlist, &arena);
	pe.rec = &rec;
	pe.pixels = (ld_rect){20, 30, 1020, 30 + frame_h};
	df_tracker_monitor_paint(&fixture_scratch->frame_monitor, NULL, &pe);
	(void)draw_list_end(&rec);
	df_expect_bool_eq(t, true, rect_h(fixture_scratch->frame_monitor.header) < rect_h(fixture_scratch->monitor.header),
	                  "and its header is the shorter for it", __FILE__, __LINE__);
	df_tracker_monitor_destroy(&fixture_scratch->frame_monitor);

	const int32_t narrow_h = df_tracker_monitor_measure_height(&fixture_scratch->monitor, tc, 1.0f, 200);
	df_expect_i32_eq(t, 2, fixture_scratch->monitor.fit.visible_channels,
	                 "every channel stays in sight in a narrow panel", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->monitor.fit.detail != DF_TRACKER_CELL_FULL, "with less of each cell",
	                  __FILE__, __LINE__);

	memset(&dlist, 0, sizeof dlist);
	rec = draw_list_begin(&dlist, &arena);
	pe.rec = &rec;
	pe.pixels = (ld_rect){0, 0, 200, narrow_h};
	df_tracker_monitor_paint(&fixture_scratch->monitor, NULL, &pe);
	(void)draw_list_end(&rec);
	const int32_t rows_natural = fixture_scratch->monitor.rows_visible;

	memset(&dlist, 0, sizeof dlist);
	rec = draw_list_begin(&dlist, &arena);
	pe.rec = &rec;
	pe.pixels = (ld_rect){0, 0, 200, narrow_h / 2};
	df_tracker_monitor_paint(&fixture_scratch->monitor, NULL, &pe);
	(void)draw_list_end(&rec);
	df_expect_bool_eq(t, true,
	                  fixture_scratch->monitor.rows_visible < rows_natural &&
	                      fixture_scratch->monitor.rows_visible >= 5,
	                  "fewer rows, but some", __FILE__, __LINE__);

	memset(&dlist, 0, sizeof dlist);
	rec = draw_list_begin(&dlist, &arena);
	pe.rec = &rec;
	pe.pixels = (ld_rect){0, 0, 200, narrow_h};
	df_tracker_monitor_paint(&fixture_scratch->monitor, NULL, &pe);
	(void)draw_list_end(&rec);
	df_expect_bool_eq(t, true, display->tracker_follow, "the pattern follows playback to begin with", __FILE__,
	                  __LINE__);
	const ld_pointf grid_center = {(float)(fixture_scratch->monitor.grid.left +
	                                       rect_w(fixture_scratch->monitor.grid) / 2),
	                               (float)(fixture_scratch->monitor.grid.top +
	                                       rect_h(fixture_scratch->monitor.grid) / 2)};
	const ui_input wheel_in = {.kind = UI_IN_WHEEL, .at = grid_center, .delta = {0.0f, -1.0f}};
	df_expect_u32_eq(t, UI_DONE, df_tracker_monitor_pointer(&fixture_scratch->monitor, NULL, &wheel_in),
	                 "the wheel scrolls the pattern", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, display->tracker_follow, "which stops it following", __FILE__, __LINE__);
	const ui_input wheel_out = {.kind = UI_IN_WHEEL, .at = {-100.0f, -100.0f}, .delta = {0.0f, 1.0f}};
	df_expect_u32_eq(t, UI_DEFAULT, df_tracker_monitor_pointer(&fixture_scratch->monitor, NULL, &wheel_out),
	                 "a wheel elsewhere is another panel's", __FILE__, __LINE__);

	const ld_pointf follow_pt = {(float)(fixture_scratch->monitor.follow.left +
	                                     rect_w(fixture_scratch->monitor.follow) / 2),
	                             (float)(fixture_scratch->monitor.follow.top +
	                                     rect_h(fixture_scratch->monitor.follow) / 2)};
	const ui_input down_follow = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = follow_pt};
	const ui_input up_follow = {.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = follow_pt};
	df_expect_u32_eq(t, UI_DONE, df_tracker_monitor_pointer(&fixture_scratch->monitor, NULL, &down_follow),
	                 "something to press", __FILE__, __LINE__);
	(void)df_tracker_monitor_pointer(&fixture_scratch->monitor, NULL, &up_follow);
	df_expect_bool_eq(t, true, display->tracker_follow, "Follow playback follows again", __FILE__, __LINE__);

	const ld_pointf mute_pt = {(float)(fixture_scratch->monitor.mutes[1].left +
	                                   rect_w(fixture_scratch->monitor.mutes[1]) / 2),
	                           (float)(fixture_scratch->monitor.mutes[1].top +
	                                   rect_h(fixture_scratch->monitor.mutes[1]) / 2)};
	(void)df_tracker_monitor_pointer(&fixture_scratch->monitor, NULL,
	                                 &(ui_input){.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = mute_pt});
	(void)df_tracker_monitor_pointer(&fixture_scratch->monitor, NULL,
	                                 &(ui_input){.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = mute_pt});
	df_expect_bool_eq(t, true, df_tracker_channel_mix_is_silent(&display->tracker_mix, 1),
	                  "a channel's mute silences it", __FILE__, __LINE__);

	const ld_pointf solo_pt = {(float)(fixture_scratch->monitor.solos[0].left +
	                                   rect_w(fixture_scratch->monitor.solos[0]) / 2),
	                           (float)(fixture_scratch->monitor.solos[0].top +
	                                   rect_h(fixture_scratch->monitor.solos[0]) / 2)};
	(void)df_tracker_monitor_pointer(&fixture_scratch->monitor, NULL,
	                                 &(ui_input){.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = solo_pt});
	(void)df_tracker_monitor_pointer(&fixture_scratch->monitor, NULL,
	                                 &(ui_input){.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = solo_pt});
	df_expect_i32_eq(t, 0, display->tracker_mix.solo, "and its solo leaves it alone", __FILE__, __LINE__);
	dd_arena_free(&arena);

	df_tracker_frame_state_init(&fixture_scratch->frame);
	df_expect_bool_eq(t, true,
	                  df_tracker_tune_render_frame_at(render, 0.0, &fixture_scratch->frame) &&
	                      fixture_scratch->frame.pattern != NULL,
	                  "the current pattern exists", __FILE__, __LINE__);
	if (fixture_scratch->frame.pattern != NULL && fixture_scratch->frame.pattern->cells.count > 0 &&
	    details->sample_use.count > 0)
	{
		const df_tracker_bank_use* triangle = (const df_tracker_bank_use*)df_array_at(&details->sample_use, 0);
		uint8_t note_buf[16];
		uint8_t range_buf[32];
		const dd_string note_name = df_tracker_note_name(triangle->lowest, dd_slice_of(note_buf, sizeof note_buf));
		const dd_string range = df_tracker_note_range(triangle, dd_slice_of(range_buf, sizeof range_buf));
		const df_tracker_pattern_cell* c0 = (const df_tracker_pattern_cell*)
			df_array_at(&fixture_scratch->frame.pattern->cells, 0);
		df_expect_text_eq(t, dd_string_make(c0->text.p, c0->text.len >= 3 ? 3 : c0->text.len), note_name,
		                  "a note is named as the decoder names it", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, range.len > 0, "a range runs from the lowest note to the highest", __FILE__,
		                  __LINE__);
		if (details->sample_use.count > 1)
		{
			const df_tracker_bank_use* unused = (const df_tracker_bank_use*)df_array_at(&details->sample_use, 1);
			df_expect_text_eq(t, df_string_empty(),
			                  df_tracker_note_range(unused, dd_slice_of(range_buf, sizeof range_buf)),
			                  "and nothing for a sample never played", __FILE__, __LINE__);
		}
	}
	df_tracker_frame_state_free(&fixture_scratch->frame);

	df_tracker_bank_init(&fixture_scratch->bank);
	df_tracker_bank_bind(&fixture_scratch->bank, NULL, 1, 2, details);
	df_expect_bool_eq(t, true, fixture_scratch->bank.samples.rows.count > 0, "the samples are a panel of the stack",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_tracker_bank_fields[4].label == DF_T_TRACKER_NOTES &&
	                      df_tracker_bank_fields[5].label == DF_T_TRACKER_RANGE &&
	                      df_tracker_bank_fields[6].label == DF_T_PROP_NAME_CHANNELS,
	                  "under headings of their own", __FILE__, __LINE__);
	const df_tracker_bank_row* r0 = (const df_tracker_bank_row*)df_array_at(&fixture_scratch->bank.samples.rows, 0);
	df_expect_bool_eq(t, true, r0 != NULL && r0->notes_text[0] && r0->range_text[0] && r0->channels_text[0],
	                  "the sample's notes, range and channel count are shown", __FILE__, __LINE__);
	df_expect_u32_eq(t, UI_DONE,
	                 df_tracker_bank_sort(&fixture_scratch->bank, NULL, 1, 1, 2,
	                                      &(ui_sort){.field = 6, .descending = 1}),
	                 "a heading answers a press", __FILE__, __LINE__);
	df_expect_u32_eq(t, 6, fixture_scratch->bank.samples.sort_field, "and sorts the bank by its column", __FILE__,
	                 __LINE__);
	const bool sort_desc = fixture_scratch->bank.samples.descending;
	df_tracker_bank_bind(&fixture_scratch->bank, NULL, 1, 2, details);
	df_expect_u32_eq(t, 6, fixture_scratch->bank.samples.sort_field, "which the rebuilt bank keeps", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, sort_desc, fixture_scratch->bank.samples.descending, "the same way round", __FILE__, __LINE__);
	/* When a module plays instruments, the samples still have names but no usage columns. */
	const df_tracker_tune_details instruments = {.samples = details->samples,
	                                             .instruments = details->samples,
	                                             .instrument_use = details->sample_use};
	df_tracker_bank_bind(&fixture_scratch->bank, NULL, 1, 2, &instruments);
	DD_EXPECT(t, fixture_scratch->bank.samples.field_count == DF_TRACKER_BANK_NAME_FIELDS);
	DD_EXPECT(t, fixture_scratch->bank.instruments.field_count == DF_TRACKER_BANK_FIELD_COUNT);
	DD_EXPECT(t, df_tracker_bank_sort(&fixture_scratch->bank, NULL, 2, 1, 2, &(ui_sort){.field = 6}) == UI_DONE);
	DD_EXPECT(t, fixture_scratch->bank.instruments.order.count != 0 &&
	                 *(const uint32_t*)fixture_scratch->bank.instruments.order.p == 0);
	df_tracker_bank_free(&fixture_scratch->bank, NULL, 1, 2);

	df_tracker_monitor_destroy(&fixture_scratch->monitor);
	draw_text_cache_destroy(tc, df_alloc());
	df_tracker_tune_details_release(details);
	df_tracker_tune_render_release(render);
	df_display_state_release(display);
	set_test_display(fx, NULL);
	df_common_display_state_free(&fixture_scratch->common);
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_share_ordinary_media_transport_with_native_monitors(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	const char* names[] = {"transport.mp4", "transport.mp3", "transport.sid", "transport.mod"};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		df_common_display_state common;
		df_common_display_state_init(&common);
		df_display_state* display = df_display_state_create(&common);
		df_item item;
		df_index_folder* folder = NULL;
		(void)make_thumbnail_test_item(&item, &folder, df_cs(names[i]), NULL);
		display->is_one = true;
		select_test_item_in_state(fx, display, &item);
		set_test_display(fx, display);

		df_array rows;
		df_array_init(&rows, sizeof(df_selection_row));
		df_expect_bool_eq(t, true,
		                  df_view_state_populate_single_media_controls(&fx->state, display, false, &rows) == DD_OK,
		                  names[i], __FILE__, __LINE__);
		df_expect_bool_eq(t, true, rows.count > 0, "ordinary and native media use the same controls panel", __FILE__,
		                  __LINE__);
		/* docs/selection-controls.md#singular-media: Play and Playback options stand on the transport alone. */
		bool repeats_transport = false;
		for (size_t j = 0; j < rows.count; ++j)
		{
			const df_selection_row* r = (const df_selection_row*)df_array_at(&rows, j);
			repeats_transport |= r->command == DF_CMD_PLAY || r->command == DF_CMD_MENU_PLAYBACK;
		}
		df_expect_bool_eq(t, false, repeats_transport, "the title row does not repeat the transport's buttons",
		                  __FILE__, __LINE__);
		df_array_free(&rows);

		df_index_folder_release(folder);
		df_display_state_release(display);
		set_test_display(fx, NULL);
		df_common_display_state_free(&common);
	}
	df_test_fixture_destroy(fx);
}

static void should_keep_optional_stream_panels_outside_primary_media(dd_test* t)
{
	struct
	{
		df_settings defaults;
		df_common_display_state common;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	memset(&fixture_scratch->defaults, 0, sizeof fixture_scratch->defaults);
	df_expect_bool_eq(t, false, fixture_scratch->defaults.verbose_metadata,
	                  "optional stream details are closed without an explicit saved preference", __FILE__, __LINE__);

	const bool saved_verbose = df_setting()->verbose_metadata;
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_common_display_state_init(&fixture_scratch->common);
	df_display_state* display = df_display_state_create(&fixture_scratch->common);
	df_item item;
	df_index_folder* folder = NULL;
	(void)make_thumbnail_test_item(&item, &folder, df_cs("streams.sid"), NULL);
	display->is_one = true;
	select_test_item_in_state(fx, display, &item);
	for (int32_t i = 0; i < 32; ++i)
	{
		df_av_stream_info* s = (df_av_stream_info*)df_array_push(&display->player_media_info.streams);
		if (s != NULL)
		{
			s->index = i;
			s->type = DF_AV_STREAM_AUDIO;
			s->codec = df_intern(df_cs("optional-stream-codec"));
			s->audio_channels = 2;
			s->audio_sample_rate = 48000;
		}
	}
	set_test_display(fx, display);

	df_setting()->verbose_metadata = false;
	const df_media_presentation pres = df_classify_media_presentation(&fx->state, display, false);
	df_expect_bool_eq(t, true, pres.kind == DF_MEDIA_PRES_SID && !pres.picture,
	                  "only the monitor and ordinary controls are primary", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_display_has_verbose_metadata_for_test(&fx->state, display),
	                  "a streams-only file still offers the detail toggle", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_setting()->verbose_metadata,
	                  "streams are not built or drawn until explicitly opened", __FILE__, __LINE__);

	const ld_rect landscape = {0, 0, 800, 600};
	const int32_t media_height = rect_h(landscape) / 2;
	const int32_t panel_gap = 8;
	df_expect_bool_eq(t, true, panel_gap > 0,
	                  "the panel follows the monitor at the stack's gap, however much of its slot the monitor took",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, media_height >= rect_h(landscape) / 2, "landscape media retains its half-pane floor",
	                  __FILE__, __LINE__);

	df_setting()->verbose_metadata = true;
	const df_media_presentation pres_open = df_classify_media_presentation(&fx->state, display, false);
	df_expect_bool_eq(t, true, pres_open.kind == DF_MEDIA_PRES_SID && !pres_open.picture,
	                  "opened streams never extend the primary block", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_setting()->verbose_metadata && pres_open.kind == DF_MEDIA_PRES_SID,
	                  "streams and their toggle live below the primary block", __FILE__, __LINE__);
	df_expect_i32_eq(t, rect_h(landscape) / 2, media_height, "opening many streams cannot shrink the media", __FILE__,
	                 __LINE__);
	bool has_codec = false;
	for (size_t i = 0; i < display->player_media_info.streams.count; ++i)
	{
		const df_av_stream_info* s = (const df_av_stream_info*)df_array_at(&display->player_media_info.streams, i);
		if (s != NULL && dd_string_eq(s->codec, df_cs("optional-stream-codec")))
		{
			has_codec = true;
			break;
		}
	}
	df_expect_bool_eq(t, true, has_codec, "the optional panel renders every stream's actual codec", __FILE__, __LINE__);
	df_expect_i32_eq(t, 8, panel_gap, "priority and detail share the standard panel gap", __FILE__, __LINE__);

	df_setting()->verbose_metadata = saved_verbose;
	df_index_folder_release(folder);
	df_display_state_release(display);
	set_test_display(fx, NULL);
	df_common_display_state_free(&fixture_scratch->common);
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Picture and audio controls share the overlay, while a collage still stacks above the compact summary.
static void should_present_pictures_alone_and_the_rest_as_a_stack(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_common_display_state common;
	df_common_display_state_init(&common);

	const struct
	{
		const char* name;
		bool picture;
	} items[] = {
		{"photo.jpg", true}, {"film.mp4", true}, {"tune.sid", false}, {"module.mod", false}, {"song.mp3", false},
	};

	for (size_t i = 0; i < sizeof items / sizeof items[0]; ++i)
	{
		df_display_state* display = df_display_state_create(&common);
		df_item item;
		df_index_folder* folder = NULL;
		(void)make_thumbnail_test_item(&item, &folder, df_cs(items[i].name), NULL);
		display->is_one = true;
		select_test_item_in_state(fx, display, &item);
		set_test_display(fx, display);

		const df_media_presentation pres = df_classify_media_presentation(&fx->state, display, true);
		df_expect_bool_eq(t, items[i].picture, pres.picture, "audio uses a monitor rather than a picture", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, pres.kind != DF_MEDIA_PRES_NONE, "the media stands above the panel", __FILE__,
		                  __LINE__);

		df_index_folder_release(folder);
		df_display_state_release(display);
		set_test_display(fx, NULL);
	}

	df_display_state* several = df_display_state_create(&common);
	several->is_multi = true;
	several->selection_item_count = 3;
	const df_media_presentation collage = df_classify_media_presentation(&fx->state, several, true);
	df_expect_bool_eq(t, true, !collage.picture && collage.kind == DF_MEDIA_PRES_COLLAGE,
	                  "several items stack their collage over the summary", __FILE__, __LINE__);
	df_display_state_release(several);

	const struct
	{
		const char* second;
		bool compares;
	} pairs[] = {
		{"other.png", true},
		{"notes.txt", false},
	};
	for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; ++i)
	{
		df_display_state* pair = df_display_state_create(&common);
		df_item i1;
		df_item i2;
		df_index_folder* f1 = NULL;
		df_index_folder* f2 = NULL;
		(void)make_thumbnail_test_item(&i1, &f1, df_cs("photo.jpg"), NULL);
		(void)make_thumbnail_test_item(&i2, &f2, df_cs(pairs[i].second), NULL);
		pair->is_two = true;
		pair->comparison_eligible = df_can_compare_file_types(i1.ft, i2.ft);
		for (int fs = 0; fs < 2; ++fs)
		{
			const df_media_presentation pres = df_classify_media_presentation(&fx->state, pair, fs != 0);
			df_expect_bool_eq(t, pairs[i].compares, pres.picture, "a pair that compares is the picture", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, pairs[i].compares, pres.kind == DF_MEDIA_PRES_COMPARISON,
			                  "standing side by side, while any other pair has nothing above its summary", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, pairs[i].compares, pres.kind != DF_MEDIA_PRES_NONE,
			                  "and nothing stands in for the picture", __FILE__, __LINE__);
		}
		df_index_folder_release(f1);
		df_index_folder_release(f2);
		df_display_state_release(pair);
	}

	df_expect_i32_eq(t, 1120, DF_MEDIA_STACK_MAX_WIDTH, "media stack max width", __FILE__, __LINE__);

	{
		df_display_state* group = df_display_state_create(&common);
		group->is_multi = true;
		group->selection_item_count = 3;
		set_test_display(fx, group);

		test_ui_host_ctx hc;
		ui_host host;
		if (test_ui_host_create(t, &hc, &host))
		{
			const ui_app_def tables = {.name = DD_STR("Test")};
			const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
			const ui_window_config cfg = {
				.host = &host,
				.tables = &tables,
				.scratch = &hc.scratch,
				.size = {2400, 1400},
				.scale = 1.0f,
			};
			const size_t wsize = ui_window_size(&cfg);
			uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
			ui_window* w = NULL;
			if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init",
			                          __FILE__, __LINE__))
			{
				ui_window_set_slots(w, (ui_slot_list){slots, 1});
				(void)ui_window_set_view(w, 1, df_view_media_ops.view(), df_view_media_ops.fn, &fx->state);
				df_view_media_ops.activate(&fx->state, (ld_size){2400, 1400});
				dd_arena frame_arena;
				dd_arena_init_growable(&frame_arena, t->alloc, 16 * 1024);
				ui_frame frame;
				(void)ui_window_frame(w, &frame_arena, &frame);
				dd_arena_free(&frame_arena);

				ld_rectf mon_b;
				ld_rectf props_b;
				df_media_view_stack_bounds_for_tests(&mon_b, &props_b);
				df_expect_bool_eq(t, true, mon_b.height > 0.0f && mon_b.y < props_b.y, "the monitor leads the stack",
				                  __FILE__, __LINE__);
				df_expect_i32_eq(t, DF_MEDIA_STACK_MAX_WIDTH, (int32_t)llround((double)mon_b.width),
				                 "no wider than the stack grows", __FILE__, __LINE__);
				df_expect_i32_eq(t, (int32_t)llround((double)mon_b.width), (int32_t)llround((double)props_b.width),
				                 "each panel as wide as the others", __FILE__, __LINE__);
				df_expect_i32_eq(t, 8, (int32_t)llround((double)(props_b.y - (mon_b.y + mon_b.height))),
				                 "parted by the column's gap", __FILE__, __LINE__);
				const float above = mon_b.y;
				const float below = 1400.0f - (props_b.y + props_b.height);
				df_expect_near(t, (double)above, (double)below, 2.0, "centred down the screen", __FILE__, __LINE__);
				df_expect_bool_eq(t, true, fabsf(mon_b.x - (2400.0f - (mon_b.x + mon_b.width))) <= 2.0f,
				                  "and across it", __FILE__, __LINE__);

				(void)ui_window_set_view(w, 1, NULL, NULL, NULL);
				ui_window_close(w);
			}
			dd_free(t->alloc, wmem, wsize);
			test_ui_host_destroy(t, &hc);
		}
		df_display_state_release(group);
		set_test_display(fx, NULL);
	}

	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

static void expect_fullscreen_monitor_height(dd_test* t, ui_window* w, ld_size size, float height)
{
	ui_window_resize(w, size, 1.0f);
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 16 * 1024);
	ui_frame frame;
	DD_EXPECT(t, ui_window_frame(w, &arena, &frame));
	ld_rectf monitor;
	ld_rectf props;
	df_media_view_stack_bounds_for_tests(&monitor, &props);
	if (height == 0.0f)
	{
		DD_EXPECT(t, monitor.width > (float)size.width * 0.85f);
		DD_EXPECT(t, monitor.height >= (float)size.height - 80.0f);
	}
	else
	{
		DD_EXPECT_NEAR(t, height, monitor.height, 0.5);
		DD_EXPECT_NEAR(t, 8.0, props.y - (monitor.y + monitor.height), 0.5);
	}
	DD_EXPECT(t, monitor.y >= 0.0f && monitor.y + monitor.height <= (float)size.height);
	dd_arena_free(&arena);
}

static ld_rect current_monitor_bounds(dd_test* t, ui_window* w, ui_view* view)
{
	ld_rect out = {0};
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snapshot = NULL;
	if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &snapshot)))
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			if (n->view == view->index && n->role == UI_ROLE_CANVAS && n->width > 0 && n->height > out.bottom - out.top)
			{
				out = (ld_rect){n->x, n->y, n->x + n->width, n->y + n->height};
			}
		}
		dd_block_free(&snapshot->block, t->alloc);
	}
	DD_EXPECT(t, out.right > out.left && out.bottom > out.top);
	return out;
}

static void monitor_input(ui_window* w, uint16_t kind, ld_rect button)
{
	const ld_pointf at = {(float)(button.left + button.right) / 2.0f, (float)(button.top + button.bottom) / 2.0f};
	(void)ui_window_input(w, &(ui_input){.kind = kind, .button = UI_POINTER_LEFT, .at = at});
}

static void click_c64_back(dd_test* t, ui_window* w, test_ui_host_ctx* hc, ui_view* view, df_display_state* display)
{
	const ld_rect bounds = current_monitor_bounds(t, w, view);
	draw_list list;
	draw_recorder rec = draw_list_begin(&list, &hc->scratch);
	const ui_paint_event paint = {.pixels = bounds,
	                              .scale = 1.0f,
	                              .text = hc->text_cache,
	                              .scratch = &hc->scratch,
	                              .rec = &rec};
	df_c64_screen_state screen;
	df_c64_screen_init(&screen, display, false);
	df_c64_screen_paint_controls(&screen, &paint);
	draw_list_end(&rec);
	DD_EXPECT(t, abs((screen.back.left - bounds.left) - (bounds.right - screen.port.right)) <= 1);
	monitor_input(w, UI_IN_POINTER_DOWN, screen.back);
	monitor_input(w, UI_IN_POINTER_UP, screen.back);
	DD_EXPECT(t, display->c64 == NULL);
}

static void exercise_monitor(dd_test* t, ui_window* w, test_ui_host_ctx* hc, const df_view_ops* ops, df_view_state* s,
                             df_media_presentation_kind kind)
{
	ui_view* view = ops->view();
	if (!DD_EXPECT_OK(t, ui_window_set_view(w, DF_SLOT_CLIENT, view, ops->fn, s)))
	{
		return;
	}
	ops->activate(s, (ld_size){1400, 720});
	ui_frame frame = {0};
	DD_EXPECT(t, ui_window_frame(w, &hc->scratch, &frame));
	if (kind == DF_MEDIA_PRES_TRACKER)
	{
		/* The bank used to exist only in the monitor test, never in the Items stack. */
		uint32_t banks = 0;
		for (uint32_t i = 0; i < view->count; ++i)
		{
			if (view->def[i].kind != UI_TABLE) continue;
			const uint32_t id = view->def[i].id;
			const ui_table_state* table = ui_state(view, id);
			const ui_binding* binding = &table->items.binding;
			if (binding->fields != df_tracker_bank_fields) continue;
			++banks;
			DD_EXPECT(t, table->control.bounds.height > 0 && binding->count > 1);
			const ui_event sort = {.type = UI_EV_SORT, .id = id, .in.sort = {.field = 2, .descending = 1}};
			DD_EXPECT(t, ops->fn(s, view, &sort, NULL) == UI_DONE);
			ops->update_media_elements(s);
			DD_EXPECT(t, binding->order_count > 1 && binding->order[0] == binding->count - 1);
		}
		DD_EXPECT(t, banks == (ops->type == DF_VIEW_TYPE_ITEMS ? 1u : 0u));
	}
	if (kind == DF_MEDIA_PRES_DOCUMENT || kind == DF_MEDIA_PRES_ARCHIVE)
	{
		const ui_switch_state* modes = ui_state(view, DF_PREVIEW_MODES);
		const ui_code_state* code = ui_state(view, DF_PREVIEW_CODE);
		const ui_table_state* table = ui_state(view, DF_PREVIEW_TABLE);
		if (kind == DF_MEDIA_PRES_ARCHIVE)
		{
			DD_EXPECT(t, modes->shown == 3 && table->items.binding.count == 1 && table->control.bounds.height > 100);
		}
		else
		{
			DD_EXPECT(t, modes->shown == 1 && code->document.buffer != NULL && code->control.bounds.height > 100);
			(void)ops->fn(s, view, &(ui_event){.type = UI_EV_PRESS, .id = DF_PREVIEW_HEX}, NULL);
			DD_EXPECT(t, ui_window_frame(w, &hc->scratch, &frame));
			const ui_hex_state* hex = ui_state(view, DF_PREVIEW_BYTES);
			DD_EXPECT(t, modes->shown == 2 && hex->bytes.bytes.len == s->display->selected_item_data.count);
			DD_EXPECT(t, hex->control.bounds.height > 300);
		}
		if (ops->type == DF_VIEW_TYPE_MEDIA)
		{
			// Escape in a reader with no active interaction must leave Fullscreen.
			s->is_full_screen = true;
			const uint32_t before = df_frame_full_screen_toggles();
			ui_window_set_focus(w, view);
			(void)ui_focus(view, kind == DF_MEDIA_PRES_ARCHIVE ? DF_PREVIEW_TABLE : DF_PREVIEW_BYTES);
			const ui_input escape = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_ESCAPE};
			(void)ui_window_input(w, &escape);
			DD_EXPECT_EQ_U64(t, before + 1u, df_frame_full_screen_toggles());
		}
		(void)ui_window_set_view(w, DF_SLOT_CLIENT, NULL, NULL, NULL);
		return;
	}
	const ld_rect bounds = current_monitor_bounds(t, w, view);
	draw_list list;
	draw_recorder rec = draw_list_begin(&list, &hc->scratch);
	const ui_paint_event paint = {.pixels = bounds,
	                              .scale = 1.0f,
	                              .text = hc->text_cache,
	                              .scratch = &hc->scratch,
	                              .rec = &rec};
	ld_rect button;
	if (kind == DF_MEDIA_PRES_C64_CARTRIDGE)
	{
		df_c64_cartridge_state cart;
		df_c64_cartridge_init(&cart, s->display);
		df_c64_cartridge_paint(&cart, &paint);
		button = cart.start;
	}
	else if (kind == DF_MEDIA_PRES_C64_DISK)
	{
		const ui_hex_state* hex = ui_state(view, DF_PREVIEW_BYTES);
		DD_EXPECT(t, hex->bytes.bytes.len == 0);
		df_c64_disk_state disk;
		df_c64_disk_init(&disk, s->display, NULL);
		df_c64_disk_paint(&disk, &paint);
		button = disk.start_bounds;
		df_c64_disk_free(&disk);
	}
	else if (kind == DF_MEDIA_PRES_SID)
	{
		df_sid_monitor_state sid;
		df_sid_monitor_init(&sid, s->display, true, false);
		ui_paint_event sid_paint = paint;
		if (ops->type == DF_VIEW_TYPE_MEDIA)
		{
			sid_paint.pixels = df_media_view_monitor_bounds_for_tests();
			DD_EXPECT(t, sid_paint.pixels.bottom > bounds.top && sid_paint.pixels.bottom < bounds.bottom);
		}
		df_sid_monitor_paint(&sid, view, &sid_paint);
		button = sid.drawn.mute[0];
		const draw_font font = df_monitor_font_code(hc->text_cache, 1.0f);
		const df_sid_monitor_geometry small = df_sid_fit_monitor((ld_rect){0, 0, 220, 300}, 1.0, 200, hc->text_cache,
		                                                         font, 0, NULL, true, false);
		DD_EXPECT(t, small.fits && small.panel.bottom <= 300 && small.tune_chip_count > 1 &&
		                 small.tune_chips[small.tune_chip_count - 1].right <= 220);
		sid.drawn = small;
		sid.layout_bounds = (ld_rect){0, 0, 220, 300};
		sid.layout_songs = 200;
		ui_input scroll = {.kind = UI_IN_WHEEL,
		                   .delta = {.y = 1.0f},
		                   .at = {(float)small.tune_chips[0].left, (float)small.tune_chips[0].top}};
		DD_EXPECT(t, df_sid_monitor_pointer(&sid, NULL, &scroll) == UI_DONE && sid.first_tune == 1);
		scroll.kind = UI_IN_POINTER_DOWN;
		scroll.button = UI_POINTER_LEFT;
		scroll.at = (ld_pointf){(float)small.tune_scroll.right - 1.0f, (float)small.tune_scroll.top};
		DD_EXPECT(t, df_sid_monitor_pointer(&sid, NULL, &scroll) == UI_DONE &&
		                 sid.first_tune + (int32_t)small.tune_chip_count == 200);
		DD_EXPECT(t, !df_sid_fit_monitor((ld_rect){0, 0, 40, 12}, 1.0, 200, hc->text_cache, font, 0, NULL, true, false)
		                  .fits);
	}
	else
	{
		df_tracker_monitor_state tracker;
		df_tracker_monitor_init(&tracker, s->display, true);
		ui_paint_event tracker_paint = paint;
		if (ops->type == DF_VIEW_TYPE_MEDIA)
		{
			tracker_paint.pixels = df_media_view_monitor_bounds_for_tests();
			DD_EXPECT(t, tracker_paint.pixels.bottom > bounds.top && tracker_paint.pixels.bottom < bounds.bottom);
		}
		df_tracker_monitor_paint(&tracker, view, &tracker_paint);
		button = tracker.follow;
		ui_paint_event short_paint = paint;
		short_paint.pixels = (ld_rect){0, 0, 2400, 1600};
		df_tracker_monitor_paint(&tracker, view, &short_paint);
		DD_EXPECT(t, tracker.rows_visible == 33 && tracker.font_scale == paint.scale && tracker.status.left > 0 &&
		                 tracker.status.top > 0);
		short_paint.pixels = (ld_rect){0, 0, 1248, 150};
		df_tracker_monitor_paint(&tracker, view, &short_paint);
		DD_EXPECT(t, tracker.rows_visible > 0 && tracker.grid.bottom <= 150);
		short_paint.pixels.bottom = 64;
		df_tracker_monitor_paint(&tracker, view, &short_paint);
		DD_EXPECT(t, tracker.too_small || (tracker.rows_visible > 0 && tracker.grid.bottom <= 64));
		df_tracker_monitor_destroy(&tracker);
	}
	draw_list_end(&rec);
	if (DD_EXPECT(t, button.right > button.left && button.bottom > button.top && button.bottom <= bounds.bottom))
	{
		s->display->tracker_follow = true;
		s->display->sid_mix.muted[0] = false;
		monitor_input(w, UI_IN_POINTER_DOWN, button);
		monitor_input(w, UI_IN_CAPTURE_LOST, button);
		monitor_input(w, UI_IN_POINTER_UP, button);
		DD_EXPECT(t, s->display->c64 == NULL && s->display->tracker_follow && !s->display->sid_mix.muted[0]);

		monitor_input(w, UI_IN_POINTER_DOWN, button);
		monitor_input(w, UI_IN_POINTER_UP, button);
		if (kind == DF_MEDIA_PRES_C64_CARTRIDGE || kind == DF_MEDIA_PRES_C64_DISK)
		{
			if (DD_EXPECT(t, s->display->c64 != NULL))
			{
				/* A cartridge with no ROM, and a tape cut before its program, fail before audio opens. Back must remain available after that failure. */
				for (uint32_t i = 0; i < 1000 && c64_session_state(s->display->c64) != C64_SESSION_FAILED; ++i)
				{
					sys_sleep_ms(1);
				}
				DD_EXPECT(t, c64_session_state(s->display->c64) == C64_SESSION_FAILED);
				ops->update_media_elements(s);
				DD_EXPECT(t, ui_window_frame(w, &hc->scratch, &frame));
				click_c64_back(t, w, hc, view, s->display);
			}
			df_view_state_stop_c64(s); /* A failed assertion must not leave the worker running. */
		}
		else if (kind == DF_MEDIA_PRES_SID)
		{
			DD_EXPECT(t, s->display->sid_mix.muted[0]);
		}
		else
		{
			DD_EXPECT(t, !s->display->tracker_follow);
		}
	}
	(void)ui_window_set_view(w, DF_SLOT_CLIENT, NULL, NULL, NULL);
}

static void check_interactive_monitor(dd_test* t, ui_window* w, test_ui_host_ctx* hc, const df_view_ops* ops,
                                      dd_string folder, dd_string name, df_media_presentation_kind kind,
                                      dd_view_u8 bytes)
{
	struct
	{
		df_view_state s;
		uint8_t path_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_index_state* index = dd_alloc(t->alloc, sizeof *index);
	if (!DD_EXPECT(t, index != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_index_state_init(index, NULL);
	sys_atomic_store_u32(&index->searching, 1);
	df_view_state_init(&fixture_scratch->s, index, NULL);
	df_view_state_set_test_instance(&fixture_scratch->s);
	df_view_state_set_view_mode(&fixture_scratch->s, ops->type);
	draw_textures* textures = NULL;
	if (DD_EXPECT_OK(t, add_test_item_to_set(&fixture_scratch->s.search_items, folder, name, NULL, bytes.len)) &&
	    DD_EXPECT(t, fixture_scratch->s.display != NULL) &&
	    DD_EXPECT_OK(t, df_array_append(&fixture_scratch->s.display->selected_item_data, bytes)) &&
	    DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){8, t->alloc}, t->alloc, &textures)))
	{
		df_item* listed = df_array_at(&fixture_scratch->s.search_items.items, 0);
		df_item_set_thumbnail_state(listed, DF_THUMBNAIL_LOAD_FAILED, true);
		listed->crc32c = 1;
		df_view_state_update_item_groups(&fixture_scratch->s);
		const df_item* item = df_listing_at_order(&fixture_scratch->s.listing, 0);
		if (DD_EXPECT(t, item != NULL))
		{
			fixture_scratch->s.display->item1_key = item->key;
			fixture_scratch->s.display->is_one = true;
			fixture_scratch->s.textures = textures;
			df_display_state* display = fixture_scratch->s.display;
			if (kind == DF_MEDIA_PRES_TRACKER)
			{
				df_array module;
				df_array_init(&module, sizeof(uint8_t));
				const dd_string path = df_test_temps_next_path(df_cs(".mod"),
				                                               dd_slice_of(fixture_scratch->path_buf, DF_PATH_CAP));
				if (DD_EXPECT_OK(t, df_make_test_tracker_module(6, &module)) &&
				    DD_EXPECT(t, df_test_write_file(path, df_array_bytes(&module))))
				{
					display->tracker = df_tracker_tune_render_create(path, NULL);
					DD_EXPECT(t, display->tracker != NULL && df_tracker_tune_render_load(display->tracker));
				}
				df_array_free(&module);
			}
			else if (kind == DF_MEDIA_PRES_DOCUMENT)
			{
				df_document_text text;
				DD_EXPECT_OK(t, df_decode_document(bytes, df_cs("c"), true, &text));
				df_document_state_init(&display->document, &text);
				display->has_document = true;
			}
			else if (kind == DF_MEDIA_PRES_ARCHIVE)
			{
				df_archive_item* entry = df_array_push(&display->archive_items);
				if (DD_EXPECT(t, entry != NULL))
				{
					entry->key = 1;
					memcpy(entry->filename, "dir/file.c", sizeof "dir/file.c");
					display->archive_loaded = true;
				}
			}
			exercise_monitor(t, w, hc, ops, &fixture_scratch->s, kind);
			DD_EXPECT_EQ_U64(t, 0, draw_textures_count(textures));
		}
	}
	(void)df_async_drain(256);
	df_view_state_set_test_instance(NULL);
	df_view_state_free(&fixture_scratch->s);
	if (textures != NULL)
	{
		draw_textures_destroy(textures, t->alloc);
	}
	df_index_state_free(index);
	dd_free(t->alloc, index, sizeof *index);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_route_monitor_controls_in_items_and_fullscreen(dd_test* t)
{
	struct
	{
		test_ui_host_ctx hc;
		uint8_t buf[DF_PATH_CAP];
		df_settings settings;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	memset(&fixture_scratch->settings, 0, sizeof fixture_scratch->settings);
	fixture_scratch->settings.collection_read = true;
	fixture_scratch->settings.item_splitter_pos = DF_ITEM_SPLITTER_MAX / 2;
	fixture_scratch->settings.item_scale_position = DF_ITEM_SCALE_POSITION_MAX / 2;
	df_settings_set_test_instance(&fixture_scratch->settings);
	ui_host host;
	if (DD_EXPECT(t, test_ui_host_create(t, &fixture_scratch->hc, &host)))
	{
		const ui_window_config cfg = {.host = &host,
		                              .tables = df_ui_app(),
		                              .scratch = &fixture_scratch->hc.scratch,
		                              .size = {1400, 720},
		                              .scale = 1.0f};
		const size_t size = ui_window_size(&cfg);
		void* mem = dd_alloc(t->alloc, size);
		ui_window* w = NULL;
		if (DD_EXPECT(t, mem != NULL) && DD_EXPECT_OK(t, ui_window_init(dd_slice_of(mem, size), &cfg, &w)))
		{
			const ui_slot slot = {.slot = DF_SLOT_CLIENT, .dock = UI_FILL};
			ui_window_set_slots(w, (ui_slot_list){&slot, 1});
			const dd_string folder = df_test_temps_next_folder(df_cs("monitor"),
			                                                   dd_slice_of(fixture_scratch->buf,
			                                                               sizeof fixture_scratch->buf));
			if (DD_EXPECT(t, folder.len != 0))
			{
				uint8_t crt[64] = "C64 CARTRIDGE   ";
				crt[0x13] = 0x40;
				crt[0x14] = 1;
				/* A tape that lists a program whose bytes are missing. */
				uint8_t t64[96] = "C64 tape image file";
				t64[0x22] = t64[0x24] = 1;
				t64[0x40] = 1;
				t64[0x41] = 0x82;
				t64[0x42] = 0x01;
				t64[0x43] = 0x08;
				t64[0x44] = 0x10;
				t64[0x45] = 0x08;
				t64[0x48] = sizeof t64;
				memset(t64 + 0x50, 'A', 16);
				const df_view_ops* views[] = {&df_view_items_ops, &df_view_media_ops};
				for (size_t i = 0; i < sizeof views / sizeof views[0]; ++i)
				{
					/* Non-picture previews must bind in both views, not just select an empty control. */
					check_interactive_monitor(t, w, &fixture_scratch->hc, views[i], folder, df_cs("source.c"),
					                          DF_MEDIA_PRES_DOCUMENT, dd_view_u8_make((const uint8_t*)"int x;", 6));
					check_interactive_monitor(t, w, &fixture_scratch->hc, views[i], folder, df_cs("files.zip"),
					                          DF_MEDIA_PRES_ARCHIVE, (dd_view_u8){0});
					check_interactive_monitor(t, w, &fixture_scratch->hc, views[i], folder, df_cs("pattern.mod"),
					                          DF_MEDIA_PRES_TRACKER, (dd_view_u8){0});
					check_interactive_monitor(t, w, &fixture_scratch->hc, views[i], folder, df_cs("voice.sid"),
					                          DF_MEDIA_PRES_SID, (dd_view_u8){0});
					check_interactive_monitor(t, w, &fixture_scratch->hc, views[i], folder, df_cs("empty.crt"),
					                          DF_MEDIA_PRES_C64_CARTRIDGE, dd_view_u8_make(crt, sizeof crt));
					check_interactive_monitor(t, w, &fixture_scratch->hc, views[i], folder, df_cs("cut.t64"),
					                          DF_MEDIA_PRES_C64_DISK, dd_view_u8_make(t64, sizeof t64));
				}
			}
			ui_window_close(w);
		}
		dd_free(t->alloc, mem, size);
		test_ui_host_destroy(t, &fixture_scratch->hc);
	}
	df_settings_set_test_instance(NULL);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static dd_status test_c64_texture_put(void* ctx, ui_window* w, uint64_t key, const dd_image_view* image,
                                      draw_texture_ref* out)
{
	(void)w;
	test_c64_texture* texture = ((test_ui_host_ctx*)ctx)->c64_texture;
	texture->key = key;
	texture->ref = (draw_texture_ref){71, ++texture->puts};
	*out = texture->ref;
	const df_image* expected = texture->expected;
	texture->matches = expected != NULL && image->format == DD_PIXEL_BGRX8 && image->width == C64_FRAME_WIDTH &&
	                   image->height == C64_FRAME_HEIGHT && image->stride == C64_FRAME_WIDTH * 4;
	for (int32_t y = 0; texture->matches && y < image->height; ++y)
	{
		texture->matches = memcmp(image->pixels + y * image->stride,
		                          expected->pixels.pixels + y * expected->pixels.stride, (size_t)image->stride) == 0;
	}
	return DD_OK;
}

static void test_c64_texture_drop(void* ctx, ui_window* w, uint64_t key)
{
	(void)w;
	test_c64_texture* texture = ((test_ui_host_ctx*)ctx)->c64_texture;
	if (key == texture->key)
	{
		++texture->drops;
		texture->key = 0;
	}
}

static ld_rect test_c64_draw(ui_window* w, test_ui_host_ctx* hc)
{
	ld_rect bounds = {0};
	ui_frame frame = {0};
	if (ui_window_frame(w, &hc->scratch, &frame))
	{
		for (size_t i = 0; i < frame.layer_count; ++i)
		{
			const draw_list* list = frame.layers[i].list;
			const draw_cmd_view cmds = list != NULL ? draw_list_commands(list) : (draw_cmd_view){0};
			for (size_t j = 0; j < cmds.len; ++j)
			{
				const draw_cmd* cmd = &cmds.p[j];
				const draw_texture_ref current = hc->c64_texture->ref;
				if (cmd->op == DRAW_OP_IMAGE && cmd->p.image.texture.index == current.index &&
				    cmd->p.image.texture.generation == current.generation && current.generation != 0)
				{
					bounds = cmd->p.image.dst;
				}
			}
		}
	}
	return bounds;
}

static bool test_c64_publish(dd_test* t, c64_session* session, c64_machine* machine, df_image* picture, uint64_t want)
{
	int16_t pcm[C64_SESSION_FRAME_SAMPLES];
	size_t samples = 0;
	uint64_t number = 0;
	return DD_EXPECT_OK(t, c64_session_frame(session, machine, dd_slice_i16_make(pcm, C64_SESSION_FRAME_SAMPLES), true,
	                                         &samples)) &&
	       DD_EXPECT_OK(t, c64_session_read_picture(session, picture->pixels, &number)) &&
	       DD_EXPECT_EQ_U64(t, want, number);
}

static c64_machine* test_c64_boot(dd_test* t, df_display_state* display, dd_string path)
{
	const c64_roms roms = c64_roms_builtin();
	const c64_config machine_config = {.roms = roms};
	const c64_session_config session_config = {.path = path, .roms = roms, .alloc = df_alloc()};
	c64_machine* machine = NULL;
	if (DD_EXPECT_OK(t, c64_session_create(&session_config, df_alloc(), &display->c64)) &&
	    DD_EXPECT_OK(t, c64_machine_create(&machine_config, df_alloc(), &machine)) &&
	    DD_EXPECT_OK(t, c64_session_boot(display->c64, machine)))
	{
		++display->c64_generation;
		return machine;
	}
	c64_machine_destroy(machine, df_alloc());
	return NULL;
}

static void exercise_c64_framebuffer(dd_test* t, ui_window* w, test_ui_host_ctx* hc, const df_view_ops* ops,
                                     df_view_state* s, dd_string path, df_image* picture)
{
	c64_machine* machine = test_c64_boot(t, s->display, path);
	test_c64_texture texture = {.expected = picture};
	hc->c64_texture = &texture;
	ui_view* view = ops->view();
	df_view_state_set_view_mode(s, ops->type);
	if (machine != NULL && test_c64_publish(t, s->display->c64, machine, picture, 1) &&
	    DD_EXPECT_OK(t, ui_window_set_view(w, DF_SLOT_CLIENT, view, ops->fn, s)))
	{
		ops->activate(s, (ld_size){1400, 720});
		const ld_rect dst = test_c64_draw(w, hc);
		if (DD_EXPECT_EQ_U64(t, 1, texture.puts))
		{
			DD_EXPECT(t, texture.matches && !ld_rect_is_empty(dst));
			DD_EXPECT(t,
			          llabs((int64_t)(dst.right - dst.left) * C64_FRAME_HEIGHT -
			                (int64_t)(dst.bottom - dst.top) * C64_FRAME_WIDTH) <= C64_FRAME_WIDTH + C64_FRAME_HEIGHT);
			const uint64_t key = texture.key;
			ui_window_resize(w, (ld_size){1399, 720}, 1.0f);
			DD_EXPECT(t, !ld_rect_is_empty(test_c64_draw(w, hc)));
			DD_EXPECT_EQ_U64(t, 1, texture.puts);
			const dd_view_u8 frame_bytes = dd_view_u8_make(picture->pixels.pixels,
			                                               (size_t)picture->pixels.stride * C64_FRAME_HEIGHT);
			const uint32_t initial_crc = df_crc32c(frame_bytes);
			c64_machine_poke(machine, C64_MEMORY_CPU, 0xd020, 2);
			if (test_c64_publish(t, s->display->c64, machine, picture, 2))
			{
				DD_EXPECT(t, df_crc32c(frame_bytes) != initial_crc);
				if (ops->type == DF_VIEW_TYPE_ITEMS)
				{
					df_view_items_c64_frame_changed(s);
				}
				else
				{
					df_view_media_c64_frame_changed(s);
				}
				DD_EXPECT(t, !ld_rect_is_empty(test_c64_draw(w, hc)));
				DD_EXPECT_EQ_U64(t, 2, texture.puts);
				DD_EXPECT_EQ_U64(t, key, texture.key);
				DD_EXPECT(t, texture.matches);
			}
			c64_machine_destroy(machine, df_alloc());
			machine = NULL;
			df_view_state_stop_c64(s);
			machine = test_c64_boot(t, s->display, path);
			ops->update_media_elements(s);
			DD_EXPECT(t, ld_rect_is_empty(test_c64_draw(w, hc)));
			DD_EXPECT_EQ_U64(t, 1, texture.drops);
			DD_EXPECT_EQ_U64(t, 2, texture.puts);
			if (machine != NULL && test_c64_publish(t, s->display->c64, machine, picture, 1))
			{
				ops->update_media_elements(s);
				DD_EXPECT(t, !ld_rect_is_empty(test_c64_draw(w, hc)));
				DD_EXPECT_EQ_U64(t, 1, texture.drops);
				DD_EXPECT_EQ_U64(t, 3, texture.puts);
				DD_EXPECT(t, texture.matches);

				(void)ui_window_set_view(w, DF_SLOT_CLIENT, NULL, NULL, NULL);
				DD_EXPECT_EQ_U64(t, 2, texture.drops);
				if (DD_EXPECT_OK(t, ui_window_set_view(w, DF_SLOT_CLIENT, view, ops->fn, s)))
				{
					ops->activate(s, (ld_size){1400, 720});
					DD_EXPECT(t, !ld_rect_is_empty(test_c64_draw(w, hc)));
					DD_EXPECT_EQ_U64(t, 4, texture.puts);
					DD_EXPECT(t, texture.matches);
					c64_machine_destroy(machine, df_alloc());
					machine = NULL;
					click_c64_back(t, w, hc, view, s->display);
					DD_EXPECT_EQ_U64(t, 3, texture.drops);
					ops->update_media_elements(s);
					DD_EXPECT(t, ld_rect_is_empty(test_c64_draw(w, hc)));
					DD_EXPECT_EQ_U64(t, 4, texture.puts);
				}
			}
		}
	}
	(void)ui_window_set_view(w, DF_SLOT_CLIENT, NULL, NULL, NULL);
	c64_machine_destroy(machine, df_alloc());
	df_view_state_stop_c64(s);
	hc->c64_texture = NULL;
	ui_window_resize(w, (ld_size){1400, 720}, 1.0f);
}

// Issue #165 - real, audio-free emulator pictures reach both main views and do not survive Back or replacement.
static void should_draw_published_c64_frames_in_items_and_fullscreen(dd_test* t)
{
	struct
	{
		test_ui_host_ctx hc;
		uint8_t path_buf[DF_PATH_CAP];
		df_view_state s;
		df_settings settings;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	memset(&fixture_scratch->settings, 0, sizeof fixture_scratch->settings);
	fixture_scratch->settings.collection_read = true;
	fixture_scratch->settings.item_splitter_pos = DF_ITEM_SPLITTER_MAX / 2;
	df_settings_set_test_instance(&fixture_scratch->settings);
	ui_host host;
	if (DD_EXPECT(t, test_ui_host_create(t, &fixture_scratch->hc, &host)))
	{
		host.texture_put = test_c64_texture_put;
		host.texture_drop = test_c64_texture_drop;
		const ui_window_config cfg = {.host = &host,
		                              .tables = df_ui_app(),
		                              .scratch = &fixture_scratch->hc.scratch,
		                              .size = {1400, 720},
		                              .scale = 1.0f};
		const size_t size = ui_window_size(&cfg);
		void* mem = dd_alloc(t->alloc, size);
		ui_window* w = NULL;
		if (DD_EXPECT(t, mem != NULL) && DD_EXPECT_OK(t, ui_window_init(dd_slice_of(mem, size), &cfg, &w)))
		{
			const ui_slot slot = {.slot = DF_SLOT_CLIENT, .dock = UI_FILL};
			ui_window_set_slots(w, (ui_slot_list){&slot, 1});
			df_array prg;
			df_array_init(&prg, 1);
			const dd_string path = df_test_temps_next_path(df_cs(".prg"),
			                                               dd_slice_of(fixture_scratch->path_buf,
			                                                           sizeof fixture_scratch->path_buf));
			df_image* picture = df_image_create(DD_PIXEL_BGRX8, C64_FRAME_WIDTH, C64_FRAME_HEIGHT);
			df_index_state* index = dd_alloc(t->alloc, sizeof *index);
			if (DD_EXPECT(t, path.len != 0 && picture != NULL && index != NULL) &&
			    DD_EXPECT_OK(t, df_make_test_c64_program(df_cs("FRAME TEST"), &prg)) &&
			    DD_EXPECT(t, df_test_write_file(path, df_array_bytes(&prg))))
			{
				df_index_state_init(index, NULL);
				sys_atomic_store_u32(&index->searching, 1);
				df_view_state_init(&fixture_scratch->s, index, NULL);
				df_view_state_set_test_instance(&fixture_scratch->s);
				if (DD_EXPECT(t, fixture_scratch->s.display != NULL) &&
				    DD_EXPECT_OK(t, add_test_item_to_set(&fixture_scratch->s.search_items, sys_path_folder(path),
				                                         sys_path_file_name(path), NULL, prg.count)))
				{
					df_item* listed = df_array_at(&fixture_scratch->s.search_items.items, 0);
					df_item_set_thumbnail_state(listed, DF_THUMBNAIL_LOAD_FAILED, true);
					listed->crc32c = 1;
					df_view_state_update_item_groups(&fixture_scratch->s);
					const df_item* item = df_listing_at_order(&fixture_scratch->s.listing, 0);
					if (DD_EXPECT(t, item != NULL))
					{
						fixture_scratch->s.display->item1_key = item->key;
						fixture_scratch->s.display->is_one = true;
						exercise_c64_framebuffer(t, w, &fixture_scratch->hc, &df_view_items_ops, &fixture_scratch->s,
						                         path, picture);
						exercise_c64_framebuffer(t, w, &fixture_scratch->hc, &df_view_media_ops, &fixture_scratch->s,
						                         path, picture);
					}
				}
				(void)df_async_drain(256);
				df_view_state_set_test_instance(NULL);
				df_view_state_free(&fixture_scratch->s);
				df_index_state_free(index);
			}
			dd_free(t->alloc, index, sizeof *index);
			df_image_release(picture);
			df_array_free(&prg);
			ui_window_close(w);
		}
		dd_free(t->alloc, mem, size);
		test_ui_host_destroy(t, &fixture_scratch->hc);
	}
	df_settings_set_test_instance(NULL);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_fit_the_fullscreen_monitor_stack_to_the_window(dd_test* t)
{
	struct
	{
		test_ui_host_ctx hc;
		df_view_state s;
		df_settings settings;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &fixture_scratch->hc, &host)))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	const ui_window_config cfg = {
		.host = &host,
		.tables = df_ui_app(),
		.scratch = &fixture_scratch->hc.scratch,
		.size = {1400, 720},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* const mem = dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (DD_EXPECT(t, mem != NULL) && DD_EXPECT_OK(t, ui_window_init(dd_slice_of(mem, wsize), &cfg, &w)))
	{
		const ui_slot slot = {.slot = DF_SLOT_CLIENT, .dock = UI_FILL};
		ui_window_set_slots(w, (ui_slot_list){&slot, 1});

		df_view_state_init(&fixture_scratch->s, NULL, NULL);
		memset(&fixture_scratch->settings, 0, sizeof fixture_scratch->settings);
		df_settings_set_test_instance(&fixture_scratch->settings);
		df_view_state_set_test_instance(&fixture_scratch->s);
		ui_view* const media = df_view_media_ops.view();
		if (DD_EXPECT(t, fixture_scratch->s.display != NULL) &&
		    DD_EXPECT_OK(t, ui_window_set_view(w, slot.slot, media, df_view_media_ops.fn, &fixture_scratch->s)))
		{
			df_item sid;
			df_index_folder* folder = NULL;
			if (DD_EXPECT_OK(t, make_thumbnail_test_item(&sid, &folder, df_cs("layout.sid"), NULL)) &&
			    DD_EXPECT(t, df_listing_add(&fixture_scratch->s.listing, &sid) != NULL))
			{
				fixture_scratch->s.display->item1_key = sid.key;
				fixture_scratch->s.display->is_one = true;
				df_view_media_ops.activate(&fixture_scratch->s, cfg.size);
				expect_fullscreen_monitor_height(t, w, cfg.size, 0.0f);
				expect_fullscreen_monitor_height(t, w, (ld_size){1400, 420}, 0.0f);
				expect_fullscreen_monitor_height(t, w, (ld_size){1400, 220}, 0.0f);
				expect_fullscreen_monitor_height(t, w, (ld_size){3840, 2160}, 0.0f);
			}
			df_index_folder_release(folder);

			fixture_scratch->s.display->is_one = false;
			fixture_scratch->s.display->is_multi = true;
			fixture_scratch->s.display->selection_item_count = 3;
			df_view_media_ops.update_media_elements(&fixture_scratch->s);
			expect_fullscreen_monitor_height(t, w, cfg.size, 320.0f);
			expect_fullscreen_monitor_height(t, w, (ld_size){1400, 420}, 320.0f);
		}
		ui_window_close(w);
		df_view_state_free(&fixture_scratch->s);
		df_view_state_set_test_instance(NULL);
		df_settings_set_test_instance(NULL);
	}
	dd_free(t->alloc, mem, wsize);
	test_ui_host_destroy(t, &fixture_scratch->hc);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// alone, and anything else as fullscreen's stack less the panel and its description.
static void should_show_the_selection_on_another_screen_without_its_panel(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_common_display_state common;
	df_common_display_state_init(&common);

	df_display_state* photo = df_display_state_create(&common);
	df_item photo_item;
	df_index_folder* photo_folder = NULL;
	(void)make_thumbnail_test_item(&photo_item, &photo_folder, df_cs("photo.jpg"), NULL);
	photo->is_one = true;
	select_test_item_in_state(fx, photo, &photo_item);
	set_test_display(fx, photo);
	const df_media_presentation photo_pres = df_classify_media_presentation(&fx->state, photo, true);
	df_expect_bool_eq(t, true, photo_pres.picture && photo_pres.kind == DF_MEDIA_PRES_PHOTO, "a photo is shown alone",
	                  __FILE__, __LINE__);
	df_view_presentation_ops.activate(&fx->state, (ld_size){1920, 1080});
	df_view_presentation_ops.deactivate(&fx->state);
	df_index_folder_release(photo_folder);
	df_display_state_release(photo);
	set_test_display(fx, NULL);

	df_display_state* tune = df_display_state_create(&common);
	df_item tune_item;
	df_index_folder* tune_folder = NULL;
	(void)make_thumbnail_test_item(&tune_item, &tune_folder, df_cs("tune.sid"), NULL);
	tune->is_one = true;
	select_test_item_in_state(fx, tune, &tune_item);
	set_test_display(fx, tune);
	fx->state.is_full_screen = true;
	const df_media_presentation tune_pres = df_classify_media_presentation(&fx->state, tune, true);
	df_expect_bool_eq(t, true, !tune_pres.picture && tune_pres.kind == DF_MEDIA_PRES_SID,
	                  "anything else is fullscreen's stack", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_presentation_ops.view()->count < df_view_media_ops.view()->count,
	                  "less the selection panel and its description", __FILE__, __LINE__);
	df_view_presentation_ops.activate(&fx->state, (ld_size){1920, 1080});
	df_view_presentation_ops.deactivate(&fx->state);
	df_index_folder_release(tune_folder);
	df_display_state_release(tune);
	set_test_display(fx, NULL);

	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

static void should_relayout_the_other_screen_when_the_selection_changes(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_common_display_state common;
	df_common_display_state_init(&common);
	const ld_rect screen = {0, 0, 1920, 1080};
	df_view_presentation_ops.activate(&fx->state, (ld_size){rect_w(screen), rect_h(screen)});

	const char* names[] = {"landscape.jpg", "portrait.jpg", "film.mp4", "next.jpg"};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		const ld_size dimensions = dd_string_eq(df_cs(names[i]), df_cs("portrait.jpg")) ? (ld_size){1000, 1600}
		                                                                                : (ld_size){1600, 1000};
		df_display_state* display = df_display_state_create(&common);
		df_item item;
		df_index_folder* folder = NULL;
		(void)make_thumbnail_test_item(&item, &folder, df_cs(names[i]), NULL);
		display->is_one = true;
		display->item1_key = item.key;
		display->selected_texture1 = df_texture_state_create(&item);
		df_texture_state_set_display_dimensions(display->selected_texture1, dimensions);
		set_test_display(fx, display);

		df_texture_state_layout_presentation(display->selected_texture1, screen, &item);
		const ld_size pane_size = display->selected_texture1->presentation_extent;
		const ld_size src_dims = df_texture_state_calc_display_dimensions(display->selected_texture1);
		double fit = fmin((double)rect_w(screen) / (double)src_dims.width,
		                  (double)rect_h(screen) / (double)src_dims.height);
		if (!df_setting()->scale_up)
		{
			fit = fmin(1.0, fit);
		}
		const ld_size fitted = {(int32_t)llround((double)src_dims.width * fit),
		                        (int32_t)llround((double)src_dims.height * fit)};
		df_expect_bool_eq(t, true, fitted.width > 0 && fitted.height > 0, names[i], __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  pane_size.width > 0 && pane_size.width <= rect_w(screen) &&
		                      pane_size.height <= rect_h(screen),
		                  "each replacement is laid out in the existing presentation pane", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fitted.width <= rect_w(screen) && fitted.height <= rect_h(screen),
		                  "the new picture fits the other screen", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  fitted.width == (int32_t)llround((double)dimensions.width * fit) &&
		                      fitted.height == (int32_t)llround((double)dimensions.height * fit),
		                  "at the full fitted size", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  llabs((int64_t)fitted.width * dimensions.height -
		                        (int64_t)fitted.height * dimensions.width) <=
		                      (int64_t)dimensions.width + dimensions.height,
		                  "without changing its aspect ratio", __FILE__, __LINE__);

		df_texture_state_end_presentation(display->selected_texture1);
		df_index_folder_release(folder);
		df_display_state_release(display);
		set_test_display(fx, NULL);
	}

	{
		df_view_presentation_ops.display_changed(&fx->state);
		draw_text_host text_host;
		draw_text_cache* tc = create_test_text_cache(t, &text_host);
		if (tc != NULL)
		{
			draw_list list;
			memset(&list, 0, sizeof list);
			dd_arena draw_arena;
			dd_arena_init_growable(&draw_arena, t->alloc, 4096);
			dd_arena scratch;
			dd_arena_init_growable(&scratch, t->alloc, 4096);
			draw_recorder rec = draw_list_begin(&list, &draw_arena);
			ui_event pe;
			memset(&pe, 0, sizeof pe);
			pe.type = UI_EV_PAINT;
			pe.id = df_presentation_view_monitor_id_for_tests();
			pe.in.paint.rec = &rec;
			pe.in.paint.text = tc;
			pe.in.paint.scratch = &scratch;
			pe.in.paint.pixels = screen;
			pe.in.paint.scale = 1.0f;
			(void)df_view_presentation_ops.fn(&fx->state, df_view_presentation_ops.view(), &pe, NULL);
			(void)draw_list_end(&rec);

			const draw_cmd_view cmds = draw_list_commands(&list);
			int32_t image_count = 0;
			int32_t text_count = 0;
			ld_rect icon_dst = {0, 0, 0, 0};
			for (size_t i = 0; i < cmds.len; ++i)
			{
				if (cmds.p[i].op == DRAW_OP_IMAGE)
				{
					if (image_count == 0)
					{
						icon_dst = cmds.p[i].p.image.dst;
					}
					++image_count;
				}
				else if (cmds.p[i].op == DRAW_OP_TEXT)
				{
					++text_count;
				}
			}
			df_expect_bool_eq(t, true, image_count > 0,
			                  "clearing the selection draws the application icon instead of black", __FILE__, __LINE__);
			df_expect_i32_eq(t, 0, text_count, "the presentation placeholder has no application name", __FILE__,
			                 __LINE__);
			if (image_count > 0)
			{
				df_expect_bool_eq(t, true,
				                  icon_dst.left >= screen.left && icon_dst.right <= screen.right &&
				                      icon_dst.top >= screen.top && icon_dst.bottom <= screen.bottom &&
				                      icon_dst.right > icon_dst.left && icon_dst.bottom > icon_dst.top,
				                  "the empty-screen icon is visible within the monitor", __FILE__, __LINE__);
				const int32_t icon_w = icon_dst.right - icon_dst.left;
				const int32_t icon_h = icon_dst.bottom - icon_dst.top;
				const int32_t cx = (icon_dst.left + icon_dst.right) / 2;
				const int32_t cy = (icon_dst.top + icon_dst.bottom) / 2;
				df_expect_bool_eq(t, true,
				                  icon_w == icon_h && abs(cx - rect_w(screen) / 2) <= 1 &&
				                      abs(cy - rect_h(screen) / 2) <= 1,
				                  "the icon itself is centered, without space reserved for a name", __FILE__, __LINE__);
			}
			dd_arena_free(&draw_arena);
			dd_arena_free(&scratch);
			draw_text_cache_destroy(tc, df_alloc());
		}
	}

	df_view_presentation_ops.deactivate(&fx->state);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// docs/product.md#another-screen: a photo or a video alone on another screen has a line naming when it was taken, where
// and who is in it - each left out where it is not known - once the option is chosen, and not before: across the foot
// of the screen, as wide as its words. Anything else shown there has none.
static void should_caption_a_picture_on_the_other_screen_once_chosen(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_common_display_state common;
	df_common_display_state_init(&common);
	const bool saved_captions = df_setting()->other_screen_captions;

	df_item_metadata md;
	memset(&md, 0, sizeof md);
	df_date_pack_add(&md.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_utc_date(2019, 12, 24, 15, 30, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	md.location_place = df_interned_of(df_cs("Prague"));
	md.people = df_interned_of(df_cs("Anna\tJan"));

	df_display_state* display = df_display_state_create(&common);
	display->is_one = true;
	select_new_test_item(fx, display, df_cs("c:"), df_cs("photo.jpg"), &md, 0);
	set_test_display(fx, display);

	uint8_t cap_buf[DF_LINE_CAP];
	df_setting()->other_screen_captions = false;
	df_expect_text_eq(t, df_string_empty(),
	                  df_view_state_other_screen_caption(&fx->state, dd_slice_of(cap_buf, sizeof cap_buf)),
	                  "until the option is chosen the picture is alone", __FILE__, __LINE__);

	df_setting()->other_screen_captions = true;
	const dd_string full_cap = df_view_state_other_screen_caption(&fx->state, dd_slice_of(cap_buf, sizeof cap_buf));
	df_expect_bool_eq(t, true, full_cap.len > 0 && txt_contains(full_cap, df_cs("Prague")),
	                  "once it is, a line says when, where and who", __FILE__, __LINE__);

	test_ui_host_ctx hc;
	ui_host host;
	if (df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		const ui_app_def tables = {.name = DD_STR("Test")};
		const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
		const ui_window_config cfg = {
			.host = &host,
			.tables = &tables,
			.scratch = &hc.scratch,
			.size = {1280, 720},
			.scale = 1.0f,
		};
		const size_t wsize = ui_window_size(&cfg);
		uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
		ui_window* w = NULL;
		if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
		                          __LINE__))
		{
			ui_window_set_slots(w, (ui_slot_list){slots, 1});
			df_view_presentation_ops.activate(&fx->state, (ld_size){1280, 720});
			(void)ui_window_set_view(w, 1, df_view_presentation_ops.view(), df_view_presentation_ops.fn, &fx->state);
			df_view_presentation_ops.update_media_elements(&fx->state);
			ui_show(df_view_presentation_ops.view(), df_presentation_view_caption_id_for_tests(), true);
			ui_frame frame;
			(void)ui_window_frame(w, &hc.scratch, &frame);

			bool cap_shown = false;
			ld_rectf line = {0};
			df_presentation_view_caption_for_tests(&cap_shown, &line);
			df_expect_bool_eq(t, true,
			                  cap_shown && line.width > 0.0f && line.y > 720.0f * 0.75f &&
			                      (line.y + line.height) <= 720.0f,
			                  "across the foot of the screen", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, fabsf(line.x - (1280.0f - (line.x + line.width))) <= 2.0f, "centred", __FILE__,
			                  __LINE__);

			df_view_presentation_ops.deactivate(&fx->state);
			ui_window_close(w);
		}
		dd_free(t->alloc, wmem, wsize);
		test_ui_host_destroy(t, &hc);
	}

	df_display_state_release(display);
	set_test_display(fx, NULL);

	df_item_metadata md_taken;
	memset(&md_taken, 0, sizeof md_taken);
	df_date_pack_add(&md_taken.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_utc_date(2019, 12, 24, 15, 30, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	display = df_display_state_create(&common);
	display->is_one = true;
	select_new_test_item(fx, display, df_cs("c:"), df_cs("photo.jpg"), &md_taken, 0);
	set_test_display(fx, display);
	const dd_string date_only = df_view_state_other_screen_caption(&fx->state, dd_slice_of(cap_buf, sizeof cap_buf));
	df_expect_bool_eq(t, true, date_only.len > 0 && !txt_contains(date_only, df_cs("Prague")),
	                  "a field that is not known is left out", __FILE__, __LINE__);
	df_display_state_release(display);
	set_test_display(fx, NULL);

	display = df_display_state_create(&common);
	display->is_one = true;
	select_new_test_item(fx, display, df_cs("c:"), df_cs("tune.sid"), NULL, 0);
	set_test_display(fx, display);
	df_expect_text_eq(t, df_string_empty(),
	                  df_view_state_other_screen_caption(&fx->state, dd_slice_of(cap_buf, sizeof cap_buf)),
	                  "and what is not a picture has none", __FILE__, __LINE__);

	df_display_state_release(display);
	set_test_display(fx, NULL);
	df_setting()->other_screen_captions = saved_captions;
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// The other screen lays the picture out at its own size and leaves the window's layout of it alone, so the window and
// the other screen each draw it where they placed it, whichever laid it out last - its zoom too, which is its own.
static void should_lay_out_the_other_screen_apart_from_the_window(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_common_display_state common;
	df_common_display_state_init(&common);
	const ld_rect pane = {0, 0, 400, 400};
	const ld_rect screen = {0, 0, 2560, 1440};

	const char* names[] = {"photo.jpg", "film.mp4"};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		df_display_state* display = df_display_state_create(&common);
		df_item item;
		df_index_folder* folder = NULL;
		(void)make_thumbnail_test_item(&item, &folder, df_cs(names[i]), NULL);
		display->is_one = true;
		display->selected_texture1 = df_texture_state_create(&item);
		df_texture_state_set_display_dimensions(display->selected_texture1, (ld_size){1600, 1000});
		set_test_display(fx, display);

		df_texture_state_layout(display->selected_texture1, pane, &item);
		const ld_rect in_window = display->selected_texture1->display_bounds;
		const double window_fit = df_display_state_zoom_fit_scale(display, DF_ZOOM_PANE_PRIMARY);

		df_texture_state_layout_presentation(display->selected_texture1, screen, &item);
		const ld_size on_screen = display->selected_texture1->presentation_extent;

		df_expect_bool_eq(t, true,
		                  display->selected_texture1->display_bounds.left == in_window.left &&
		                      rect_w(display->selected_texture1->display_bounds) == rect_w(in_window) &&
		                      rect_h(display->selected_texture1->display_bounds) == rect_h(in_window),
		                  "the other screen leaves the window's layout of the picture as it was", __FILE__, __LINE__);
		df_expect_f64_eq(t, window_fit, df_display_state_zoom_fit_scale(display, DF_ZOOM_PANE_PRIMARY),
		                 "and the zoom laid out for the window", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, rect_w(in_window) <= rect_w(pane) && rect_h(in_window) <= rect_h(pane),
		                  "the window's picture fits its pane", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, on_screen.width >= 1600 && on_screen.width <= rect_w(screen),
		                  "the other screen's fills its screen", __FILE__, __LINE__);

		df_texture_state_layout(display->selected_texture1, pane, &item);
		df_expect_i32_eq(t, on_screen.width, display->selected_texture1->presentation_extent.width,
		                 "and is kept when the window lays out again", __FILE__, __LINE__);

		df_texture_state_end_presentation(display->selected_texture1);
		df_index_folder_release(folder);
		df_display_state_release(display);
		set_test_display(fx, NULL);
	}

	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// docs/product.md#another-screen: the window and the other screen zoom a picture apart. Zooming the window leaves the
// other screen fitted, framing what the window shows; zooming the other screen - its wheel, a double-click - leaves the
// window as it was, framing what that screen shows, and dragging that frame moves it. Close fades in at the screen's
// top right as the pointer moves over it, and out once it rests.
static void should_zoom_the_other_screen_apart_from_the_window(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_common_display_state common;
	df_common_display_state_init(&common);
	const ld_sizef source = {4000.0f, 2500.0f};
	const ld_sizef pane = {400.0f, 400.0f};
	const ld_sizef screen = {2560.0f, 1440.0f};

	df_zoom_view_state* win_zoom = &common.zoom;
	df_zoom_view_state* other_zoom = &common.other_zoom;

	const double win_fit = df_zoom_fit_scale(source, pane, false);
	const double other_fit = df_zoom_fit_scale(source, screen, false);

	static const ui_app_def tables = {.name = DD_STR("Test")};
	static const ui_slot slots[] = {{.slot = 1, .dock = UI_FILL}};
	test_ui_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (test_ui_host_create(t, &hc, &host))
	{
		const ui_window_config cfg = {
			.host = &host,
			.tables = &tables,
			.scratch = &hc.scratch,
			.size = {2560, 1440},
			.scale = 1.0f,
		};
		wsize = ui_window_size(&cfg);
		wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
		if (ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w) == DD_OK)
		{
			ui_window_set_slots(w, (ui_slot_list){slots, 1});
			ui_view* pv = df_view_presentation_ops.view();
			(void)ui_window_set_view(w, 1, pv, df_view_presentation_ops.fn, NULL);
			df_view_presentation_ops.activate(&fx->state, (ld_size){2560, 1440});
			ui_frame frame;
			(void)ui_window_frame(w, &hc.scratch, &frame);
		}
	}

	df_expect_bool_eq(t, true, w != NULL, "a photo in the window and on the other screen", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zoom_view_state_is_fit(other_zoom), "the other screen shows the photo fitted",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  !df_zoom_view_state_is_magnified(win_zoom, win_fit) &&
	                      !df_zoom_view_state_is_magnified(other_zoom, other_fit),
	                  "and neither marks the other while both show all of it", __FILE__, __LINE__);

	df_zoom_view_state_set_explicit(win_zoom, 1.0, (df_pointd){2000.0, 1250.0});
	df_expect_bool_eq(t, true, df_zoom_view_state_is_magnified(win_zoom, win_fit), "window zoomed to 100%", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_zoom_view_state_is_fit(other_zoom),
	                  "zooming the window leaves the other screen fitted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zoom_view_state_is_magnified(win_zoom, win_fit),
	                  "which frames the part of the picture the window shows", __FILE__, __LINE__);

	df_zoom_view_state_fit(win_zoom);
	df_zoom_view_state_step(other_zoom, 1, other_fit, source, screen,
	                        (ld_pointf){screen.width / 2.0f, screen.height / 2.0f});
	df_zoom_view_state_step(other_zoom, 1, other_fit, source, screen,
	                        (ld_pointf){screen.width / 2.0f, screen.height / 2.0f});
	df_expect_bool_eq(t, true, df_zoom_view_state_is_magnified(other_zoom, other_fit),
	                  "the wheel zooms the other screen", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zoom_view_state_is_fit(win_zoom), "and leaves the window fitted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_zoom_view_state_is_magnified(other_zoom, other_fit),
	                  "which frames what the other screen shows", __FILE__, __LINE__);

	const df_pointd before_pan = df_zoom_view_state_center(other_zoom);
	df_zoom_view_state_pan_source(other_zoom, (ld_pointf){500.0f, 0.0f}, source, screen, other_fit);
	df_expect_bool_eq(t, true, df_zoom_view_state_center(other_zoom).x > before_pan.x,
	                  "dragging the frame moves what it shows", __FILE__, __LINE__);

	df_zoom_view_state_toggle_fit(other_zoom);
	df_expect_bool_eq(t, false, df_zoom_view_state_is_magnified(other_zoom, other_fit),
	                  "and a double-click there fits it again", __FILE__, __LINE__);
	df_zoom_view_state_set_explicit(other_zoom, 1.0, (df_pointd){0.5, 0.5});
	df_expect_i32_eq(t, 100, df_round_i32(df_zoom_view_state_effective_scale(other_zoom, other_fit) * 100.0),
	                 "or shows it at 100%", __FILE__, __LINE__);

	if (w != NULL)
	{
		bool close_shown = false;
		ld_rectf close_bounds = {0};
		df_presentation_view_close_for_tests(&close_shown, &close_bounds);
		df_expect_bool_eq(t, false, close_shown, "Close is hidden until the pointer moves", __FILE__, __LINE__);
		ld_rectf content_before;
		df_presentation_view_content_bounds_for_tests(&content_before);

		ui_input mv = {.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = {1280.0f, 720.0f}, .time = 1.0};
		(void)ui_window_input(w, &mv);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_presentation_view_close_for_tests(&close_shown, &close_bounds);
		df_expect_bool_eq(t, true, close_bounds.x + close_bounds.width > 1280.0f && close_bounds.y < 720.0f,
		                  "Close is at the screen's top right", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, close_shown, "and fades in when it moves over the screen", __FILE__, __LINE__);
		ld_rectf content_after;
		df_presentation_view_content_bounds_for_tests(&content_after);
		df_expect_bool_eq(t, true,
		                  content_before.height > 0.0f && content_after.y == content_before.y &&
		                      content_after.height == content_before.height,
		                  "over the screen's content, which stays where it was", __FILE__, __LINE__);

		df_view_presentation_tick(&fx->state, 10.0);
		df_presentation_view_close_for_tests(&close_shown, &close_bounds);
		df_expect_bool_eq(t, false, close_shown, "and out once it rests", __FILE__, __LINE__);

		df_view_presentation_ops.deactivate(&fx->state);
		ui_window_close(w);
		dd_free(t->alloc, wmem, wsize);
		test_ui_host_destroy(t, &hc);
	}

	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

/* ---- Zoom through a window's input ------------------------------------------------------------------------------ */

/* A headless window showing one view in its one slot, as the app's shows Items, fullscreen or the other screen. On the
   heap: the host keeps the address of its context. */
typedef struct zoom_stage
{
	test_ui_host_ctx hc;
	ui_host host;
	bool host_ok;
	ui_window* w;
	uint8_t* mem;
	size_t size;
} zoom_stage;

/* Lets st go, its view first, so that the view is not left bound to a window that is gone. */
static void zoom_stage_close(dd_test* t, zoom_stage* st)
{
	if (st == NULL)
	{
		return;
	}
	if (st->w != NULL)
	{
		(void)ui_window_set_view(st->w, 1, NULL, NULL, NULL);
		ui_window_close(st->w);
	}
	if (st->mem != NULL)
	{
		dd_free(t->alloc, st->mem, st->size);
	}
	if (st->host_ok)
	{
		test_ui_host_destroy(t, &st->hc);
	}
	dd_free(t->alloc, st, sizeof *st);
}

/* A window size pixels across at a scale of 1, showing view; NULL, with everything let go, when any of it could not be
   made. */
static zoom_stage* zoom_stage_open(dd_test* t, const ui_app_def* tables, ld_size size, ui_view* view, ui_view_fn* fn,
                                   void* app)
{
	zoom_stage* st = (zoom_stage*)dd_alloc(t->alloc, sizeof *st);
	if (!DD_EXPECT(t, st != NULL))
	{
		return NULL;
	}
	memset(st, 0, sizeof *st);
	st->host_ok = test_ui_host_create(t, &st->hc, &st->host);
	bool ok = DD_EXPECT(t, st->host_ok);
	if (ok)
	{
		const ui_window_config cfg = {
			.host = &st->host,
			.tables = tables,
			.scratch = &st->hc.scratch,
			.size = size,
			.scale = 1.0f,
		};
		st->size = ui_window_size(&cfg);
		st->mem = (uint8_t*)dd_alloc(t->alloc, st->size);
		ok = DD_EXPECT(t, st->mem != NULL) &&
		     DD_EXPECT_OK(t, ui_window_init(dd_slice_of(st->mem, st->size), &cfg, &st->w));
	}
	if (ok)
	{
		/* The window keeps the slots it is given. */
		static const ui_slot slots[] = {{.slot = 1, .dock = UI_FILL}};
		ui_window_set_slots(st->w, (ui_slot_list){slots, 1});
		ok = DD_EXPECT_OK(t, ui_window_set_view(st->w, 1, view, fn, app));
	}
	if (!ok)
	{
		zoom_stage_close(t, st);
		return NULL;
	}
	return st;
}

/* Lays st's window out and paints it. The frames stay in the host's scratch, as the window compares each with the
   last. */
static void zoom_stage_frame(zoom_stage* st)
{
	ui_frame frame;
	memset(&frame, 0, sizeof frame);
	(void)ui_window_frame(st->w, &st->hc.scratch, &frame);
}

/* What the app does once the model's zoom has moved: a layout gives the viewer its bounds, the view hears that the
   media changed, and another layout shows what it made of them. */
static void zoom_stage_settle(zoom_stage* st, const df_view_ops* ops, df_view_state* s)
{
	zoom_stage_frame(st);
	ops->update_media_elements(s);
	zoom_stage_frame(st);
}

static void zoom_stage_send(zoom_stage* st, ui_input in)
{
	(void)ui_window_input(st->w, &in);
}

/* A click of the left button at at: the pointer moves there, presses, the window lays out what the press showed, and
   the button comes up where it went down. */
static void zoom_stage_press(zoom_stage* st, ld_pointf at, double time)
{
	zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = at, .time = time});
	zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_DOWN,
	                               .via = UI_VIA_POINTER,
	                               .button = UI_POINTER_LEFT,
	                               .clicks = 1,
	                               .at = at,
	                               .time = time});
	zoom_stage_frame(st);
}

static void zoom_stage_release(zoom_stage* st, ld_pointf at, double time)
{
	zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_UP,
	                               .via = UI_VIA_POINTER,
	                               .button = UI_POINTER_LEFT,
	                               .at = at,
	                               .time = time});
}

/* One notch of the wheel at at: down - towards the user - for a positive notch, with mods held. */
static void zoom_stage_wheel(zoom_stage* st, ld_pointf at, float notch, uint16_t mods, double time)
{
	zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = at, .time = time});
	zoom_stage_send(st, (ui_input){.kind = UI_IN_WHEEL,
	                               .via = UI_VIA_POINTER,
	                               .at = at,
	                               .delta = {0.0f, 48.0f * notch},
	                               .mods = mods,
	                               .time = time});
}

static ld_pointf zoom_centre_of(ld_rectf r)
{
	return (ld_pointf){r.x + r.width / 2.0f, r.y + r.height / 2.0f};
}

static ui_snapshot_node playback_node(dd_test* t, const zoom_stage* st, uint16_t role, dd_string text)
{
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snapshot = NULL;
	ui_snapshot_node result = {0};
	if (DD_EXPECT_OK(t, ui_window_snapshot(st->w, &pack, &snapshot)))
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			if (n->role == role && (n->state & UI_STATE_OFFSCREEN) == 0 &&
			    (text.len == 0 || dd_string_eq(text, ui_snapshot_string(snapshot, n->name)) ||
			     dd_string_eq(text, ui_snapshot_string(snapshot, n->text))))
			{
				result = *n;
				break;
			}
		}
		dd_block_free(&snapshot->block, t->alloc);
	}
	return result;
}

static ui_snapshot_node expect_playback_times(dd_test* t, const zoom_stage* st, int32_t pos, int32_t duration)
{
	char pos_buf[24];
	char dur_buf[24];
	const dd_string pos_text = df_format_duration(pos, dd_slice_of(pos_buf, sizeof pos_buf));
	const dd_string dur_text = df_format_duration(duration, dd_slice_of(dur_buf, sizeof dur_buf));
	const ui_snapshot_node timeline = playback_node(t, st, UI_ROLE_SLIDER, df_tt(DF_T_TIMELINE_TITLE));
	const ui_snapshot_node elapsed = playback_node(t, st, UI_ROLE_TEXT, pos_text);
	const ui_snapshot_node total = playback_node(t, st, UI_ROLE_TEXT, dur_text);
	if (DD_EXPECT(t, elapsed.id != 0 && total.id != 0 && timeline.id != 0))
	{
		DD_EXPECT(t, elapsed.width > 0 && total.width > 0 && timeline.width > 36);
		DD_EXPECT(t, elapsed.x + elapsed.width <= timeline.x && timeline.x + timeline.width <= total.x);
		DD_EXPECT(t, elapsed.y < timeline.y + timeline.height && timeline.y < elapsed.y + elapsed.height);
		DD_EXPECT(t, total.y == elapsed.y);
	}
	return timeline;
}

static void expect_playback_options(dd_test* t, zoom_stage* st, const ui_snapshot_node* timeline)
{
	const dd_string name = df_tt(DF_T_COMMAND_PLAYBACK_MENU);
	const ui_snapshot_node options = playback_node(t, st, UI_ROLE_MENU_BUTTON, name);
	if (!DD_EXPECT(t, options.id != 0 && (options.actions & UI_CAN_EXPAND) != 0))
	{
		return;
	}
	DD_EXPECT(t, options.width == options.height && options.x > timeline->x + timeline->width);
	DD_EXPECT(t, options.y < timeline->y + timeline->height && timeline->y < options.y + options.height);
	const ld_pointf at = {(float)options.x + (float)options.width * 0.5f,
	                      (float)options.y + (float)options.height * 0.5f};
	zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = at, .time = 1.0});
	st->hc.now_sec = 2.0;
	ui_window_tick(st->w, st->hc.now_sec);
	zoom_stage_frame(st);
	const ui_snapshot_node tip = playback_node(t, st, UI_ROLE_TEXT, name);
	DD_EXPECT(t, tip.id != 0 && tip.surface != options.surface);

	zoom_stage_press(st, at, 2.1);
	zoom_stage_release(st, at, 2.2);
	zoom_stage_frame(st);
	const dd_string volume = df_command_text(DF_CMD_PLAYBACK_VOLUME100);
	DD_EXPECT(t, playback_node(t, st, UI_ROLE_MENU_ITEM, volume).id != 0);
	zoom_stage_send(st, (ui_input){.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_ESCAPE, .time = 2.3});
	DD_EXPECT(t, ui_focus(df_view_items_ops.view(), options.id));
	zoom_stage_send(st, (ui_input){.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_DOWN, .time = 2.4});
	zoom_stage_frame(st);
	DD_EXPECT(t, playback_node(t, st, UI_ROLE_MENU_ITEM, volume).id != 0);
	zoom_stage_send(st, (ui_input){.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_ESCAPE, .time = 2.5});
}

static void expect_items_video_comparison(dd_test* t, zoom_stage* st, df_view_state* s, uint64_t other)
{
	df_view_state_select_item(s, other, true, false, false);
	df_view_state_update_selection(s);
	df_display_state* d = s->display;
	if (!DD_EXPECT(t, df_display_state_is_comparison(d) && d->is_compare_video))
	{
		return;
	}
	d->compare_video_duration[0] = 40.0;
	d->compare_video_duration[1] = 120.0;
	d->compare_video_pos = 250;
	d->compare_video_synced = true;
	d->compare_video_pending = true; /* Model an already queued decode without opening a video. */
	zoom_stage_settle(st, &df_view_items_ops, s);
	const ui_viewer_state* viewer = df_view_items_viewer_for_tests(false);
	DD_EXPECT(t, viewer != NULL && viewer->control.bounds.height >= df_view_items_ops.view()->bounds.height * 0.5f);
	const ui_snapshot_node timeline = expect_playback_times(t, st, 30, 120);
	DD_EXPECT(t, playback_node(t, st, UI_ROLE_MENU_BUTTON, df_tt(DF_T_COMMAND_PLAYBACK_MENU)).id == 0);
	if (DD_EXPECT(t, timeline.id != 0))
	{
		const ui_slider_state* slider = ui_state(df_view_items_ops.view(), timeline.id);
		if (DD_EXPECT(t, slider != NULL))
		{
			DD_EXPECT_NEAR(t, 1.0 / 3.0, slider->track_fraction[0], 0.001);
			DD_EXPECT_NEAR(t, 1.0, slider->track_fraction[1], 0.001);
		}
		DD_EXPECT(t, ui_focus(df_view_items_ops.view(), timeline.id));
		zoom_stage_send(st, (ui_input){.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_END, .time = 4.0});
		DD_EXPECT_EQ_U64(t, 1000, (uint64_t)d->compare_video_pos);
		char end[24];
		const ui_snapshot_node elapsed = playback_node(t, st, UI_ROLE_TEXT,
		                                               df_format_duration(120, dd_slice_of(end, sizeof end)));
		DD_EXPECT(t, elapsed.id != 0 && elapsed.y < timeline.y + timeline.height);
		zoom_stage_settle(st, &df_view_items_ops, s);
		DD_EXPECT(t, playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0}).y == timeline.y);
	}
}

static uint32_t replace_fullscreen_target_inside_callback(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (e->type == UI_EV_KEY && e->in.input.key == UI_KEY_F12)
	{
		df_view_state* s = app;
		++s->display->av_generation;
		s->display->compare_video_pos = 310;
		df_view_media_ops.update_media_elements(s);
		return UI_DONE;
	}
	return df_view_media_ops.fn(app, view, e, reply);
}

// Fullscreen: capture belongs to the transport's displayed target, not the next one.
static void should_not_scrub_a_replacement_fullscreen_selection(dd_test* t)
{
	struct
	{
		df_view_state view;
		df_settings settings;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}
	df_view_state* s = &fixture_scratch->view;
	memset(&fixture_scratch->settings, 0, sizeof fixture_scratch->settings);
	fixture_scratch->settings.seek_step = 6;
	df_settings_set_test_instance(&fixture_scratch->settings);
	df_view_state_init(s, NULL, NULL);
	df_view_state_set_test_instance(s);
	df_display_state* replacement = df_display_state_create(&s->common_display_state);
	if (DD_EXPECT(t, s->display != NULL && replacement != NULL))
	{
		s->display->is_two = true;
		s->display->comparison_eligible = true;
		s->display->is_compare_video = true;
		s->display->compare_video_pending = true;
		s->display->compare_video_synced = true;
		s->display->compare_video_pos = 100;
		replacement->is_two = true;
		replacement->comparison_eligible = true;
		replacement->is_compare_video = true;
		replacement->compare_video_pending = true;
		replacement->compare_video_synced = true;
		replacement->compare_video_pos = 230;
		replacement->compare_video_duration[0] = 60.0;
		replacement->compare_video_duration[1] = 120.0;
		const df_view_ops* ops = &df_view_media_ops;
		zoom_stage* st = zoom_stage_open(t, df_ui_app(), (ld_size){1200, 700}, ops->view(),
		                                 replace_fullscreen_target_inside_callback, s);
		if (st != NULL)
		{
			ops->activate(s, (ld_size){1200, 700});
			zoom_stage_settle(st, ops, s);
			const ui_snapshot_node timeline = playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0});
			if (DD_EXPECT(t, timeline.id != 0 && timeline.width > 40))
			{
				const ld_pointf at = {(float)timeline.x + (float)timeline.width * 0.75f,
				                      (float)timeline.y + (float)timeline.height * 0.5f};
				zoom_stage_press(st, at, 1.0);
				DD_EXPECT_EQ_U64(t, timeline.id, ops->view()->capture);
				DD_EXPECT(t, s->display->compare_video_pos > 600);

				df_display_state_release(s->display);
				s->display = replacement;
				replacement = NULL;
				++s->display_generation;
				const ld_pointf move = {at.x - 40.0f, at.y};
				zoom_stage_send(st,
				                (ui_input){.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = move, .time = 1.1});
				DD_EXPECT_EQ_U64(t, 230, (uint64_t)s->display->compare_video_pos);
				ops->update_media_elements(s);
				DD_EXPECT_EQ_U64(t, 0, ops->view()->capture);
				DD_EXPECT_EQ_U64(t, 230, (uint64_t)s->display->compare_video_pos);
				zoom_stage_release(st, at, 2.0);
				DD_EXPECT_EQ_U64(t, 230, (uint64_t)s->display->compare_video_pos);

				zoom_stage_press(st, at, 3.0);
				DD_EXPECT(t, s->display->compare_video_pos > 600);
				zoom_stage_send(st,
				                (ui_input){.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_F12, .time = 3.05});
				DD_EXPECT_EQ_U64(t, 0, ops->view()->capture);
				DD_EXPECT_EQ_U64(t, 310, (uint64_t)s->display->compare_video_pos);
				zoom_stage_release(st, at, 3.1);
				DD_EXPECT_EQ_U64(t, 310, (uint64_t)s->display->compare_video_pos);
				zoom_stage_settle(st, ops, s);

				DD_EXPECT(t, ui_focus(ops->view(), timeline.id));
				zoom_stage_send(st,
				                (ui_input){.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_HOME, .time = 4.0});
				DD_EXPECT_EQ_U64(t, 0, (uint64_t)s->display->compare_video_pos);
				zoom_stage_wheel(st, at, -1.0f, 0, 4.1);
				DD_EXPECT_EQ_U64(t, 50, (uint64_t)s->display->compare_video_pos);
				DD_EXPECT_OK(t, ui_window_act(st->w, &(ui_action){.kind = UI_DO_SET_VALUE,
				                                                  .via = UI_VIA_AGENT,
				                                                  .view = timeline.view,
				                                                  .id = timeline.id,
				                                                  .number = 400.0}));
				DD_EXPECT_EQ_U64(t, 400, (uint64_t)s->display->compare_video_pos);
			}
			ops->deactivate(s);
			zoom_stage_close(t, st);
		}
	}
	df_display_state_release(replacement);
	df_view_state_set_test_instance(NULL);
	df_view_state_free(s);
	df_settings_set_test_instance(NULL);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static bool fullscreen_paints_partial_alpha(zoom_stage* st)
{
	ui_frame frame = {0};
	(void)ui_window_frame(st->w, &st->hc.scratch, &frame);
	for (size_t i = 0; i < frame.layer_count; ++i)
	{
		if (frame.layers[i].list == NULL) continue;
		const draw_cmd_view commands = draw_list_commands(frame.layers[i].list);
		for (size_t j = 0; j < commands.len; ++j)
		{
			const draw_cmd* cmd = &commands.p[j];
			if (cmd->op == DRAW_OP_LAYER_PUSH && cmd->p.layer.opacity > 0.05f && cmd->p.layer.opacity < 0.95f)
			{
				return true;
			}
		}
	}
	return false;
}

// Fullscreen: the single-item controls do not shrink the media and return on pointer motion.
static void should_keep_single_video_fullscreen_when_controls_fade(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state* s = &fx->state;
	const ld_size size = {1200, 720};
	uint8_t path[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("fullscreen-overlay"), dd_slice_of(path, sizeof path));
	df_item_set items;
	df_item_set_init(&items);
	DD_EXPECT_OK(t, add_test_item_to_set(&items, folder, df_cs("clip.mp4"), NULL, 0));
	DD_EXPECT_OK(t, add_test_item_to_set(&items, folder, df_cs("other.mp4"), NULL, 0));
	DD_EXPECT_OK(t, add_test_item_to_set(&items, folder, df_cs("track.mp3"), NULL, 0));
	DD_EXPECT_OK(t, add_test_item_to_set(&items, folder, df_cs("module.mod"), NULL, 0));
	for (int i = 0; i < 6; ++i)
	{
		char name[32];
		(void)snprintf(name, sizeof name, "tail-%d.jpg", i);
		DD_EXPECT_OK(t, add_test_item_to_set(&items, folder, df_cs(name), NULL, 0));
	}
	df_view_state_append_items(s, &items, (dd_view_string){0}, true, true);
	df_item_set_free(&items);
	uint64_t video_key = 0;
	for (size_t i = 0; i < df_listing_count(&s->listing); ++i)
	{
		const df_item* item = df_listing_at_order(&s->listing, i);
		if (dd_string_eq(item->name, df_cs("clip.mp4")))
		{
			video_key = item->key;
			break;
		}
	}
	if (DD_EXPECT(t, video_key != 0))
	{
		df_view_state_select_item(s, video_key, false, false, false);
		df_view_state_update_selection(s);
		df_display_state* d = s->display;
		if (DD_EXPECT(t, d != NULL && d->is_one && d->session == NULL))
		{
			d->session = df_make_test_session(NULL, NULL, NULL, NULL);
			d->player_media_info = (df_av_media_info){.start = 10.0,
			                                          .end = 130.0,
			                                          .has_audio = true,
			                                          .has_video = true};
			const df_view_ops* ops = &df_view_media_ops;
			zoom_stage* st = zoom_stage_open(t, df_ui_app(), size, ops->view(), ops->fn, s);
			if (st != NULL)
			{
				ops->activate(s, size);
				zoom_stage_settle(st, ops, s);
				const ui_snapshot_node frame = playback_node(t, st, UI_ROLE_VIDEO, (dd_string){0});
				const ui_snapshot_node scrub = playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0});
				const ui_snapshot_node strip = playback_node(t, st, UI_ROLE_LIST, (dd_string){0});
				DD_EXPECT(t, frame.id != 0 && frame.x == 0 && frame.y == 0 && frame.width == size.width &&
				                 frame.height == size.height);
				DD_EXPECT(t, scrub.id != 0 && scrub.x >= 360 && scrub.width > 240 && scrub.x + scrub.width <= 840);
				DD_EXPECT(t, strip.id != 0 && strip.x >= 830 && strip.width >= 340 && strip.width <= 350 &&
				                 strip.height >= 50 && strip.height <= 75 && strip.y + strip.height >= 700);
				const ui_snapshot_node initial = playback_node(t, st, UI_ROLE_LIST_ITEM, df_cs("clip.mp4"));
				DD_EXPECT(t, initial.key == video_key && initial.id == strip.id);
				DD_EXPECT_NEAR(t, strip.x + 0.5 * strip.width, initial.x + 0.5 * initial.width, 1.0);
				/* Regrouping releases the borrowed order even when the playing item does not change. */
				df_view_state_update_item_groups(s);
				if (DD_EXPECT(t, ops->items_changed != NULL))
				{
					ops->items_changed(s, false);
					zoom_stage_frame(st);
					DD_EXPECT_EQ_U64(t, video_key, playback_node(t, st, UI_ROLE_LIST_ITEM, df_cs("clip.mp4")).key);
				}
				const ui_snapshot_node title = playback_node(t, st, UI_ROLE_HEADING, df_cs("clip"));
				const ui_snapshot_node slideshow = playback_node(t, st, UI_ROLE_BUTTON, df_tt(DF_T_COMMAND_SLIDESHOW));
				const ui_snapshot_node leave = playback_node(t, st, UI_ROLE_BUTTON, df_tt(DF_T_COMMAND_FULLSCREEN));
				DD_EXPECT(t, title.id != 0 && title.y >= scrub.y + scrub.height);
				DD_EXPECT(t, title.x >= 360 && title.x < scrub.x);
				DD_EXPECT(t,
				          slideshow.id != 0 && leave.id != 0 && leave.x > slideshow.x && leave.x + leave.width <= 840);
				DD_EXPECT_EQ_U64(t, 0, playback_node(t, st, UI_ROLE_MENU_BUTTON, df_tt(DF_T_COMMAND_ZOOM_PRESETS)).id);

				st->hc.now_sec = 4.9;
				ui_window_tick(st->w, st->hc.now_sec);
				DD_EXPECT(t, playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0}).id != 0);
				st->hc.now_sec = 5.1;
				ui_window_tick(st->w, st->hc.now_sec);
				zoom_stage_frame(st);
				DD_EXPECT_EQ_U64(t, 0, playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0}).id);
				DD_EXPECT_EQ_U64(t, 0, playback_node(t, st, UI_ROLE_BUTTON, df_tt(DF_T_COMMAND_FULLSCREEN)).id);
				const ui_snapshot_node resting = playback_node(t, st, UI_ROLE_VIDEO, (dd_string){0});
				DD_EXPECT(t, resting.id == frame.id && resting.width == frame.width && resting.height == frame.height);
				st->hc.now_sec = 5.16;
				ui_window_tick(st->w, st->hc.now_sec);
				DD_EXPECT(t, fullscreen_paints_partial_alpha(st));

				st->hc.now_sec = 5.3;
				ui_window_tick(st->w, st->hc.now_sec);
				zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE,
				                               .via = UI_VIA_POINTER,
				                               .at = {120.0f, 100.0f},
				                               .time = st->hc.now_sec});
				zoom_stage_frame(st);
				const ui_snapshot_node revealed = playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0});
				DD_EXPECT(t, revealed.id == scrub.id && revealed.x == scrub.x && revealed.y == scrub.y);
				DD_EXPECT(t, playback_node(t, st, UI_ROLE_BUTTON, df_tt(DF_T_COMMAND_FULLSCREEN)).id != 0);
				st->hc.now_sec = 5.36;
				ui_window_tick(st->w, st->hc.now_sec);
				DD_EXPECT(t, fullscreen_paints_partial_alpha(st));

				const ld_pointf rail = {(float)strip.x + (float)strip.width / 2.0f, (float)strip.y - 2.0f};
				st->hc.now_sec = 5.6;
				zoom_stage_press(st, rail, st->hc.now_sec);
				st->hc.now_sec = 5.7;
				const ld_pointf taller = {rail.x, rail.y - 75.0f};
				zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE,
				                               .via = UI_VIA_POINTER,
				                               .at = taller,
				                               .time = st->hc.now_sec});
				zoom_stage_release(st, taller, st->hc.now_sec);
				zoom_stage_frame(st);
				const ui_snapshot_node grown = playback_node(t, st, UI_ROLE_LIST, (dd_string){0});
				const ui_snapshot_node large = playback_node(t, st, UI_ROLE_LIST_ITEM, df_cs("clip.mp4"));
				DD_EXPECT(t, grown.height >= strip.height + 50 && large.height > initial.height + 50 &&
				                 large.width > initial.width);
				DD_EXPECT_NEAR(t, grown.x + 0.5 * grown.width, large.x + 0.5 * large.width, 1.0);
				DD_EXPECT(t, playback_node(t, st, UI_ROLE_VIDEO, (dd_string){0}).height == frame.height);

				ui_window_resize(st->w, (ld_size){480, 400}, 1.0f);
				zoom_stage_settle(st, ops, s);
				const ui_snapshot_node narrow = playback_node(t, st, UI_ROLE_LIST, (dd_string){0});
				DD_EXPECT(t, narrow.x >= 330 && narrow.width >= 129 && narrow.x + narrow.width <= 480);
				DD_EXPECT(t, playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0}).width >= 40);
				DD_EXPECT(t, playback_node(t, st, UI_ROLE_VIDEO, (dd_string){0}).width == 480);

				ui_window_resize(st->w, size, 1.0f);
				zoom_stage_settle(st, ops, s);
				const ui_snapshot_node clip = playback_node(t, st, UI_ROLE_LIST_ITEM, df_cs("clip.mp4"));
				const ui_snapshot_node other = playback_node(t, st, UI_ROLE_LIST_ITEM, df_cs("other.mp4"));
				if (DD_EXPECT(t, clip.key == video_key && other.key != 0 && clip.id == strip.id &&
				                     other.id == strip.id && other.x != clip.x && other.y == clip.y))
				{
					const ld_pointf at = {(float)other.x + (float)other.width * 0.5f,
					                      (float)other.y + (float)other.height * 0.5f};
					zoom_stage_press(st, at, 5.8);
					zoom_stage_release(st, at, 5.9);
					DD_EXPECT(t, s->focus_key == other.key && df_item_set_count(&s->selected) == 1);
					df_view_state_update_selection(s);
					if (DD_EXPECT(t, s->display != NULL && s->display->item1_key == other.key))
					{
						if (s->display->session == NULL)
						{
							s->display->session = df_make_test_session(NULL, NULL, NULL, NULL);
						}
						s->display->player_media_info = (df_av_media_info){.end = 120.0, .has_video = true};
						zoom_stage_settle(st, ops, s);
						const ui_snapshot_node current = playback_node(t, st, UI_ROLE_LIST_ITEM, df_cs("other.mp4"));
						const ui_snapshot_node previous = playback_node(t, st, UI_ROLE_LIST_ITEM, df_cs("clip.mp4"));
						DD_EXPECT(t, current.key == other.key && previous.key == video_key && previous.x < current.x &&
						                 previous.y == current.y);
						DD_EXPECT_NEAR(t, grown.x + 0.5 * grown.width, current.x + 0.5 * current.width, 1.0);
					}
				}
				// The same overlay must expose photo actions and keep audio controls across the compact breakpoint.
				bool checked_photo = false;
				size_t checked_audio = 0;
				for (size_t i = 0; i < df_listing_count(&s->listing); ++i)
				{
					const df_item* item = df_listing_at_order(&s->listing, i);
					const bool photo = dd_string_eq(item->name, df_cs("tail-0.jpg"));
					const bool module = dd_string_eq(item->name, df_cs("module.mod"));
					if (!photo && !module && !dd_string_eq(item->name, df_cs("track.mp3"))) continue;
					df_view_state_select_item(s, item->key, false, false, false);
					df_view_state_update_selection(s);
					if (photo)
					{
						ui_window_resize(st->w, (ld_size){1800, 720}, 1.0f);
						zoom_stage_settle(st, ops, s);
						const ui_snapshot_node heading = playback_node(t, st, UI_ROLE_HEADING, df_cs("tail-0"));
						const ui_snapshot_node rotate = playback_node(t, st, UI_ROLE_BUTTON,
						                                              df_tt(DF_T_COMMAND_ROTATE_CLOCKWISE));
						DD_EXPECT(t, heading.id && rotate.id && rotate.y < heading.y + heading.height &&
						                 heading.y < rotate.y + rotate.height);
						DD_EXPECT(t, playback_node(t, st, UI_ROLE_BUTTON, df_tt(DF_T_COMMAND_RATE_5)).id != 0);
						DD_EXPECT(t, playback_node(t, st, UI_ROLE_BUTTON, df_tt(DF_T_PROP_NAME_TAG)).id != 0);
						ui_window_resize(st->w, (ld_size){600, 720}, 1.0f);
						zoom_stage_settle(st, ops, s);
						const ui_snapshot_node wrapped = playback_node(t, st, UI_ROLE_BUTTON,
						                                               df_tt(DF_T_COMMAND_ROTATE_CLOCKWISE));
						DD_EXPECT(t,
						          wrapped.id && wrapped.y > playback_node(t, st, UI_ROLE_HEADING, df_cs("tail-0")).y);
						checked_photo = true;
						continue;
					}
					if (!DD_EXPECT(t, s->display != NULL && s->display->session == NULL)) continue;
					s->display->session = df_make_test_session(NULL, NULL, NULL, NULL);
					s->display->player_media_info = (df_av_media_info){.end = 120.0, .has_audio = true};
					s->display->has_position_override = true;
					s->display->position_override = 30.0;
					ui_window_resize(st->w, size, 1.0f);
					zoom_stage_settle(st, ops, s);
					DD_EXPECT(t, playback_node(t, st, UI_ROLE_HEADING, df_cs(module ? "module" : "track")).id != 0);
					DD_EXPECT_EQ_U64(t, strip.id, playback_node(t, st, UI_ROLE_LIST_ITEM, item->name).id);
					DD_EXPECT_EQ_U64(t, scrub.id, playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0}).id);
					s->display->common->is_slideshow = true;
					st->hc.now_sec += 6.0;
					ui_window_tick(st->w, st->hc.now_sec);
					zoom_stage_frame(st);
					DD_EXPECT_EQ_U64(t, strip.id, playback_node(t, st, UI_ROLE_LIST, (dd_string){0}).id);
					DD_EXPECT_EQ_U64(t, scrub.id, playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0}).id);
					s->display->common->is_slideshow = false;
					const int widths[] = {320, 439, 440, 520, 600, 1200};
					for (size_t j = 0; j < sizeof widths / sizeof widths[0]; ++j)
					{
						ui_window_resize(st->w, (ld_size){widths[j], 480}, 1.0f);
						zoom_stage_settle(st, ops, s);
						const ui_snapshot_node bar = expect_playback_times(t, st, 30, 120);
						const ui_snapshot_node menu = playback_node(t, st, UI_ROLE_MENU_BUTTON,
						                                            df_tt(DF_T_COMMAND_PLAYBACK_MENU));
						DD_EXPECT(t, menu.id && menu.x >= bar.x + bar.width && menu.x + menu.width <= widths[j]);
						DD_EXPECT(t, playback_node(t, st, UI_ROLE_BUTTON, df_tt(DF_T_COMMAND_TOGGLE_DETAILS)).id != 0);
					}
					++checked_audio;
				}
				DD_EXPECT(t, checked_photo && checked_audio == 2);
				ops->deactivate(s);
				zoom_stage_close(t, st);
			}
		}
	}
	df_test_fixture_destroy(fx);
}

// docs/product.md#items: audio monitors use the fitted preview, and the transport leaves room to seek between the times.
static void should_fit_items_monitors_and_separate_playback_times(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state* s = &fx->state;
	df_setting()->item_splitter_pos = DF_ITEM_SPLITTER_MAX / 2;
	uint8_t path[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("items-playback"), dd_slice_of(path, sizeof path));
	enum
	{
		PLAYBACK_CLIP = 3,
		COMPARISON_CLIP
	};
	static const char* const names[] = {"sound.wav", "voice.sid", "pattern.mod", "clip.mp4", "other.mp4"};
	const ld_size wide = {1200, 720};
	const ld_size narrow = {480, 480};
	uint64_t keys[sizeof names / sizeof names[0]] = {0};
	df_item_set set;
	df_item_set_init(&set);
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		DD_EXPECT_OK(t, add_test_item_to_set(&set, folder, df_cs(names[i]), NULL, 0));
	}
	df_view_state_append_items(s, &set, (dd_view_string){0}, true, true);
	df_item_set_free(&set);
	for (size_t i = 0; i < df_listing_count(&s->listing); ++i)
	{
		const df_item* item = df_listing_at_order(&s->listing, i);
		for (size_t n = 0; n < sizeof names / sizeof names[0]; ++n)
		{
			if (dd_string_eq(item->name, df_cs(names[n])))
			{
				keys[n] = item->key;
			}
		}
	}
	zoom_stage* st = zoom_stage_open(t, df_ui_app(), wide, df_view_items_ops.view(), df_view_items_ops.fn, s);
	if (st != NULL)
	{
		df_view_items_ops.activate(s, wide);
		for (size_t i = 0; i <= PLAYBACK_CLIP; ++i)
		{
			if (!DD_EXPECT(t, keys[i] != 0))
			{
				continue;
			}
			df_view_state_select_item(s, keys[i], false, false, false);
			df_view_state_update_selection(s);
			df_display_state* d = s->display;
			const bool video = i == PLAYBACK_CLIP;
			if (!DD_EXPECT(t, d != NULL && d->is_one && d->session == NULL))
			{
				continue;
			}
			d->session = df_make_test_session(NULL, NULL, NULL, NULL);
			if (!DD_EXPECT(t, d->session != NULL))
			{
				continue;
			}
			d->player_media_info = (df_av_media_info){.start = 10.0,
			                                          .end = 130.0,
			                                          .has_audio = true,
			                                          .has_video = video};
			d->has_position_override = true;
			d->position_override = 40.0;
			ui_window_resize(st->w, wide, 1.0f);
			zoom_stage_settle(st, &df_view_items_ops, s);
			if (!video)
			{
				const ld_rect monitor = current_monitor_bounds(t, st->w, df_view_items_ops.view());
				DD_EXPECT(t, monitor.bottom - monitor.top >= wide.height / 2 && monitor.bottom < wide.height);
			}
			const ui_snapshot_node longer = expect_playback_times(t, st, 30, 120);
			ui_window_resize(st->w, narrow, 1.0f);
			zoom_stage_settle(st, &df_view_items_ops, s);
			if (!video)
			{
				const ld_rect monitor = current_monitor_bounds(t, st->w, df_view_items_ops.view());
				DD_EXPECT(t, monitor.bottom - monitor.top >= narrow.height / 2 && monitor.bottom < narrow.height);
			}
			const ui_snapshot_node timeline = expect_playback_times(t, st, 30, 120);
			DD_EXPECT(t, playback_node(t, st, UI_ROLE_BUTTON, df_tt(DF_T_COMMAND_PLAY)).id != 0);
			DD_EXPECT(t, longer.width > timeline.width);
			if (video && timeline.id != 0)
			{
				DD_EXPECT_NEAR(t, 250.0, timeline.value, 0.1);
				/* A playback tick moves the transport, not the video frame or its selection panel. */
				ui_view* view = df_view_items_ops.view();
				const ui_picture_state* picture = NULL;
				for (uint32_t row = 0; row < view->count; ++row)
				{
					if (view->def[row].kind == UI_PICTURE && view->def[row].style == UI_PICTURE_VIDEO)
					{
						picture = ui_state(view, view->def[row].id);
						break;
					}
				}
				DD_EXPECT(t, picture != NULL);
				if (picture != NULL)
				{
					const uint32_t frames = picture->frames;
					const df_av_play_state before = df_av_session_state(d->session);
					df_av_session_set_state(d->session, DF_AV_PLAY_PLAYING);
					d->position_override = 70.0;
					st->hc.now_sec += 0.1;
					ui_window_tick(st->w, st->hc.now_sec);
					zoom_stage_frame(st);
					const ui_snapshot_node moved = expect_playback_times(t, st, 60, 120);
					DD_EXPECT_NEAR(t, 500.0, moved.value, 0.1);
					DD_EXPECT_EQ_U64(t, frames, picture->frames);
					df_av_session_set_state(d->session, before);
					d->position_override = 40.0;
					df_view_items_update_playback(s);
					zoom_stage_frame(st);
				}
				expect_playback_options(t, st, &timeline);
				const ld_pointf seek = {(float)timeline.x + 0.75f * (float)timeline.width,
				                        (float)timeline.y + 0.5f * (float)timeline.height};
				zoom_stage_press(st, seek, 3.0);
				zoom_stage_release(st, seek, 3.1);
				const ui_snapshot_node pointed = playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0});
				DD_EXPECT_NEAR(t, 750.0, pointed.value, 25.0);
				zoom_stage_send(st,
				                (ui_input){.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_END, .time = 3.2});
				const ui_snapshot_node end = playback_node(t, st, UI_ROLE_SLIDER, (dd_string){0});
				DD_EXPECT_NEAR(t, 1000.0, end.value, 0.1);
			}
		}
		if (DD_EXPECT(t, keys[COMPARISON_CLIP] != 0))
		{
			expect_items_video_comparison(t, st, s, keys[COMPARISON_CLIP]);
		}
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

static bool zoom_fills(ld_rectf r, float width, float height)
{
	return fabsf(r.x) <= 1.0f && fabsf(r.y) <= 1.0f && fabsf(r.width - width) <= 1.0f &&
	       fabsf(r.height - height) <= 1.0f;
}

/* Lists three photos and selects the first, which shows 4000 by 2500 pixels as its file would say once read: its key,
   or 0 when that could not be done. */
static uint64_t list_zoom_photos(dd_test* t, df_test_fixture* fx)
{
	static const char* const names[] = {"photo-a.jpg", "photo-b.jpg", "photo-c.jpg"};
	df_item_set set;
	df_item_set_init(&set);
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		(void)add_test_item_to_set(&set, df_cs("c:"), df_cs(names[i]), NULL, 0);
	}
	df_view_state_append_items(&fx->state, &set, (dd_view_string){NULL, 0}, true, true);
	df_item_set_free(&set);
	const df_item* first = df_listing_count(&fx->state.listing) == 3 ? df_listing_at_order(&fx->state.listing, 0)
	                                                                 : NULL;
	if (!DD_EXPECT(t, first != NULL))
	{
		return 0;
	}
	const uint64_t key = first->key;
	df_view_state_select_item(&fx->state, key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_display_state* d = fx->state.display;
	if (!DD_EXPECT(t, d != NULL && d->selected_texture1 != NULL && d->can_zoom))
	{
		return 0;
	}
	df_texture_state_set_display_dimensions(d->selected_texture1, (ld_size){4000, 2500});
	return key;
}

static const ui_app_def zoom_tables = {.name = DD_STR("Test")};

static void expect_fullscreen_exit(dd_test* t, const zoom_stage* st, bool visible)
{
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snapshot = NULL;
	if (DD_EXPECT_OK(t, ui_window_snapshot(st->w, &pack, &snapshot)))
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
		bool found = false;
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			found |= n->command == DF_CMD_VIEW_FULLSCREEN && n->width > 0 && n->height > 0;
		}
		dd_block_free(&snapshot->block, t->alloc);
		DD_EXPECT(t, visible == found);
	}
}

// docs/product.md: a fitted fullscreen photo fills the client behind its controls. Zoom hides those
// controls without changing the viewport; returning to Fit brings them back.
static void should_fill_the_screen_with_a_zoomed_photo(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	zoom_stage* st = list_zoom_photos(t, fx) != 0
	                     ? zoom_stage_open(t, &zoom_tables, (ld_size){2400, 1400}, df_view_media_ops.view(),
	                                       df_view_media_ops.fn, &fx->state)
	                     : NULL;
	if (st != NULL)
	{
		df_view_media_ops.activate(&fx->state, (ld_size){2400, 1400});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		ld_rectf viewer;
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		DD_EXPECT(t, zoom_fills(viewer, 2400.0f, 1400.0f));
		expect_fullscreen_exit(t, st, true);

		df_zoom_view_state_set_explicit(&fx->state.common_display_state.zoom, 1.0, (df_pointd){0.5, 0.5});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		df_expect_bool_eq(t, true, df_display_state_is_zoom_mode(fx->state.display), "zoomed to 100%", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, zoom_fills(viewer, 2400.0f, 1400.0f), "the photo fills the screen", __FILE__,
		                  __LINE__);
		expect_fullscreen_exit(t, st, false);

		df_zoom_view_state_fit(&fx->state.common_display_state.zoom);
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		DD_EXPECT(t, zoom_fills(viewer, 2400.0f, 1400.0f));
		expect_fullscreen_exit(t, st, true);
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#magnified-states: in Items the photo is a pane beside the items, and a press on it shows it at 100%
// across the whole client area until the press ends; a click keeps it there.
static void should_fill_the_items_view_with_a_zoomed_photo(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	zoom_stage* st = list_zoom_photos(t, fx) != 0
	                     ? zoom_stage_open(t, df_ui_app(), (ld_size){900, 600}, df_view_items_ops.view(),
	                                       df_view_items_ops.fn, &fx->state)
	                     : NULL;
	if (st != NULL)
	{
		df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
		df_view_items_ops.items_changed(&fx->state, true);
		df_view_items_ops.activate(&fx->state, (ld_size){900, 600});
		zoom_stage_settle(st, &df_view_items_ops, &fx->state);
		ld_rectf pane;
		ld_rectf zoomed;
		df_view_items_viewer_bounds_for_tests(&pane, NULL);
		df_expect_bool_eq(t, true, pane.width > 0.0f && pane.height > 0.0f && pane.width < 600.0f,
		                  "fitted, the photo is a pane beside the items", __FILE__, __LINE__);

		const ld_pointf at = zoom_centre_of(pane);
		zoom_stage_press(st, at, 1.0);
		df_view_items_viewer_bounds_for_tests(NULL, &zoomed);
		df_expect_bool_eq(t, true, fx->state.display->temporary_zoom, "a press on it zooms it", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, zoom_fills(zoomed, 900.0f, 600.0f), "across the whole client area", __FILE__,
		                  __LINE__);

		zoom_stage_release(st, at, 1.1);
		zoom_stage_settle(st, &df_view_items_ops, &fx->state);
		df_view_items_viewer_bounds_for_tests(NULL, &zoomed);
		df_expect_bool_eq(t, false, fx->state.display->temporary_zoom, "a click keeps it zoomed", __FILE__, __LINE__);
		df_expect_i32_eq(t, 100, df_display_state_zoom_scale_percent(fx->state.display), "at 100%", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, zoom_fills(zoomed, 900.0f, 600.0f), "still across the whole client area", __FILE__,
		                  __LINE__);
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

static bool compare_stage_draws_fit(zoom_stage* st, const df_display_state* d, int32_t split)
{
	ui_frame frame = {0};
	bool left = false;
	bool right = false;
	if (ui_window_frame(st->w, &st->hc.scratch, &frame))
	{
		for (size_t i = 0; i < frame.layer_count; ++i)
		{
			const draw_list* list = frame.layers[i].list;
			const draw_cmd_view cmds = list != NULL ? draw_list_commands(list) : (draw_cmd_view){0};
			ld_rect clip = {0};
			for (size_t j = 0; j < cmds.len; ++j)
			{
				const draw_cmd* cmd = &cmds.p[j];
				if (cmd->op == DRAW_OP_CLIP_PUSH)
				{
					clip = cmd->p.clip.rect;
				}
				else if (cmd->op == DRAW_OP_IMAGE_QUAD)
				{
					const draw_quad* q = draw_list_quad(list, cmd);
					if (q != NULL && cmd->p.quad.texture.generation != 0)
					{
						left |= cmd->p.quad.texture.index == d->selected_texture1->tex.index && clip.right == split &&
						        fabsf(q->c.x - q->a.x) > 995.0f && fabsf(q->c.y - q->a.y) < 640.0f;
						right |= cmd->p.quad.texture.index == d->selected_texture2->tex.index && clip.left == split &&
						         fabsf(q->c.y - q->a.y) > 635.0f && fabsf(q->c.x - q->a.x) < 1000.0f;
					}
				}
			}
		}
	}
	return left && right;
}

// docs/zoom.md#comparison: the gap takes a held compare, not the photo's usual click-to-zoom.
static void should_compare_two_photos_while_the_gap_is_held(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	zoom_stage* st = NULL;
	draw_textures* textures = NULL;
	const uint64_t first = list_zoom_photos(t, fx);
	const df_item* second = df_listing_at_order(&fx->state.listing, 1);
	if (first != 0 && DD_EXPECT(t, second != NULL))
	{
		df_view_state_select_item(&fx->state, second->key, true, false, false);
		df_view_state_update_selection(&fx->state);
		df_display_state* d = fx->state.display;
		if (DD_EXPECT(t, df_display_state_is_comparison(d) && !d->is_compare_video) &&
		    DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){4, t->alloc}, t->alloc, &textures)))
		{
			df_texture_state* const photos[] = {d->selected_texture1, d->selected_texture2};
			const ld_size sizes[] = {{40, 25}, {30, 40}};
			const ld_size original_sizes[] = {{1600, 1000}, {1200, 1600}};
			for (size_t i = 0; i < 2; ++i)
			{
				df_image* pic = df_image_create(DD_PIXEL_BGRA8, sizes[i].width, sizes[i].height);
				if (DD_EXPECT(t, pic != NULL))
				{
					df_texture_state_set_display_dimensions(photos[i], original_sizes[i]);
					(void)DD_EXPECT_OK(t, draw_textures_put(textures, df_image_view(pic), &photos[i]->tex));
					df_image_release(pic);
				}
			}
			fx->state.textures = textures;
			st = zoom_stage_open(t, df_ui_app(), (ld_size){900, 600}, df_view_items_ops.view(), df_view_items_ops.fn,
			                     &fx->state);
		}
	}
	if (st != NULL)
	{
		df_view_state* s = &fx->state;
		df_display_state* d = s->display;
		df_view_items_ops.activate(s, (ld_size){900, 600});
		zoom_stage_settle(st, &df_view_items_ops, s);
		ld_rectf pane;
		ld_rectf split;
		df_view_items_viewer_bounds_for_tests(&pane, NULL);
		const ld_pointf at = zoom_centre_of(pane);
		zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE, .at = at, .time = 1.0});
		(void)DD_EXPECT_EQ_U64(t, UI_CURSOR_SIZE_H, st->hc.last_cursor);
		(void)DD_EXPECT(t, !d->comparing);
		zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE, .at = {at.x + 10.0f, at.y}, .time = 1.1});
		(void)DD_EXPECT_EQ_U64(t, UI_CURSOR_SIZE_H, st->hc.last_cursor);
		zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE, .at = {at.x + 14.0f, at.y}, .time = 1.2});
		(void)DD_EXPECT(t, st->hc.last_cursor != UI_CURSOR_SIZE_H);

		zoom_stage_press(st, (ld_pointf){at.x - 10.0f, at.y}, 2.0);
		df_view_items_viewer_bounds_for_tests(NULL, &split);
		(void)DD_EXPECT(t, d->comparing && !d->temporary_zoom && zoom_fills(split, 900.0f, 600.0f));
		const ui_view* items = df_view_items_ops.view();
		(void)DD_EXPECT(t, items->capture != 0 && items->focus != 0 && items->focus != items->capture);
		(void)DD_EXPECT(t, d->compare_pane_extents[0].width == 900);
		(void)DD_EXPECT(t, d->compare_pane_extents[1].width == 900);
		ui_window_resize(st->w, (ld_size){1000, 640}, 1.0f);
		zoom_stage_settle(st, &df_view_items_ops, s);
		zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE, .at = {760.0f, 220.0f}, .time = 2.1});
		df_view_items_viewer_bounds_for_tests(NULL, &split);
		(void)DD_EXPECT(t, d->comparing && zoom_fills(split, 1000.0f, 640.0f));
		(void)DD_EXPECT(t, compare_stage_draws_fit(st, d, 760));
		zoom_stage_release(st, (ld_pointf){760.0f, 220.0f}, 2.2);
		zoom_stage_settle(st, &df_view_items_ops, s);
		(void)DD_EXPECT(t, !d->comparing && !df_display_state_is_zoom_mode(d));
		(void)DD_EXPECT_EQ_U64(t, 2, df_item_set_count(&s->selected));

		df_view_items_viewer_bounds_for_tests(&pane, NULL);
		const ld_pointf resized = zoom_centre_of(pane);
		zoom_stage_press(st, resized, 3.0);
		zoom_stage_send(st, (ui_input){.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ESCAPE, .time = 3.1});
		(void)DD_EXPECT(t, !d->comparing && items->capture == 0);
		zoom_stage_release(st, resized, 3.2);
		zoom_stage_press(st, resized, 4.0);
		zoom_stage_send(st, (ui_input){.kind = UI_IN_CAPTURE_LOST, .time = 4.1});
		(void)DD_EXPECT(t, !d->comparing && items->capture == 0);
		(void)DD_EXPECT_EQ_U64(t, 2, df_item_set_count(&s->selected));
	}
	zoom_stage_close(t, st);
	if (textures != NULL)
	{
		df_display_state* d = fx->state.display;
		df_texture_state_free_graphics_resources(d->selected_texture1, textures);
		df_texture_state_free_graphics_resources(d->selected_texture2, textures);
		fx->state.textures = NULL;
		draw_textures_destroy(textures, t->alloc);
	}
	df_test_fixture_destroy(fx);
}

static ui_snapshot_node items_folder_fact(dd_test* t, zoom_stage* st, dd_string folder)
{
	ui_snapshot_node row = {0};
	dd_pack pack = dd_pack_alloc(t->alloc);
	const ui_snapshot* snapshot = NULL;
	if (DD_EXPECT_OK(t, ui_window_snapshot(st->w, &pack, &snapshot)))
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			if (n->role == UI_ROLE_LINK && dd_string_eq(ui_snapshot_string(snapshot, n->name), folder))
			{
				row = *n;
				break;
			}
		}
		dd_block_free(&snapshot->block, t->alloc);
	}
	return row;
}

static dd_string make_items_folder_result(dd_test* t, dd_string name)
{
	uint8_t buf[DF_PATH_CAP];
	const dd_slice_u8 room = dd_slice_of(buf, sizeof buf);
	const dd_string folder = df_intern(df_test_temps_next_folder(name, room));
	const dd_string path = folder.len != 0 ? df_intern(df_path_combine(folder, df_cs("result.txt"), room))
	                                       : df_string_empty();
	return DD_EXPECT(t, path.len != 0 && df_test_write_file(path, dd_view_of("result", 6))) ? path : df_string_empty();
}

static void expect_items_folder_landing(dd_test* t, zoom_stage* st, df_view_state* s, dd_string path)
{
	(void)df_async_drain(1024);
	df_view_state_update_item_groups(s);
	df_view_state_update_selection(s);
	zoom_stage_settle(st, &df_view_items_ops, s);
	const dd_string folder = sys_path_folder(path);
	(void)DD_EXPECT(t, df_search_is_showing_folder(&s->search) && df_search_is_folder(&s->search) &&
	                       !df_item_selector_has_wildcard(&s->search.selectors[0]) &&
	                       dd_string_eq(s->search.selectors[0].folder, folder));
	(void)DD_EXPECT(t, df_item_set_find_path(&s->selected, path) != NULL);
	(void)DD_EXPECT_EQ_U64(t, 0, items_folder_fact(t, st, folder).id);
}

// Selection controls: the result's parent link works from a broad search and one limited to its own folder.
static void should_open_the_selected_search_results_folder_from_its_properties(dd_test* t)
{
	const dd_string paths[] = {make_items_folder_result(t, df_cs("first")),
	                           make_items_folder_result(t, df_cs("second"))};
	if (paths[0].len == 0 || paths[1].len == 0)
	{
		return;
	}
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state* s = &fx->state;
	df_item_set results;
	df_item_set_init(&results);
	const ld_size size = {1240, 850};
	zoom_stage* st = NULL;
	df_search_init(&s->search);
	if (DD_EXPECT_OK(t, df_search_add_text(&s->search, df_cs("result"))) &&
	    DD_EXPECT_OK(t, add_test_item_to_set(&results, sys_path_folder(paths[0]), sys_path_file_name(paths[0]), NULL,
	                                         6)) &&
	    DD_EXPECT_OK(t,
	                 add_test_item_to_set(&results, sys_path_folder(paths[1]), sys_path_file_name(paths[1]), NULL, 6)))
	{
		df_view_state_append_items(s, &results, (dd_view_string){0}, true, true);
		st = zoom_stage_open(t, df_ui_app(), size, df_view_items_ops.view(), df_view_items_ops.fn, s);
	}
	df_item_set_free(&results);
	if (st != NULL)
	{
		df_view_items_ops.activate(s, size);
		const dd_string first_folder = sys_path_folder(paths[0]);
		for (size_t i = 0; i < 2; ++i)
		{
			const df_item* item = df_item_set_find_path(&s->search_items, paths[i]);
			if (DD_EXPECT(t, item != NULL))
			{
				df_view_state_select_item(s, item->key, false, false, false);
				df_view_state_update_selection(s);
				zoom_stage_settle(st, &df_view_items_ops, s);
				const ui_snapshot_node link = items_folder_fact(t, st, sys_path_folder(paths[i]));
				if (DD_EXPECT(t, link.id != 0) && i == 1)
				{
					const ui_action focus = {.kind = UI_DO_FOCUS, .via = UI_VIA_TEST, .view = link.view, .id = link.id};
					if (DD_EXPECT_OK(t, ui_window_act(st->w, &focus)))
					{
						zoom_stage_send(st, (ui_input){.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_ENTER});
						expect_items_folder_landing(t, st, s, paths[i]);
					}
				}
			}
		}

		df_view_state_open_file(s, paths[0]);
		expect_items_folder_landing(t, st, s, paths[0]);
		(void)DD_EXPECT_OK(t, df_search_add_text(&s->search, df_cs("result")));
		zoom_stage_settle(st, &df_view_items_ops, s);
		(void)DD_EXPECT(t, items_folder_fact(t, st, first_folder).id != 0);

		df_search_init(&s->search);
		const df_item_selector wildcard = df_item_selector_make(first_folder, false, df_cs("*.txt"));
		(void)DD_EXPECT_OK(t, df_search_add_selector(&s->search, &wildcard));
		zoom_stage_settle(st, &df_view_items_ops, s);
		const ui_snapshot_node link = items_folder_fact(t, st, first_folder);
		if (DD_EXPECT(t, link.id != 0 && link.width > 0 && link.height > 0))
		{
			const ld_pointf at = {(float)link.x + (float)link.width / 2.0f, (float)link.y + (float)link.height / 2.0f};
			zoom_stage_press(st, at, 1.0);
			zoom_stage_release(st, at, 1.1);
			expect_items_folder_landing(t, st, s, paths[0]);
		}

		// A folder result opens its own parent, not the folder itself.
		df_view_state_open_file(s, first_folder);
		expect_items_folder_landing(t, st, s, first_folder);
		(void)DD_EXPECT_OK(t, df_search_add_text(&s->search, sys_path_file_name(first_folder)));
		zoom_stage_settle(st, &df_view_items_ops, s);
		const ui_snapshot_node parent = items_folder_fact(t, st, sys_path_folder(first_folder));
		if (DD_EXPECT(t, parent.id != 0 && parent.width > 0 && parent.height > 0))
		{
			const ld_pointf at = {(float)parent.x + (float)parent.width / 2.0f,
			                      (float)parent.y + (float)parent.height / 2.0f};
			zoom_stage_press(st, at, 2.0);
			zoom_stage_release(st, at, 2.1);
			expect_items_folder_landing(t, st, s, first_folder);
		}
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#magnified-states: a press on a fitted photo in fullscreen shows it at 100% about the point pressed,
// across the whole screen, while the model's zoom waits for the press to end; a click keeps it at 100%.
static void should_show_a_photo_at_full_size_while_it_is_pressed(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	zoom_stage* st = list_zoom_photos(t, fx) != 0
	                     ? zoom_stage_open(t, &zoom_tables, (ld_size){2400, 1400}, df_view_media_ops.view(),
	                                       df_view_media_ops.fn, &fx->state)
	                     : NULL;
	if (st != NULL)
	{
		df_view_media_ops.activate(&fx->state, (ld_size){2400, 1400});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		ld_rectf viewer;
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		const ld_pointf at = zoom_centre_of(viewer);
		zoom_stage_press(st, at, 1.0);
		const df_display_state* d = fx->state.display;
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		df_expect_bool_eq(t, true, d->temporary_zoom && df_display_state_is_zoom_mode(d), "a press zooms the photo",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, zoom_fills(viewer, 2400.0f, 1400.0f), "across the whole screen", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_zoom_view_state_is_fit(&fx->state.common_display_state.zoom),
		                  "while the model's zoom waits for the press to end", __FILE__, __LINE__);

		zoom_stage_release(st, at, 1.1);
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		df_expect_bool_eq(t, false, d->temporary_zoom, "a click keeps it zoomed", __FILE__, __LINE__);
		df_expect_i32_eq(t, 100, df_display_state_zoom_scale_percent(d), "at 100%", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, zoom_fills(viewer, 2400.0f, 1400.0f), "still across the whole screen", __FILE__,
		                  __LINE__);
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#another-screen: a click on the other screen's fitted photo shows it at 100% there, and leaves the
// window's zoom fitted.
static void should_zoom_the_other_screen_with_a_click(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	zoom_stage* st = list_zoom_photos(t, fx) != 0
	                     ? zoom_stage_open(t, &zoom_tables, (ld_size){2560, 1440}, df_view_presentation_ops.view(),
	                                       df_view_presentation_ops.fn, NULL)
	                     : NULL;
	if (st != NULL)
	{
		df_view_presentation_ops.activate(&fx->state, (ld_size){2560, 1440});
		zoom_stage_settle(st, &df_view_presentation_ops, &fx->state);
		ld_rectf viewer;
		df_presentation_view_viewer_bounds_for_tests(&viewer);
		const ld_pointf at = zoom_centre_of(viewer);
		zoom_stage_press(st, at, 1.0);
		zoom_stage_release(st, at, 1.1);
		zoom_stage_settle(st, &df_view_presentation_ops, &fx->state);
		const df_common_display_state* common = &fx->state.common_display_state;
		const double other_fit = df_display_state_other_zoom_fit_scale(fx->state.display);
		df_expect_bool_eq(t, true, other_fit > 0.0 && other_fit < 1.0, "the other screen fits the photo smaller",
		                  __FILE__, __LINE__);
		df_expect_i32_eq(t, 100,
		                 df_round_i32(df_zoom_view_state_effective_scale(&common->other_zoom, other_fit) * 100.0),
		                 "a click there shows it at 100%", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_zoom_view_state_is_fit(&common->zoom), "and leaves the window fitted", __FILE__,
		                  __LINE__);
		df_view_presentation_ops.deactivate(&fx->state);
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#another-screen: the other screen's wheel zooms its photo notch by notch, and leaves the window fitted.
static void should_zoom_the_other_screen_with_the_wheel(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	zoom_stage* st = list_zoom_photos(t, fx) != 0
	                     ? zoom_stage_open(t, &zoom_tables, (ld_size){2560, 1440}, df_view_presentation_ops.view(),
	                                       df_view_presentation_ops.fn, NULL)
	                     : NULL;
	if (st != NULL)
	{
		df_view_presentation_ops.activate(&fx->state, (ld_size){2560, 1440});
		zoom_stage_settle(st, &df_view_presentation_ops, &fx->state);
		ld_rectf viewer;
		df_presentation_view_viewer_bounds_for_tests(&viewer);
		const ld_pointf at = zoom_centre_of(viewer);
		const df_common_display_state* common = &fx->state.common_display_state;
		const double other_fit = df_display_state_other_zoom_fit_scale(fx->state.display);

		zoom_stage_wheel(st, at, -1.0f, 0, 1.0);
		zoom_stage_settle(st, &df_view_presentation_ops, &fx->state);
		const double first = df_zoom_view_state_effective_scale(&common->other_zoom, other_fit);
		df_expect_bool_eq(t, true, df_zoom_view_state_is_magnified(&common->other_zoom, other_fit),
		                  "a notch up zooms the other screen in", __FILE__, __LINE__);

		zoom_stage_wheel(st, at, -1.0f, 0, 1.2);
		zoom_stage_settle(st, &df_view_presentation_ops, &fx->state);
		df_expect_bool_eq(t, true, df_zoom_view_state_effective_scale(&common->other_zoom, other_fit) > first + 0.01,
		                  "and another further", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_zoom_view_state_is_fit(&common->zoom), "while the window stays fitted", __FILE__,
		                  __LINE__);
		df_view_presentation_ops.deactivate(&fx->state);
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#the-wheel: the wheel over a photo in fullscreen steps through the items, fitted or zoomed; with Control
// held it zooms the photo instead and stays on it.
static void should_step_through_the_items_with_the_wheel_over_a_photo(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	zoom_stage* st = list_zoom_photos(t, fx) != 0
	                     ? zoom_stage_open(t, &zoom_tables, (ld_size){2400, 1400}, df_view_media_ops.view(),
	                                       df_view_media_ops.fn, &fx->state)
	                     : NULL;
	if (st != NULL)
	{
		df_view_media_ops.activate(&fx->state, (ld_size){2400, 1400});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		ld_rectf viewer;
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		const ld_pointf at = zoom_centre_of(viewer);

		const df_item* next = df_view_state_next_item(&fx->state, true);
		const uint64_t second = next != NULL ? next->key : 0;
		zoom_stage_wheel(st, at, 1.0f, 0, 1.0);
		df_expect_bool_eq(t, true, second != 0 && fx->state.focus_key == second,
		                  "a notch down over the fitted photo shows the next item", __FILE__, __LINE__);

		df_zoom_view_state_set_explicit(&fx->state.common_display_state.zoom, 1.0, (df_pointd){0.5, 0.5});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		next = df_view_state_next_item(&fx->state, true);
		const uint64_t third = next != NULL ? next->key : 0;
		zoom_stage_wheel(st, at, 1.0f, 0, 1.2);
		df_expect_bool_eq(t, true, third != 0 && third != second && fx->state.focus_key == third,
		                  "and over the zoomed photo too", __FILE__, __LINE__);

		zoom_stage_wheel(st, at, -1.0f, UI_MOD_CTRL, 1.4);
		const double fit = df_display_state_zoom_fit_scale(fx->state.display, DF_ZOOM_PANE_PRIMARY);
		df_expect_bool_eq(t, true, fx->state.focus_key == third, "with Control the wheel stays on the item", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, df_zoom_view_state_effective_scale(&fx->state.common_display_state.zoom, fit) > 1.01,
		                  "and zooms the photo in", __FILE__, __LINE__);
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

/* Lists a panorama whose file declares it equirectangular and a photo that declares nothing, selects the panorama, and
   reads its geometry as its file would give it: the photo's key, or 0 when that could not be done. */
static uint64_t list_panorama_and_photo(dd_test* t, df_test_fixture* fx)
{
	df_item_metadata md = df_item_metadata_empty();
	md.width = 4000;
	md.height = 2000;
	md.panorama = DF_PANORAMA_EQUIRECTANGULAR;
	df_item_set set;
	df_item_set_init(&set);
	(void)add_test_item_to_set(&set, df_cs("c:"), df_cs("pano.jpg"), &md, 0);
	(void)add_test_item_to_set(&set, df_cs("c:"), df_cs("photo.jpg"), NULL, 0);
	df_view_state_append_items(&fx->state, &set, (dd_view_string){NULL, 0}, true, true);
	df_item_set_free(&set);
	uint64_t pano = 0;
	uint64_t photo = 0;
	for (size_t i = 0; i < df_listing_count(&fx->state.listing); ++i)
	{
		const df_item* item = df_listing_at_order(&fx->state.listing, i);
		const df_item_metadata* imd = item != NULL ? df_item_metadata_of(item) : NULL;
		if (imd != NULL && imd->panorama == DF_PANORAMA_EQUIRECTANGULAR)
		{
			pano = item->key;
		}
		else if (item != NULL)
		{
			photo = item->key;
		}
	}
	if (!DD_EXPECT(t, pano != 0 && photo != 0))
	{
		return 0;
	}
	df_view_state_select_item(&fx->state, pano, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_display_state* d = fx->state.display;
	if (!DD_EXPECT(t, d != NULL && d->selected_texture1 != NULL && d->can_zoom &&
	                      df_display_state_declares_equirectangular(d, &fx->state)))
	{
		return 0;
	}
	df_texture_state_set_display_dimensions(d->selected_texture1, (ld_size){4000, 2000});
	const df_panorama_session* session = &fx->state.common_display_state.panorama;
	const df_panorama_geometry declared = {4000, 2000, 0, 0, 4000, 2000};
	df_display_state_panorama_geometry(d, session->path, &declared, session->source, session->modified);
	return DD_EXPECT(t, session->resolved) ? photo : 0;
}

// docs/zoom.md#panoramas: a panorama shows through its sphere only while a zoom is kept on it. Fitted it shows flat,
// and the photo after it shows flat however it is zoomed: the sphere is the panorama's, not the session's.
static void should_project_only_a_zoomed_panorama(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	const uint64_t photo = list_panorama_and_photo(t, fx);
	zoom_stage* st = photo != 0 ? zoom_stage_open(t, &zoom_tables, (ld_size){2400, 1400}, df_view_media_ops.view(),
	                                              df_view_media_ops.fn, &fx->state)
	                            : NULL;
	if (st != NULL)
	{
		df_view_media_ops.activate(&fx->state, (ld_size){2400, 1400});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		const ui_viewer_state* v = df_media_view_viewer_for_tests();
		df_expect_i32_eq(t, UI_PROJECT_FLAT, (int32_t)v->projection, "fitted, the panorama shows flat", __FILE__,
		                 __LINE__);

		df_zoom_view_state_set_explicit(&fx->state.common_display_state.zoom, 1.5, (df_pointd){0.5, 0.5});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		df_expect_i32_eq(t, UI_PROJECT_PANORAMA, (int32_t)v->projection, "zoomed, through its sphere", __FILE__,
		                 __LINE__);

		df_view_state_select_item(&fx->state, photo, false, false, false);
		df_view_state_update_selection(&fx->state);
		const df_display_state* d = fx->state.display;
		if (DD_EXPECT(t, d != NULL && d->selected_texture1 != NULL))
		{
			df_texture_state_set_display_dimensions(d->selected_texture1, (ld_size){4000, 2500});
			zoom_stage_settle(st, &df_view_media_ops, &fx->state);
			df_expect_bool_eq(t, true, df_display_state_is_zoom_mode(d), "the photo after it is zoomed too", __FILE__,
			                  __LINE__);
			df_expect_i32_eq(t, UI_PROJECT_FLAT, (int32_t)v->projection, "and shows flat", __FILE__, __LINE__);
		}
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#panoramas: a press on a fitted panorama shows it flat at 100%, as it would a photo, and a click keeps
// it there, flat as the press showed it, with the press ended.
static void should_keep_a_clicked_panorama_flat_at_full_size(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	zoom_stage* st = list_panorama_and_photo(t, fx) != 0
	                     ? zoom_stage_open(t, &zoom_tables, (ld_size){2400, 1400}, df_view_media_ops.view(),
	                                       df_view_media_ops.fn, &fx->state)
	                     : NULL;
	if (st != NULL)
	{
		df_view_media_ops.activate(&fx->state, (ld_size){2400, 1400});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		ld_rectf viewer;
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		const ld_pointf at = zoom_centre_of(viewer);
		const ui_viewer_state* v = df_media_view_viewer_for_tests();
		const df_display_state* d = fx->state.display;
		zoom_stage_press(st, at, 1.0);
		df_expect_bool_eq(t, true, d->temporary_zoom, "a press shows the panorama at 100%", __FILE__, __LINE__);
		df_expect_i32_eq(t, UI_PROJECT_FLAT, (int32_t)v->projection, "flat", __FILE__, __LINE__);

		zoom_stage_release(st, at, 1.1);
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		df_expect_bool_eq(t, false, d->temporary_zoom, "a click ends the press", __FILE__, __LINE__);
		df_expect_i32_eq(t, 100, df_display_state_zoom_scale_percent(d), "and keeps it at 100%", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fx->state.common_display_state.panorama.flat, "flat", __FILE__, __LINE__);
		df_expect_i32_eq(t, UI_PROJECT_FLAT, (int32_t)v->projection, "as the press showed it", __FILE__, __LINE__);
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#panoramas: a zoomed panorama turns as it is dragged and keeps looking where it was left: the camera the
// viewer turned is the one the model keeps, so the next sync does not turn it back.
static void should_keep_a_panorama_looking_where_it_was_dragged(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	zoom_stage* st = list_panorama_and_photo(t, fx) != 0
	                     ? zoom_stage_open(t, &zoom_tables, (ld_size){2400, 1400}, df_view_media_ops.view(),
	                                       df_view_media_ops.fn, &fx->state)
	                     : NULL;
	if (st != NULL)
	{
		df_view_media_ops.activate(&fx->state, (ld_size){2400, 1400});
		df_zoom_view_state_set_explicit(&fx->state.common_display_state.zoom, 1.5, (df_pointd){0.5, 0.5});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		const ui_viewer_state* v = df_media_view_viewer_for_tests();
		const df_panorama_view* camera = &fx->state.common_display_state.panorama.view;
		const double yaw = df_panorama_view_yaw(camera);
		df_expect_i32_eq(t, UI_PROJECT_PANORAMA, (int32_t)v->projection, "the zoomed panorama is seen from inside",
		                 __FILE__, __LINE__);

		ld_rectf viewer;
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		const ld_pointf from = zoom_centre_of(viewer);
		zoom_stage_press(st, from, 1.0);
		for (int step = 1; step <= 3; ++step)
		{
			zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE,
			                               .via = UI_VIA_POINTER,
			                               .at = {from.x - 100.0f * (float)step, from.y},
			                               .time = 1.0 + 0.05 * step});
		}
		zoom_stage_release(st, (ld_pointf){from.x - 300.0f, from.y}, 1.2);
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		const double turned = df_panorama_view_yaw(camera);
		df_expect_bool_eq(t, true, fabs(turned - yaw) > 0.01, "a drag turns the camera", __FILE__, __LINE__);
		df_expect_near(t, turned * 180.0 / DF_PANORAMA_PI, (double)v->yaw, 0.01,
		               "and the viewer still looks where it was turned", __FILE__, __LINE__);
		df_expect_i32_eq(t, UI_PROJECT_PANORAMA, (int32_t)v->projection, "from inside the sphere", __FILE__, __LINE__);
	}
	zoom_stage_close(t, st);
	df_test_fixture_destroy(fx);
}

/* ---- The zoom navigator ---------------------------------------------------------------------------------------- */

/* What a navigator test adds to a zoom stage: the texture table the views draw from, and the setting it pins the
   navigator with, to put back. */
typedef struct nav_rig
{
	draw_textures* textures;
	df_zoom_navigator_mode kept_mode;
} nav_rig;

/* Pins the navigator on, so that it does not wait for the pointer to move, and makes the texture table; false when
   the table could not be made. nav_rig_end undoes it either way. */
static bool nav_rig_begin(dd_test* t, df_test_fixture* fx, nav_rig* rig)
{
	memset(rig, 0, sizeof *rig);
	rig->kept_mode = df_setting()->zoom_navigator;
	df_setting()->zoom_navigator = DF_ZOOM_NAVIGATOR_MODE_PINNED;
	if (!DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){16, df_alloc()}, df_alloc(), &rig->textures)))
	{
		rig->textures = NULL;
		return false;
	}
	fx->state.textures = rig->textures;
	return true;
}

/* Gives the selected picture what reading its file would: a texture for the viewer, without which it draws nothing
   over it, and the small copy the navigator shows, both dims pixels. False when that could not be done. */
static bool nav_rig_picture(dd_test* t, df_test_fixture* fx, nav_rig* rig, ld_size dims)
{
	df_texture_state* ts = fx->state.display != NULL ? fx->state.display->selected_texture1 : NULL;
	if (!DD_EXPECT(t,
	               ts != NULL && rig->textures != NULL && ts->tex.generation == 0 && ts->zoom_staged_surface == NULL))
	{
		return false;
	}
	df_image* pic = df_image_create(DD_PIXEL_BGRA8, dims.width, dims.height);
	if (!DD_EXPECT(t, pic != NULL))
	{
		return false;
	}
	draw_texture_ref ref = {0, 0};
	const bool put = DD_EXPECT_OK(t, draw_textures_put(rig->textures, df_image_view(pic), &ref));
	df_image_release(pic);
	if (!put)
	{
		return false;
	}
	ts->tex = ref;
	/* The texture state keeps it and lets it go. */
	ts->zoom_staged_surface = df_image_create(DD_PIXEL_BGRA8, dims.width, dims.height);
	return DD_EXPECT(t, ts->zoom_staged_surface != NULL);
}

/* Hides the navigator through ops, when given, so that no later test finds the viewer holding back its place; closes
   the stage; lets the textures go while the display that holds them is there; and puts the setting back. */
static void nav_rig_end(dd_test* t, zoom_stage* st, const df_view_ops* ops, df_test_fixture* fx, nav_rig* rig)
{
	if (st != NULL && ops != NULL)
	{
		df_setting()->zoom_navigator = DF_ZOOM_NAVIGATOR_MODE_OFF;
		zoom_stage_settle(st, ops, &fx->state);
	}
	zoom_stage_close(t, st);
	if (rig->textures != NULL)
	{
		if (fx->state.display != NULL)
		{
			df_texture_state_free_graphics_resources(fx->state.display->selected_texture1, rig->textures);
		}
		fx->state.textures = NULL;
		draw_textures_destroy(rig->textures, df_alloc());
		rig->textures = NULL;
	}
	df_setting()->zoom_navigator = rig->kept_mode;
}

static bool nav_rect_empty(ld_rectf r)
{
	return r.width <= 0.0f || r.height <= 0.0f;
}

/* The window's point across and down of the way over part, a part of the navigator in the dips of the viewer at
   viewer. */
static ld_pointf nav_point(ld_rectf viewer, ld_rectf part, float across, float down)
{
	return (ld_pointf){viewer.x + part.x + part.width * across, viewer.y + part.y + part.height * down};
}

/* A click on the middle of part, and what the app does once the model's zoom has moved. */
static void nav_click(zoom_stage* st, const df_view_ops* ops, df_view_state* s, ld_rectf viewer, ld_rectf part,
                      double time)
{
	const ld_pointf at = nav_point(viewer, part, 0.5f, 0.5f);
	zoom_stage_press(st, at, time);
	zoom_stage_release(st, at, time + 0.05);
	zoom_stage_settle(st, ops, s);
}

/* Lists the zoom photos, readies the first as read, and shows it in fullscreen at 100%: the stage, or NULL when any
   of it could not be done. */
static zoom_stage* nav_open_media(dd_test* t, df_test_fixture* fx, nav_rig* rig)
{
	zoom_stage* st = nav_rig_begin(t, fx, rig) && list_zoom_photos(t, fx) != 0 &&
	                         nav_rig_picture(t, fx, rig, (ld_size){32, 20})
	                     ? zoom_stage_open(t, &zoom_tables, (ld_size){2400, 1400}, df_view_media_ops.view(),
	                                       df_view_media_ops.fn, &fx->state)
	                     : NULL;
	if (st != NULL)
	{
		df_view_media_ops.activate(&fx->state, (ld_size){2400, 1400});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
	}
	return st;
}

// docs/zoom.md#navigator: a zoomed photo shows the navigator at the viewer's top right - its scale with the buttons
// along it, and the photo small under them - and the viewer leaves the pointer over it to the navigator. A fitted
// photo shows none, and nor does a zoomed one with the setting off.
static void should_show_the_zoom_navigator_at_the_top_right(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	nav_rig rig;
	zoom_stage* st = nav_open_media(t, fx, &rig);
	if (st != NULL)
	{
		const df_zoom_nav* nav = df_media_view_zoom_nav_for_tests(false);
		const ui_viewer_state* v = df_media_view_viewer_for_tests();
		df_expect_bool_eq(t, false, nav->shown, "a fitted photo shows no navigator", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, nav_rect_empty(v->hold), "and the viewer holds nothing back", __FILE__, __LINE__);

		df_zoom_view_state_set_explicit(&fx->state.common_display_state.zoom, 1.0, (df_pointd){0.5, 0.5});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		ld_rectf viewer;
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		df_expect_bool_eq(t, true, nav->shown && !nav->readout_only,
		                  "a zoomed photo shows the navigator, with its buttons", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  !nav_rect_empty(nav->layout.fit) && !nav_rect_empty(nav->layout.out) &&
		                      !nav_rect_empty(nav->layout.actual) && !nav_rect_empty(nav->layout.in),
		                  "fit, out, 100% and in", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, !nav_rect_empty(nav->layout.navigator), "and the photo small", __FILE__, __LINE__);
		df_expect_near(t, (double)viewer.width - 8.0, (double)(nav->layout.label.x + nav->layout.label.width), 1.0,
		               "at the viewer's right", __FILE__, __LINE__);
		df_expect_near(t, 8.0, (double)nav->layout.label.y, 1.0, "and top", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, nav->layout.navigator.y >= nav->layout.label.y + nav->layout.label.height,
		                  "the photo under the scale", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, !nav_rect_empty(v->hold), "where the viewer leaves the pointer to it", __FILE__,
		                  __LINE__);

		df_setting()->zoom_navigator = DF_ZOOM_NAVIGATOR_MODE_OFF;
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		df_expect_bool_eq(t, false, nav->shown, "with the setting off it goes", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, nav_rect_empty(v->hold), "and the viewer holds nothing back", __FILE__, __LINE__);
	}
	nav_rig_end(t, st, &df_view_media_ops, fx, &rig);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#navigator: a press on the navigator's photo looks there, at the same scale, as far as the photo's edge
// lets it; the pointer over the photo shows that it moves the view, and the press is not one on the photo itself.
static void should_look_where_the_zoom_navigator_is_pressed(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	nav_rig rig;
	zoom_stage* st = nav_open_media(t, fx, &rig);
	if (st != NULL)
	{
		const df_display_state* d = fx->state.display;
		const df_zoom_nav* nav = df_media_view_zoom_nav_for_tests(false);
		df_zoom_view_state_set_explicit(&fx->state.common_display_state.zoom, 1.0, (df_pointd){0.5, 0.5});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		ld_rectf viewer;
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		const ld_pointf at = nav_point(viewer, nav->layout.navigator, 0.1f, 0.1f);

		zoom_stage_press(st, at, 1.0);
		df_expect_i32_eq(t, (int32_t)UI_CURSOR_MOVE, (int32_t)st->hc.last_cursor,
		                 "the pointer over the photo shows that it moves the view", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, d->temporary_zoom, "a press there is not one on the photo", __FILE__, __LINE__);
		zoom_stage_release(st, at, 1.1);
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		const df_zoom_view_state* zoom = &fx->state.common_display_state.zoom;
		const df_pointd centre = df_zoom_view_state_center(zoom);
		df_expect_bool_eq(t, true, centre.x < 0.45 && centre.y < 0.45, "it looks towards the photo's top left",
		                  __FILE__, __LINE__);
		/* What shows is the photo's top left corner at the viewport's: fullscreen's bottom row may have hidden since,
		   growing the viewport, and what shows is always kept within the photo's edges. */
		const df_zoom_layout_state* layout = &d->zoom_layouts[0];
		const df_zoom_geometry shown = df_zoom_view_state_geometry(zoom, layout->source_extent, layout->viewport_extent,
		                                                           df_zoom_fit_scale(layout->source_extent,
		                                                                             layout->viewport_extent, false));
		df_expect_near(t, 0.0, shown.destination.x, 0.5, "as far as the photo's left edge lets it", __FILE__, __LINE__);
		df_expect_near(t, 0.0, shown.destination.y, 0.5, "and its top", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_display_state_is_zoom_mode(d) && !d->temporary_zoom, "still zoomed", __FILE__,
		                  __LINE__);
		df_expect_i32_eq(t, 100, df_display_state_zoom_scale_percent(d), "at the same scale", __FILE__, __LINE__);
	}
	nav_rig_end(t, st, &df_view_media_ops, fx, &rig);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#navigator: the navigator's buttons zoom in, out, to 100% and back to fit, each as it is released over
// itself; the pointer over a button shows a link, and once the photo fits the navigator goes.
static void should_zoom_with_the_navigator_buttons(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	nav_rig rig;
	zoom_stage* st = nav_open_media(t, fx, &rig);
	if (st != NULL)
	{
		const df_display_state* d = fx->state.display;
		const df_zoom_nav* nav = df_media_view_zoom_nav_for_tests(false);
		df_zoom_view_state_set_explicit(&fx->state.common_display_state.zoom, 1.0, (df_pointd){0.5, 0.5});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		ld_rectf viewer;
		df_media_view_picture_bounds_for_tests(&viewer, NULL);

		const ld_pointf over_in = nav_point(viewer, nav->layout.in, 0.5f, 0.5f);
		zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = over_in, .time = 0.5});
		zoom_stage_send(st, (ui_input){.kind = UI_IN_POINTER_MOVE,
		                               .via = UI_VIA_POINTER,
		                               .at = {over_in.x + 1.0f, over_in.y},
		                               .time = 0.6});
		df_expect_i32_eq(t, (int32_t)UI_CURSOR_LINK, (int32_t)st->hc.last_cursor, "the pointer over a button is a link",
		                 __FILE__, __LINE__);

		nav_click(st, &df_view_media_ops, &fx->state, viewer, nav->layout.in, 1.0);
		const int32_t zoomed_in = df_display_state_zoom_scale_percent(d);
		df_expect_bool_eq(t, true, zoomed_in > 100, "in zooms in", __FILE__, __LINE__);

		nav_click(st, &df_view_media_ops, &fx->state, viewer, nav->layout.out, 2.0);
		df_expect_bool_eq(t, true, df_display_state_zoom_scale_percent(d) < zoomed_in, "out zooms out", __FILE__,
		                  __LINE__);

		nav_click(st, &df_view_media_ops, &fx->state, viewer, nav->layout.in, 3.0);
		nav_click(st, &df_view_media_ops, &fx->state, viewer, nav->layout.actual, 4.0);
		df_expect_i32_eq(t, 100, df_display_state_zoom_scale_percent(d), "the scale shows the photo at 100%", __FILE__,
		                 __LINE__);

		nav_click(st, &df_view_media_ops, &fx->state, viewer, nav->layout.fit, 5.0);
		df_expect_bool_eq(t, false, df_display_state_is_zoom_mode(d), "fit fits the photo", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, nav->shown, "and the navigator goes", __FILE__, __LINE__);
	}
	nav_rig_end(t, st, &df_view_media_ops, fx, &rig);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#navigator: a panorama seen from inside has a button on its navigator that shows it flat, at 100%.
static void should_flatten_a_panorama_from_the_navigator(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	nav_rig rig;
	zoom_stage* st = nav_rig_begin(t, fx, &rig) && list_panorama_and_photo(t, fx) != 0 &&
	                         nav_rig_picture(t, fx, &rig, (ld_size){32, 16})
	                     ? zoom_stage_open(t, &zoom_tables, (ld_size){2400, 1400}, df_view_media_ops.view(),
	                                       df_view_media_ops.fn, &fx->state)
	                     : NULL;
	if (st != NULL)
	{
		df_view_media_ops.activate(&fx->state, (ld_size){2400, 1400});
		df_zoom_view_state_set_explicit(&fx->state.common_display_state.zoom, 1.5, (df_pointd){0.5, 0.5});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		const df_zoom_nav* nav = df_media_view_zoom_nav_for_tests(false);
		const ui_viewer_state* v = df_media_view_viewer_for_tests();
		df_expect_i32_eq(t, UI_PROJECT_PANORAMA, (int32_t)v->projection, "the zoomed panorama is seen from inside",
		                 __FILE__, __LINE__);
		df_expect_bool_eq(t, true, nav->shown && !nav_rect_empty(nav->layout.projection),
		                  "and its navigator offers to show it flat", __FILE__, __LINE__);

		ld_rectf viewer;
		df_media_view_picture_bounds_for_tests(&viewer, NULL);
		nav_click(st, &df_view_media_ops, &fx->state, viewer, nav->layout.projection, 1.0);
		df_expect_bool_eq(t, true, fx->state.common_display_state.panorama.flat, "which it does", __FILE__, __LINE__);
		df_expect_i32_eq(t, UI_PROJECT_FLAT, (int32_t)v->projection, "the viewer shows it flat", __FILE__, __LINE__);
		df_expect_i32_eq(t, 100, df_display_state_zoom_scale_percent(fx->state.display), "at 100%", __FILE__, __LINE__);
	}
	nav_rig_end(t, st, &df_view_media_ops, fx, &rig);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#another-screen: zoomed, the other screen's navigator shows its scale and the photo small, without the
// buttons, and a press on the photo there moves that screen's zoom and leaves the window fitted.
static void should_show_the_other_screens_zoom_on_its_navigator(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	nav_rig rig;
	zoom_stage* st = nav_rig_begin(t, fx, &rig) && list_zoom_photos(t, fx) != 0 &&
	                         nav_rig_picture(t, fx, &rig, (ld_size){32, 20})
	                     ? zoom_stage_open(t, &zoom_tables, (ld_size){2560, 1440}, df_view_presentation_ops.view(),
	                                       df_view_presentation_ops.fn, NULL)
	                     : NULL;
	if (st != NULL)
	{
		df_view_presentation_ops.activate(&fx->state, (ld_size){2560, 1440});
		zoom_stage_settle(st, &df_view_presentation_ops, &fx->state);
		const df_zoom_nav* nav = df_media_view_zoom_nav_for_tests(true);
		const df_common_display_state* common = &fx->state.common_display_state;
		df_expect_bool_eq(t, false, nav->shown, "fitted, the other screen shows no navigator", __FILE__, __LINE__);

		ld_rectf viewer;
		df_presentation_view_viewer_bounds_for_tests(&viewer);
		zoom_stage_wheel(st, zoom_centre_of(viewer), -1.0f, 0, 1.0);
		zoom_stage_settle(st, &df_view_presentation_ops, &fx->state);
		df_expect_bool_eq(t, true, nav->shown && nav->other_screen && nav->readout_only,
		                  "zoomed, it shows the other screen's scale", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, nav_rect_empty(nav->layout.fit) && nav_rect_empty(nav->layout.in),
		                  "without the buttons", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, !nav_rect_empty(nav->layout.navigator), "and the photo small", __FILE__, __LINE__);

		/* The wheel's pointer showed Close over the picture's top right; the navigator lies below it. */
		bool close_shown = false;
		ld_rectf close = {0};
		df_presentation_view_close_for_tests(&close_shown, &close);
		ld_rectf moved;
		df_presentation_view_viewer_bounds_for_tests(&moved);
		df_expect_bool_eq(t, true, close_shown, "the pointer showed Close", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, moved.y == viewer.y && moved.height == viewer.height,
		                  "and the picture stayed where it was", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, viewer.y + nav->layout.label.y >= close.y + close.height,
		                  "the navigator's scale is below Close", __FILE__, __LINE__);

		const df_pointd before = common->other_zoom.center;
		const ld_pointf at = nav_point(viewer, nav->layout.navigator, 0.1f, 0.1f);
		zoom_stage_press(st, at, 2.0);
		zoom_stage_release(st, at, 2.1);
		zoom_stage_settle(st, &df_view_presentation_ops, &fx->state);
		const df_pointd after = common->other_zoom.center;
		df_expect_bool_eq(t, true, after.x <= before.x + 1e-6 && after.y < before.y - 1e-6,
		                  "a press on the photo's top left looks towards it", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_zoom_view_state_is_fit(&common->zoom), "and leaves the window fitted", __FILE__,
		                  __LINE__);
		df_view_presentation_ops.deactivate(&fx->state);
		df_expect_bool_eq(t, false, nav->shown, "leaving the other screen hides it", __FILE__, __LINE__);
	}
	nav_rig_end(t, st, NULL, fx, &rig);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md#navigator: the navigator's menu lists scales, and choosing one shows the photo at it.
static void should_zoom_to_a_scale_chosen_from_the_zoom_menu(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	nav_rig rig;
	zoom_stage* st = nav_open_media(t, fx, &rig);
	if (st != NULL)
	{
		df_zoom_view_state_set_explicit(&fx->state.common_display_state.zoom, 1.0, (df_pointd){0.5, 0.5});
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		df_expect_bool_eq(t, true, df_commands_run(DF_CMD_MENU_ZOOM, 200), "the menu's 200% runs", __FILE__, __LINE__);
		zoom_stage_settle(st, &df_view_media_ops, &fx->state);
		df_expect_i32_eq(t, 200, df_display_state_zoom_scale_percent(fx->state.display), "and shows the photo at 200%",
		                 __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_media_view_zoom_nav_for_tests(false)->shown, "with the navigator", __FILE__,
		                  __LINE__);
	}
	nav_rig_end(t, st, &df_view_media_ops, fx, &rig);
	df_test_fixture_destroy(fx);
}

// The folder an item is in is a link wherever the view is not showing that folder, and left out where it is: the
// address box already says so.
static const df_selection_row* selection_row_of_value(const df_array* rows, dd_string val)
{
	for (size_t i = 0; i < rows->count; ++i)
	{
		const df_selection_row* r = (const df_selection_row*)df_array_at(rows, i);
		if (dd_string_eq(r->value, val))
		{
			return r;
		}
	}
	return NULL;
}

static bool selection_rows_have_value(const df_array* rows, dd_string val)
{
	return selection_row_of_value(rows, val) != NULL;
}

static void should_link_the_folder_of_an_item_found_elsewhere(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	uint8_t shown_buf[DF_PATH_CAP];
	uint8_t elsewhere_buf[DF_PATH_CAP];
	const dd_string shown = df_test_files_folder(dd_slice_of(shown_buf, sizeof shown_buf));
	const dd_string elsewhere = path_combine(shown, df_cs("elsewhere"),
	                                         dd_slice_of(elsewhere_buf, sizeof elsewhere_buf));

	df_search s;
	df_search_init(&s);
	(void)df_search_add_selector_text(&s, shown);
	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &s, (dd_view_string){NULL, 0}), "the view shows a folder",
	                  __FILE__, __LINE__);

	df_common_display_state common;
	df_common_display_state_init(&common);

	const struct
	{
		dd_string folder;
		const char* name;
		bool expected;
		const char* msg;
	} checks[] = {
		{elsewhere, "photo.jpg", true, "an item away from the folder shown links its own"},
		{shown, "photo.jpg", false, "one in the folder shown does not repeat it"},
		{elsewhere, "notes.bin", true, "so does a file that is not media"},
	};

	for (size_t i = 0; i < sizeof checks / sizeof checks[0]; ++i)
	{
		df_display_state* display = df_display_state_create(&common);
		display->is_one = true;
		select_new_test_item(fx, display, checks[i].folder, df_cs(checks[i].name), NULL, 0);
		set_test_display(fx, display);

		df_array rows;
		df_array_init(&rows, sizeof(df_selection_row));
		(void)df_view_state_create_selection_controls(&fx->state, false, &rows);
		df_expect_bool_eq(t, checks[i].expected, selection_rows_have_value(&rows, checks[i].folder), checks[i].msg,
		                  __FILE__, __LINE__);
		df_array_free(&rows);

		df_display_state_release(display);
		set_test_display(fx, NULL);
	}

	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

static void should_link_the_day_shown_in_selection_facts(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_common_display_state common;
	df_common_display_state_init(&common);
	df_item_metadata md = {0};
	df_date_pack_add(&md.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_utc_date(2021, 1, 5, 18, 45, 43),
	                 DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&md.dates, DF_DATE_SOURCE_EXIF_DIGITIZED, make_utc_date(2021, 1, 8, 14, 30, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	df_display_state* display = df_display_state_create(&common);
	display->is_one = true;
	select_new_test_item(fx, display, df_cs("c:"), df_cs("photo.jpg"), &md, 0);
	set_test_display(fx, display);

	for (int i = 0; i < 2; ++i)
	{
		const bool created = i != 0;
		df_search_init(&fx->state.search);
		if (created)
		{
			(void)DD_EXPECT(t, df_search_add_day(&fx->state.search, 8, 1, 2021, DF_DATE_PARTS_CREATED) == DD_OK);
		}
		df_array rows;
		df_array_init(&rows, sizeof(df_selection_row));
		(void)DD_EXPECT(t, df_view_state_create_selection_controls(&fx->state, created, &rows) == DD_OK);
		const dd_string label = df_tt_prep(df_tt(created ? DF_T_PROP_NAME_CREATED : DF_T_PROP_NAME_ORIGINAL));
		const df_selection_row* date = NULL;
		for (size_t j = 0; j < rows.count; ++j)
		{
			const df_selection_row* r = df_array_at(&rows, j);
			if (dd_string_eq(r->label, label))
			{
				date = r;
				break;
			}
		}
		if (DD_EXPECT(t, date != NULL))
		{
			uint8_t expected[DF_SHORT_TEXT_CAP];
			size_t len = 0;
			const int64_t civil = make_utc_date(2021, 1, created ? 8 : 5, 0, 0, 0);
			if (DD_EXPECT(t, pf_format_calendar_day(civil, dd_slice_of(expected, sizeof expected), &len) == DD_OK))
			{
				df_expect_text_eq(t, dd_string_make(expected, len), date->value,
				                  "the date fact displays the short date without repeating the time", __FILE__,
				                  __LINE__);
			}
			(void)DD_EXPECT(t, date->important == created);
			if (DD_EXPECT(t, date->has_link && date->link.term_count == 1))
			{
				const df_date_parts parts = date->link.terms[0].date_val;
				(void)DD_EXPECT(t, parts.target == (created ? DF_DATE_PARTS_CREATED : DF_DATE_PARTS_ORIGINAL));
				(void)DD_EXPECT(t, parts.day == (created ? 8 : 5) && parts.month == 1 && parts.year == 2021);
			}
		}
		df_array_free(&rows);
	}

	df_display_state_release(display);
	set_test_display(fx, NULL);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// docs/selection-controls.md#text-to-read: an address in a title is a link of its own - a click on it opens it, where a
// click on the rest searches for what is related - and the title's menu opens or copies it, and copies the title.
static void should_open_an_address_in_a_title(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_common_display_state common;
	df_common_display_state_init(&common);

	df_item_metadata md;
	memset(&md, 0, sizeof md);
	md.title = df_interned_of(df_cs("Heat https://example.com/heat"));

	df_display_state* display = df_display_state_create(&common);
	display->is_one = true;
	select_new_test_item(fx, display, df_cs("c:"), df_cs("heat.jpg"), &md, 0);
	set_test_display(fx, display);

	df_array rows;
	df_array_init(&rows, sizeof(df_selection_row));
	(void)df_view_state_create_selection_controls(&fx->state, false, &rows);
	bool found_addr = false;
	for (size_t i = 0; i < rows.count; ++i)
	{
		const df_selection_row* r = (const df_selection_row*)df_array_at(&rows, i);
		if (txt_contains(r->value, df_cs("https://example.com/heat")))
		{
			found_addr = true;
			break;
		}
	}
	df_expect_bool_eq(t, true, found_addr, "the title holds the address", __FILE__, __LINE__);
	df_array_free(&rows);

	(void)df_link_reply_menu;
	df_expect_bool_eq(t, true, df_tt(DF_T_OPEN_LINK).len > 0 && df_tt(DF_T_COPY_LINK_ADDRESS).len > 0,
	                  "open link and copy link address", __FILE__, __LINE__);

	df_display_state_release(display);
	set_test_display(fx, NULL);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// Whom a picture names stands beside where and when it was taken - each name a way to the other pictures naming them
// - in the panel and in full screen alike, the names one bullet that wraps as a whole.
static void should_name_the_people_in_a_picture(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_common_display_state common;
	df_common_display_state_init(&common);

	df_item_metadata md;
	memset(&md, 0, sizeof md);
	md.people = df_interned_of(df_cs("Jane Doe\tAnn Lee"));

	df_display_state* display = df_display_state_create(&common);
	display->is_one = true;
	select_new_test_item(fx, display, df_cs("c:"), df_cs("photo.jpg"), &md, 0);
	set_test_display(fx, display);

	for (int compact = 0; compact < 2; ++compact)
	{
		df_array rows;
		df_array_init(&rows, sizeof(df_selection_row));
		(void)df_view_state_create_selection_controls(&fx->state, compact != 0, &rows);
		const df_selection_row* jane = selection_row_of_value(&rows, df_cs("Jane Doe"));
		const df_selection_row* ann = selection_row_of_value(&rows, df_cs("Ann Lee"));
		df_expect_bool_eq(t, true, jane != NULL && ann != NULL,
		                  compact ? "both people are named in full screen" : "both people are named in the panel",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, jane != NULL && ann != NULL && jane->group != 0 && jane->group == ann->group,
		                  "the names are one bullet", __FILE__, __LINE__);
		df_array_free(&rows);
	}

	df_display_state_release(display);
	set_test_display(fx, NULL);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// docs/product.md#selection-and-viewing: beside a picture's date, in the panel and in full screen, On this day says how
// many years have items taken on its day and month, this one among them, once another year has some - and opens the
// search that lists them.
static void should_link_on_this_day_beside_a_pictures_date(dd_test* t)
{
	struct
	{
		uint8_t base_buf[DF_PATH_CAP];
		uint8_t missing_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t folder_buf[DF_PATH_CAP];
		df_search otd_search;
		df_common_display_state common;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const df_on_this_day_exclusions* saved_ex = df_current_on_this_day_exclusions();
	df_array saved_folders;
	df_array saved_people;
	df_array_init(&saved_folders, sizeof(dd_string));
	df_array_init(&saved_people, sizeof(dd_string));
	if (saved_ex != NULL && saved_ex->folders.len > 0)
	{
		(void)df_array_append(&saved_folders,
		                      dd_view_of(saved_ex->folders.p, saved_ex->folders.len * sizeof(dd_string)));
	}
	if (saved_ex != NULL && saved_ex->people.len > 0)
	{
		(void)df_array_append(&saved_people, dd_view_of(saved_ex->people.p, saved_ex->people.len * sizeof(dd_string)));
	}
	if (saved_ex != NULL)
	{
		df_shared_release(&saved_ex->shared);
	}
	df_set_on_this_day_exclusions((dd_view_string){NULL, 0}, (dd_view_string){NULL, 0});

	const dd_string base = df_test_temps_next_folder(df_cs("on-this-day-panel-base"),
	                                                 dd_slice_of(fixture_scratch->base_buf,
	                                                             sizeof fixture_scratch->base_buf));
	const dd_string missing = path_combine(base, df_cs("missing"),
	                                       dd_slice_of(fixture_scratch->missing_buf,
	                                                   sizeof fixture_scratch->missing_buf));
	const dd_string root = path_combine(missing, df_cs("on-this-day-panel-missing"),
	                                    dd_slice_of(fixture_scratch->root_buf, sizeof fixture_scratch->root_buf));
	const dd_string folder = path_combine(root, df_cs("photos"),
	                                      dd_slice_of(fixture_scratch->folder_buf, sizeof fixture_scratch->folder_buf));

	df_db_item rows[4];
	memset(rows, 0, sizeof rows);
	const struct
	{
		const char* name;
		int32_t year;
		int32_t month;
		int32_t day;
		int32_t hour;
	} row_defs[4] = {
		{"2010.jpg", 2010, 12, 24, 9},
		{"2015.jpg", 2015, 12, 24, 9},
		{"2019.jpg", 2019, 12, 24, 12},
		{"boxing-day.jpg", 2012, 12, 25, 12},
	};
	for (size_t i = 0; i < 4; ++i)
	{
		rows[i].path = df_intern(df_cs(row_defs[i].name));
		rows[i].metadata_scanned = make_utc_date(2026, 1, 1, 0, 0, 0);
		rows[i].has_metadata = true;
		rows[i].metadata.file_name = df_interned_of(rows[i].path);
		df_date_pack_add(&rows[i].metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL,
		                 make_utc_date(row_defs[i].year, row_defs[i].month, row_defs[i].day, row_defs[i].hour, 0, 0),
		                 DF_DATE_PACK_NO_OFFSET);
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		df_set_on_this_day_exclusions((dd_view_string){(const dd_string*)saved_folders.p, saved_folders.count},
		                              (dd_view_string){(const dd_string*)saved_people.p, saved_people.count});
		df_array_free(&saved_folders);
		df_array_free(&saved_people);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_index_state_merge_folder(&fx->index, root, (df_db_item_view){NULL, 0});
	df_index_state_merge_folder(&fx->index, folder, (df_db_item_view){rows, 4});
	df_index_state_cache_load_complete(&fx->index);
	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rf = (dd_string*)df_array_push(&roots.folders);
	if (rf != NULL)
	{
		*rf = df_intern(root);
	}
	df_index_state_index_roots(&fx->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fx->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&fx->index, &df_test_cancel, df_test_cancel_gen);
	df_index_roots_free(&roots);

	(void)df_view_state_on_this_day_years(&fx->state, 12, 24);
	const df_array* years = df_view_state_on_this_day_years(&fx->state, 12, 24);
	df_expect_bool_eq(t, true, years != NULL && years->count == 3, "the panel counts the years, this one among them",
	                  __FILE__, __LINE__);

	(void)df_view_state_on_this_day_years(&fx->state, 12, 25);
	const df_array* boxing_years = df_view_state_on_this_day_years(&fx->state, 12, 25);
	df_expect_bool_eq(t, true, boxing_years == NULL || boxing_years->count <= 1,
	                  "a day no other year has items on has no link", __FILE__, __LINE__);

	df_search_init(&fixture_scratch->otd_search);
	(void)df_on_this_day_search(12, 24, NULL, &fixture_scratch->otd_search);
	df_expect_bool_eq(t, true, !df_search_is_empty(&fixture_scratch->otd_search),
	                  "and opens the search that lists them", __FILE__, __LINE__);

	df_common_display_state_init(&fixture_scratch->common);
	df_display_state* song_display = df_display_state_create(&fixture_scratch->common);
	song_display->is_one = true;
	df_item_metadata song_md;
	memset(&song_md, 0, sizeof song_md);
	df_date_pack_add(&song_md.dates, DF_DATE_SOURCE_FILE_CREATED, make_utc_date(2019, 12, 24, 12, 0, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	select_new_test_item(fx, song_display, folder, df_cs("carol.mp3"), &song_md, 0);
	set_test_display(fx, song_display);
	df_array song_rows;
	df_array_init(&song_rows, sizeof(df_selection_row));
	(void)df_view_state_create_selection_controls(&fx->state, false, &song_rows);
	bool song_has_otd = false;
	for (size_t i = 0; i < song_rows.count; ++i)
	{
		const df_selection_row* r = (const df_selection_row*)df_array_at(&song_rows, i);
		if (r != NULL && dd_string_eq(r->label, df_tt(DF_T_RELATED_GROUP_ON_THIS_DAY)))
		{
			song_has_otd = true;
			break;
		}
	}
	df_expect_bool_eq(t, false, song_has_otd, "and a song, whose date is when it became a file, has none", __FILE__,
	                  __LINE__);
	df_array_free(&song_rows);
	df_display_state_release(song_display);
	set_test_display(fx, NULL);
	df_common_display_state_free(&fixture_scratch->common);

	df_test_fixture_destroy(fx);
	df_set_on_this_day_exclusions((dd_view_string){(const dd_string*)saved_folders.p, saved_folders.count},
	                              (dd_view_string){(const dd_string*)saved_people.p, saved_people.count});
	df_array_free(&saved_folders);
	df_array_free(&saved_people);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A day's count, a day's years or a place whose work the queue refused is not left marked as being worked out: the
// next paint asks for it again, and the answer comes.
static void should_ask_again_for_answers_whose_work_was_refused(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	const int64_t eve = make_utc_date(2019, 12, 24, 12, 0, 0);
	df_async_refuse_queue_for_tests(DF_QUEUE_QUERY, true);
	(void)df_view_state_day_item_count(&fx->state, eve);
	(void)df_view_state_on_this_day_years(&fx->state, 12, 24);
	df_async_refuse_queue_for_tests(DF_QUEUE_QUERY, false);
	(void)df_view_state_day_item_count(&fx->state, eve);
	(void)df_view_state_on_this_day_years(&fx->state, 12, 24);
	df_expect_bool_eq(t, true, df_view_state_day_item_count(&fx->state, eve) != NULL,
	                  "a day whose count was refused is counted when asked again", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_state_on_this_day_years(&fx->state, 12, 24) != NULL, "and its years are found",
	                  __FILE__, __LINE__);

	const df_gps london = {51.5074, -0.1278};
	df_async_refuse_queue_for_tests(DF_QUEUE_LOCATION, true);
	(void)df_view_state_derived_location(&fx->state, london);
	df_async_refuse_queue_for_tests(DF_QUEUE_LOCATION, false);
	(void)df_view_state_derived_location(&fx->state, london);
	df_expect_bool_eq(t, true, df_view_state_derived_location(&fx->state, london) != NULL,
	                  "a place whose lookup was refused is resolved when asked again", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// An open whose query the queue refused still stands on the search it opened: the view's next tick asks for the
// items again, and they are listed.
static void should_list_a_search_whose_query_was_refused(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_async_refuse_queue_for_tests(DF_QUEUE_QUERY, true);
	const bool opened = df_test_fixture_browse(fx, df_string_empty());
	df_async_refuse_queue_for_tests(DF_QUEUE_QUERY, false);
	df_expect_bool_eq(t, true, opened && fx->state.has_unpublished_open && df_listing_count(&fx->state.listing) == 0,
	                  "a refused query still opens the folder, its items to come", __FILE__, __LINE__);

	df_view_state_tick(&fx->state, 0.0);
	df_expect_bool_eq(t, true, !fx->state.has_unpublished_open && df_listing_count(&fx->state.listing) > 0,
	                  "the next tick asks again, and they are listed", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// A listing's visits are derived again whenever it changes: a derivation the queue refused leaves no places shown,
// rather than the last listing's.
static void should_show_no_visits_rather_than_the_last_listings(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_refresh_visits(&fx->state);
	df_expect_bool_eq(t, true, fx->state.visits != NULL, "a listing's visits are derived", __FILE__, __LINE__);

	df_async_refuse_queue_for_tests(DF_QUEUE_LOCATION, true);
	df_view_state_refresh_visits(&fx->state);
	df_async_refuse_queue_for_tests(DF_QUEUE_LOCATION, false);
	df_expect_bool_eq(t, true, fx->state.visits == NULL && fx->state.visits_pending == NULL,
	                  "and a derivation that never started leaves none, not the last listing's", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// A tag review whose query the queue refused shows it failed rather than searching for good, and choosing the tag
// again asks again.
static void should_show_a_tag_review_whose_query_was_refused_as_failed(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_tag_review_reset();
	df_async_refuse_queue_for_tests(DF_QUEUE_QUERY, true);
	df_tag_review_tag(&fx->state, df_cs("beach"), false);
	df_async_refuse_queue_for_tests(DF_QUEUE_QUERY, false);
	df_expect_bool_eq(t, false, df_tag_review_reviewing(), "a review whose query was refused is not searching",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_RESULT_FAILED), df_tag_review_status(), "but shows it failed", __FILE__, __LINE__);

	df_tag_review_tag(&fx->state, df_cs("beach"), false);
	df_expect_bool_eq(t, false, dd_string_eq(df_tag_review_status(), df_tt(DF_T_RESULT_FAILED)),
	                  "choosing the tag again asks again", __FILE__, __LINE__);

	df_tag_review_reset();
	df_test_fixture_destroy(fx);
}

// An Explore build lost on its way ends the build rather than leaving it under way for good, when a refresh would
// only ask for another once it ended: the next refresh builds again, and its model arrives.
static void should_build_explore_again_after_a_build_is_lost(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_explore_reset();
	df_async_refuse_queue_for_tests(DF_QUEUE_LOCATION, true);
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});
	/* A scope change supersedes the result, not the obligation to finish the outstanding build. */
	df_explore_open_person(&fx->state, df_cs("Anna"));
	df_async_refuse_ui_for_tests(true);
	(void)df_async_drain(64);
	df_async_refuse_ui_for_tests(false);
	df_async_refuse_queue_for_tests(DF_QUEUE_LOCATION, false);
	df_explore_layout_for_tests();
	df_expect_bool_eq(t, true, df_explore_current_model() == NULL, "a build lost on its way brings no model", __FILE__,
	                  __LINE__);

	df_view_explore_ops.refresh(&fx->state);
	(void)df_async_drain(64);
	df_explore_layout_for_tests();
	df_expect_bool_eq(t, true, df_explore_current_model() != NULL, "but the next refresh builds again", __FILE__,
	                  __LINE__);

	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_test_fixture_destroy(fx);
}

static void should_layout_nested_metadata_document_panels(dd_test* t)
{
	df_metadata_block block;
	df_metadata_block_init(&block, DF_METADATA_EXIF);
	df_metadata_kv row;
	memset(&row, 0, sizeof row);
	row.key = df_intern(df_cs("Payload"));
	row.id = df_intern(df_cs("payload"));
	row.open_by_default = true;
	row.detail_kind = DF_META_DETAIL_BINARY;
	const uint8_t bytes[] = {'H', 'i', 0x00, 0xFF};
	row.detail.binary.bytes = dd_view_u8_make(bytes, sizeof bytes);
	if (DD_EXPECT_OK(t, df_metadata_kv_list_add(&block.values, &row)))
	{
		df_expect_size_eq(t, 1, block.values.items.count, "one metadata block creates one shared panel", __FILE__,
		                  __LINE__);
		const df_metadata_kv* added = (const df_metadata_kv*)df_array_at(&block.values.items, 0);
		df_expect_size_eq(t, 4, added->detail.binary.bytes.len, "binary bytes preserved", __FILE__, __LINE__);

		df_document_canvas_state cs;
		df_document_canvas_init(&cs, false);
		if (DD_EXPECT_OK(t, df_document_canvas_set_dump_bytes(&cs, added->detail.binary.bytes)))
		{
			draw_text_host thost;
			draw_text_cache* tc = create_test_text_cache(t, &thost);
			if (tc != NULL)
			{
				const draw_font code_font = df_monitor_font_code(tc, 1.0f);
				const float doc_h = df_document_canvas_measure(&cs, tc, code_font, 1.0f, 600.0f);
				df_expect_bool_eq(t, true, cs.doc != NULL, "nested document controls belong to the common element tree",
				                  __FILE__, __LINE__);
				df_expect_bool_eq(t, true, doc_h > 0.0f,
				                  "layout reaches the document body rather than assigning only the outer panel bounds",
				                  __FILE__, __LINE__);

				const size_t rows = df_document_state_row_count(cs.doc);
				bool has_hex_text = false;
				for (size_t r = 0; r < rows; ++r)
				{
					df_document_row_text rt;
					df_document_row_text_init(&rt);
					if (df_document_state_row_text(cs.doc, r, added->detail.binary.bytes, &rt) == DD_OK &&
					    txt_contains(df_document_row_text_display(&rt), df_cs("48 69 00 FF")))
					{
						has_hex_text = true;
					}
					df_document_row_text_free(&rt);
					if (has_hex_text)
					{
						break;
					}
				}
				df_expect_bool_eq(t, true, has_hex_text, "48 69 00 FF", __FILE__, __LINE__);

				bool row_open = true;
				const float open_h = row_open ? doc_h : 0.0f;
				row_open = false;
				const float closed_h = row_open ? doc_h : 0.0f;
				df_expect_bool_eq(t, true, closed_h < open_h, "closing the row removes its document's layout height",
				                  __FILE__, __LINE__);
				df_expect_bool_eq(t, true, !row_open && cs.doc != NULL,
				                  "a closed document is hidden without leaving the owning tree", __FILE__, __LINE__);
				draw_text_cache_destroy(tc, df_alloc());
			}
		}
		df_document_canvas_free(&cs);
	}
	df_metadata_block_free(&block);
}

static void should_toggle_a_sid_voice_after_its_monitor_is_rebuilt(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	set_test_display(fx, display);

	draw_text_host thost;
	draw_text_cache* tc = create_test_text_cache(t, &thost);
	if (tc == NULL)
	{
		df_display_state_release(display);
		set_test_display(fx, NULL);
		df_common_display_state_free(&common);
		df_test_fixture_destroy(fx);
		return;
	}

	const draw_font code_font = df_monitor_font_code(tc, 1.0f);
	const ld_rect bounds = {0, 0, 1200, 900};
	double scale = 1.0;
	const df_sid_monitor_geometry l = df_sid_fit_monitor(bounds, 1.0, 1, tc, code_font, 0, &scale, true, false);
	df_expect_bool_eq(t, true, rect_w(l.mute[1]) > 0 && rect_w(l.solo[2]) > 0,
	                  "the buttons are found where they were drawn", __FILE__, __LINE__);

	df_sid_monitor_state mon;
	df_sid_monitor_init(&mon, display, true, false);
	mon.drawn = l;
	mon.layout_bounds = bounds;
	mon.layout_scale = 1.0;
	mon.used_scale = scale;

	const ld_pointf mute1_pt = {(float)l.mute[1].left + (float)rect_w(l.mute[1]) / 2.0f,
	                            (float)l.mute[1].top + (float)rect_h(l.mute[1]) / 2.0f};
	const ld_pointf solo2_pt = {(float)l.solo[2].left + (float)rect_w(l.solo[2]) / 2.0f,
	                            (float)l.solo[2].top + (float)rect_h(l.solo[2]) / 2.0f};

	ui_input in_down;
	memset(&in_down, 0, sizeof in_down);
	in_down.kind = UI_IN_POINTER_DOWN;
	in_down.button = UI_POINTER_LEFT;
	in_down.at = mute1_pt;
	(void)df_sid_monitor_pointer(&mon, NULL, &in_down);

	ui_input in_up;
	memset(&in_up, 0, sizeof in_up);
	in_up.kind = UI_IN_POINTER_UP;
	in_up.button = UI_POINTER_LEFT;
	in_up.at = mute1_pt;
	(void)df_sid_monitor_pointer(&mon, NULL, &in_up);

	in_down.at = solo2_pt;
	(void)df_sid_monitor_pointer(&mon, NULL, &in_down);
	in_up.at = solo2_pt;
	(void)df_sid_monitor_pointer(&mon, NULL, &in_up);

	df_expect_bool_eq(t, true, display->sid_mix.muted[1] && !display->sid_mix.muted[0] && !display->sid_mix.muted[2],
	                  "a release still mutes its voice alone", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, display->sid_mix.solo, "and the other solos its voice", __FILE__, __LINE__);

	in_up.at = mute1_pt;
	(void)df_sid_monitor_pointer(&mon, NULL, &in_up);
	df_expect_bool_eq(t, true, display->sid_mix.muted[1], "and a release with no press of its own does nothing",
	                  __FILE__, __LINE__);

	df_display_state* next_display = df_display_state_create(&common);
	set_test_display(fx, next_display);
	df_sid_monitor_state next_mon;
	df_sid_monitor_init(&next_mon, next_display, true, false);
	next_mon.drawn = l;
	next_mon.layout_bounds = bounds;
	next_mon.layout_scale = 1.0;
	next_mon.used_scale = scale;

	in_down.at = mute1_pt;
	(void)df_sid_monitor_pointer(&mon, NULL, &in_down);
	in_up.at = mute1_pt;
	(void)df_sid_monitor_pointer(&mon, NULL, &in_up);
	df_expect_i32_eq(t, -1, next_display->sid_mix.solo,
	                 "a held control cannot copy the previous item's mix onto a new item", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, display->sid_mix.solo, "the outgoing display's mix stays its own", __FILE__, __LINE__);

	df_display_state_release(next_display);

	draw_text_cache_destroy(tc, df_alloc());
	df_display_state_release(display);
	set_test_display(fx, NULL);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// A disk's listing stands where media does, above the item's panel, and a row naming a program runs it. The
// running machine takes the listing's place, held above the panel as a picture is, until Escape or Back.
static void should_run_a_commodore_disk_from_its_listing(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	df_array prg_bytes;
	df_array_init(&prg_bytes, sizeof(uint8_t));
	(void)df_make_test_c64_program(df_cs("HI"), &prg_bytes);
	const uint8_t seq_bytes[] = {'N', 'O'};
	const df_test_c64_file files[] = {
		{df_cs("NOTES"), 0x81, dd_view_u8_make(seq_bytes, sizeof seq_bytes)},
		{df_cs("HELLO"), 0x82, df_array_bytes(&prg_bytes)},
	};
	df_array d64_bytes;
	df_array_init(&d64_bytes, sizeof(uint8_t));
	(void)df_make_test_d64((df_test_c64_file_view){files, 2}, &d64_bytes);
	df_array_free(&prg_bytes);

	uint8_t d64_path_buf[DF_PATH_CAP];
	const dd_string d64_path = df_test_temps_next_path(df_cs(".d64"), dd_slice_of(d64_path_buf, sizeof d64_path_buf));
	(void)df_test_write_file(d64_path, df_array_bytes(&d64_bytes));

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	display->is_one = true;
	select_new_test_item(fx, display, sys_path_folder(d64_path), sys_path_file_name(d64_path), NULL, 0);
	(void)df_array_copy(&display->selected_item_data, &d64_bytes);
	df_array_free(&d64_bytes);
	set_test_display(fx, display);

	df_c64_disk_state disk;
	df_c64_disk_init(&disk, display, NULL);
	df_c64_disk_reload(&disk, NULL);
	const ld_rect pane = {0, 0, 400, 600};
	df_media_column_item listing_item = {
		.desired = {400, df_c64_disk_measure_height(&disk, NULL, 1.0f, 400)},
		.is_media = true,
	};
	df_media_column_item panel_item = {.desired = {400, 120}, .is_media = false};
	df_media_column_item* prio[2] = {&listing_item, &panel_item};
	(void)df_layout_media_column(prio, 2, NULL, 0, prio, 2, pane, &listing_item);
	df_expect_bool_eq(t, true, listing_item.bounds.bottom > listing_item.bounds.top,
	                  "the listing comes first, where media does", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, listing_item.bounds.bottom <= panel_item.bounds.top, "above the item's panel", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 1, disk.start_row, "Start selects the first runnable program", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, disk.runs[0] == 0, "a sequential file does not run", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, disk.runs[1] != 0, "a program does", __FILE__, __LINE__);

	ui_scroller scroller;
	memset(&scroller, 0, sizeof scroller);
	scroller.viewport = (ld_sizef){400.0f, 600.0f};
	scroller.content = (ui_scroll_size){400.0, 1800.0};
	scroller.offset.y = 600.0f;
	df_expect_i32_eq(t, 600, (int32_t)scroller.offset.y, "the listing scrolled to its row", __FILE__, __LINE__);

	df_view_state_start_c64(&fx->state, 1);
	df_expect_bool_eq(t, true, display->c64 != NULL, "clicking the program's row starts the machine", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, display->c64 != NULL, "on a thread of its own", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_display_state_is_running_c64(display), "which counts as running from then", __FILE__,
	                  __LINE__);

	const df_media_presentation pres = df_classify_media_presentation(&fx->state, display, false);
	df_expect_bool_eq(t, true, pres.kind == DF_MEDIA_PRES_C64_RUNNING && pres.picture,
	                  "the machine takes the listing's place", __FILE__, __LINE__);
	scroller.offset.y = 0.0f;
	df_expect_i32_eq(t, 0, (int32_t)scroller.offset.y, "at the top of the column", __FILE__, __LINE__);

	df_media_column_item screen_item = {.desired = {400, 500}, .is_media = true};
	df_media_column_item* sprio[2] = {&screen_item, &panel_item};
	(void)df_layout_media_column(sprio, 2, NULL, 0, sprio, 2, pane, &screen_item);
	df_expect_size_eq(t, 2, sizeof sprio / sizeof sprio[0], "held above the fold with the item's panel", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, (screen_item.bounds.bottom - screen_item.bounds.top) >= 300,
	                  "keeping half the pane, as media does", __FILE__, __LINE__);
	df_c64_screen_state screen_st;
	df_c64_screen_init(&screen_st, display, false);
	df_expect_bool_eq(t, true, screen_st.controls_bounds.top <= screen_st.back.top || screen_st.back.top == 0,
	                  "its picture above Back", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_view_state_c64_key_down(&fx->state, PF_KEY_UP, 0), "the arrows go to the machine",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_state_c64_key_down(&fx->state, PF_KEY_ESCAPE, 0), "and Escape", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, display->c64 == NULL, "which leaves it", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_state_c64_key_down(&fx->state, PF_KEY_UP, 0),
	                  "after which the keys are the view's again", __FILE__, __LINE__);

	df_c64_disk_reload(&disk, NULL);
	df_expect_bool_eq(t, true, disk.runs[1] != 0, "showing the listing again", __FILE__, __LINE__);
	df_view_state_start_c64(&fx->state, 1);
	df_expect_bool_eq(t, true, display->c64 != NULL, "the program runs again", __FILE__, __LINE__);
	df_view_state_stop_c64(&fx->state);
	df_expect_bool_eq(t, true, display->c64 == NULL, "and Back leaves it as Escape does", __FILE__, __LINE__);
	df_c64_disk_reload(&disk, NULL);
	df_expect_bool_eq(t, true, disk.runs[1] != 0, "showing the listing again", __FILE__, __LINE__);

	df_c64_disk_free(&disk);
	df_display_state_release(display);
	set_test_display(fx, NULL);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

static void press_disk(df_c64_disk_state* disk, ld_rect r)
{
	const ld_pointf at = {(float)((r.left + r.right) / 2 - disk->bounds.left),
	                      (float)((r.top + r.bottom) / 2 - disk->bounds.top)};
	const ui_input down = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = at};
	const ui_input up = {.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = at};
	(void)df_c64_disk_pointer(disk, NULL, &down);
	(void)df_c64_disk_pointer(disk, NULL, &up);
}

static bool zip_test_files(dd_string zip_path, const df_test_c64_file* files, size_t count)
{
	char path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".bin"), dd_slice_of(path_buf, sizeof path_buf));
	df_zip_file zip = {0};
	bool ok = df_zip_create(&zip, zip_path) == DD_OK;
	for (size_t i = 0; ok && i < count; ++i)
	{
		ok = df_test_write_file(path, files[i].bytes) && df_zip_add_file(&zip, path, files[i].name) == DD_OK;
	}
	return df_zip_close(&zip) == DD_OK && ok;
}

// Collections keep each game zipped, so an archive with one C64 file is shown as that file, and one with several lists
// them for the user to open, with Back and Escape returning to the list. Nothing is written beside the archive.
static void should_open_the_commodore_files_in_an_archive(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	df_array prg;
	df_array_init(&prg, sizeof(uint8_t));
	(void)df_make_test_c64_program(df_cs("HI"), &prg);
	const df_test_c64_file on_disk[] = {{df_cs("HELLO"), 0x82, df_array_bytes(&prg)}};
	df_array d64;
	df_array_init(&d64, sizeof(uint8_t));
	(void)df_make_test_d64((df_test_c64_file_view){on_disk, 1}, &d64);
	const dd_view_u8 note = dd_string_bytes(df_cs("Side A first."));
	const df_test_c64_file members[] = {{df_cs("readme.txt"), 0, note},
	                                    {df_cs("side a.d64"), 0, df_array_bytes(&d64)},
	                                    {df_cs("side b.d64"), 0, df_array_bytes(&d64)},
	                                    {df_cs("bad.tap"), 0, note}};

	char zip_buf[DF_PATH_CAP];
	dd_string zip = df_test_temps_next_path(df_cs(".zip"), dd_slice_of(zip_buf, sizeof zip_buf));
	DD_EXPECT(t, zip_test_files(zip, members, 2));
	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* placeholder = df_display_state_create(&common);
	select_new_test_item(fx, placeholder, sys_path_folder(zip), sys_path_file_name(zip), NULL, 0);
	df_display_state* d = fx->state.display;
	if (DD_EXPECT(t, d != NULL))
	{
		DD_EXPECT(t, d->c64_media == DF_C64_MEDIA_DISK && d->c64_member == 0);
		DD_EXPECT(t, df_classify_media_presentation(&fx->state, d, false).kind == DF_MEDIA_PRES_C64_DISK);
		df_view_state_start_c64(&fx->state, 0);
		DD_EXPECT(t, d->c64 != NULL);
		df_view_state_stop_c64(&fx->state);
	}

	zip = df_test_temps_next_path(df_cs(".zip"), dd_slice_of(zip_buf, sizeof zip_buf));
	DD_EXPECT(t, zip_test_files(zip, members, 4));
	select_new_test_item(fx, placeholder, sys_path_folder(zip), sys_path_file_name(zip), NULL, 0);
	d = fx->state.display;
	if (DD_EXPECT(t, d != NULL))
	{
		DD_EXPECT(t, d->archive_items.count == 4);
		DD_EXPECT(t, df_classify_media_presentation(&fx->state, d, false).kind == DF_MEDIA_PRES_ARCHIVE);
		DD_EXPECT(t, !df_display_state_open_archive_member(d, &fx->state, 1));
		DD_EXPECT(t, df_display_state_open_archive_member(d, &fx->state, 4));
		DD_EXPECT(t, d->c64_media == DF_C64_MEDIA_NONE && d->c64_failed_member == 4);

		DD_EXPECT(t, df_display_state_open_archive_member(d, &fx->state, 3));
		DD_EXPECT(t, d->c64_media == DF_C64_MEDIA_DISK && d->c64_member == 3);
		df_expect_text_eq(t, df_cs("side b.d64"), df_cs(d->c64_name), "the row that was opened", __FILE__, __LINE__);
		DD_EXPECT(t, df_classify_media_presentation(&fx->state, d, false).kind == DF_MEDIA_PRES_C64_DISK);

		draw_text_host th;
		draw_text_cache* tc = create_test_text_cache(t, &th);
		df_c64_disk_state disk;
		df_c64_disk_init(&disk, d, NULL);
		dd_arena draw_arena;
		dd_arena_init_growable(&draw_arena, t->alloc, 4096);
		draw_list dlist;
		draw_recorder rec = draw_list_begin(&dlist, &draw_arena);
		const ui_paint_event pe = {.rec = &rec, .text = tc, .scale = 1.0f, .pixels = {0, 0, 400, 600}};
		df_c64_disk_paint(&disk, &pe);
		draw_list_end(&rec);
		dd_arena_free(&draw_arena);
		DD_EXPECT(t, disk.back_bounds.right > disk.back_bounds.left);
		DD_EXPECT(t, disk.back_bounds.right < disk.start_bounds.left);

		press_disk(&disk, disk.start_bounds);
		DD_EXPECT(t, d->c64 != NULL);
		DD_EXPECT(t, df_view_state_c64_key_down(&fx->state, PF_KEY_ESCAPE, 0));
		DD_EXPECT(t, d->c64 == NULL && d->c64_member == 3);
		press_disk(&disk, disk.back_bounds);
		DD_EXPECT(t, d->c64_media == DF_C64_MEDIA_NONE && d->selected_item_data.count == 0);
		DD_EXPECT(t, df_classify_media_presentation(&fx->state, d, false).kind == DF_MEDIA_PRES_ARCHIVE);
		df_c64_disk_free(&disk);
		draw_text_cache_destroy(tc, df_alloc());

		DD_EXPECT(t, df_display_state_open_archive_member(d, &fx->state, 2));
		DD_EXPECT(t, d->c64_member == 2);
		DD_EXPECT(t, df_view_state_escape(&fx->state));
		DD_EXPECT(t, d->c64_media == DF_C64_MEDIA_NONE);
	}

	df_array_free(&d64);
	df_array_free(&prg);
	set_test_display(fx, NULL);
	df_display_state_release(placeholder);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// A cartridge holds one thing to run, so it is drawn as one - its title on its label - with Start under it, in a
// panel short enough to be held above the fold with the item's panel.
static void should_start_a_commodore_cartridge(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	uint8_t crt[64];
	memset(crt, 0, sizeof crt);
	memcpy(crt, "C64 CARTRIDGE   ", 16);
	crt[0x13] = 0x40;
	crt[0x14] = 1;
	memcpy(crt + 0x20, "Test Cartridge", 14);

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	df_item item;
	df_index_folder* folder = NULL;
	(void)make_thumbnail_test_item(&item, &folder, df_cs("game.crt"), NULL);
	display->is_one = true;
	select_test_item_in_state(fx, display, &item);
	(void)df_array_append(&display->selected_item_data, dd_view_u8_make(crt, sizeof crt));
	set_test_display(fx, display);

	df_c64_cartridge_state cart;
	df_c64_cartridge_init(&cart, display);
	df_c64_cartridge_reload(&cart, NULL);

	draw_text_host th;
	draw_text_cache* tc = create_test_text_cache(t, &th);
	const int32_t cart_h = df_c64_cartridge_measure_height(&cart, tc, 1.0f, 400);
	const ld_rect pane = {0, 0, 400, 600};
	df_media_column_item cart_item = {.desired = {400, cart_h}, .is_media = true};
	df_media_column_item panel_item = {.desired = {400, 120}, .is_media = false};
	df_media_column_item* prio[2] = {&cart_item, &panel_item};
	(void)df_layout_media_column(prio, 2, NULL, 0, prio, 2, pane, &cart_item);
	df_expect_bool_eq(t, true, cart_item.bounds.bottom > cart_item.bounds.top, "the cartridge stands where media does",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, cart_item.bounds.bottom <= panel_item.bounds.top, "above the item's panel", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, df_cs("TEST CARTRIDGE"), df_cs(cart.title), "its label carries its header's name, in capitals",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 2, sizeof prio / sizeof prio[0], "held above the fold with the item's panel", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, cart.row >= 0, "Start is ready", __FILE__, __LINE__);

	dd_arena draw_arena;
	dd_arena_init_growable(&draw_arena, t->alloc, 4096);
	draw_list dlist;
	draw_recorder rec = draw_list_begin(&dlist, &draw_arena);
	const ui_paint_event pe = {
		.rec = &rec,
		.text = tc,
		.scale = 1.0f,
		.pixels = cart_item.bounds,
	};
	df_c64_cartridge_paint(&cart, &pe);
	draw_list_end(&rec);
	dd_arena_free(&draw_arena);
	df_expect_bool_eq(t, true,
	                  (cart.cartridge.bottom - cart.cartridge.top) > (cart.cartridge.right - cart.cartridge.left),
	                  "it stands in the shell's proportions, longer than it is wide", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  cart.row >= 0 && cart.start.right > cart.start.left && cart.start.top >= cart.cartridge.bottom,
	                  "Start is under it", __FILE__, __LINE__);

	const ui_input start_down = {
		.kind = UI_IN_POINTER_DOWN,
		.button = UI_POINTER_LEFT,
		.at = {(float)((cart.start.left + cart.start.right) / 2 - cart.bounds.left),
	           (float)((cart.start.top + cart.start.bottom) / 2 - cart.bounds.top)},
	};
	const ui_input start_up = {
		.kind = UI_IN_POINTER_UP,
		.button = UI_POINTER_LEFT,
		.at = start_down.at,
	};
	df_expect_bool_eq(t, true, df_c64_cartridge_pointer(&cart, NULL, &start_down) == UI_DONE, "where it is found",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_c64_cartridge_pointer(&cart, NULL, &start_up) == UI_DONE, "Start starts the machine",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, display->c64 != NULL, "on a thread of its own", __FILE__, __LINE__);
	df_view_state_stop_c64(&fx->state);

	const ui_input body_down = {
		.kind = UI_IN_POINTER_DOWN,
		.button = UI_POINTER_LEFT,
		.at = {(float)((cart.cartridge.left + cart.cartridge.right) / 2 - cart.bounds.left),
	           (float)((cart.cartridge.top + cart.cartridge.bottom) / 2 - cart.bounds.top)},
	};
	const ui_input body_up = {.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = body_down.at};
	df_expect_bool_eq(t, true,
	                  df_c64_cartridge_pointer(&cart, NULL, &body_down) == UI_DONE &&
	                      df_c64_cartridge_pointer(&cart, NULL, &body_up) == UI_DONE && display->c64 != NULL,
	                  "and the cartridge itself answers too", __FILE__, __LINE__);
	df_view_state_stop_c64(&fx->state);

	if (tc != NULL)
	{
		draw_text_cache_destroy(tc, df_alloc());
	}

	uint8_t blank_crt[64];
	memset(blank_crt, 0, sizeof blank_crt);
	memcpy(blank_crt, "C64 CARTRIDGE   ", 16);
	blank_crt[0x13] = 0x40;
	blank_crt[0x14] = 1;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();
	const c64_listing* blank = NULL;
	const dd_status st = c64_list_media(dd_view_u8_make(blank_crt, sizeof blank_crt), &scratch, &pack, &blank);
	DD_EXPECT_OK(t, st);
	df_expect_bool_eq(t, true, blank != NULL && c64_listing_rows(blank).len == 1, "it lists one row", __FILE__,
	                  __LINE__);
	if (blank != NULL)
	{
		uint8_t title_buf[DF_C64_CARTRIDGE_TITLE_CAP];
		df_expect_text_eq(t, df_cs("PITFALL"),
		                  df_c64_cartridge_title(blank, df_cs("pitfall"), dd_slice_of(title_buf, sizeof title_buf)),
		                  "a blank header gives way to the file's name", __FILE__, __LINE__);
	}
	if (pack.allocated)
	{
		dd_block_free(&blank->block, df_alloc());
	}
	dd_arena_free(&scratch);

	df_index_folder_release(folder);
	df_display_state_release(display);
	set_test_display(fx, NULL);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// Full screen shows a running machine above the item's panel, as the items view does. A task view shows neither,
// so opening one stops the machine rather than leaving it playing unseen, with the keys.
static void should_keep_a_commodore_64_running_only_where_it_is_seen(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	df_array prg_bytes;
	df_array_init(&prg_bytes, sizeof(uint8_t));
	(void)df_make_test_c64_program(df_cs("HI"), &prg_bytes);
	const df_test_c64_file files[] = {{df_cs("HELLO"), 0x82, df_array_bytes(&prg_bytes)}};
	df_array d64_bytes;
	df_array_init(&d64_bytes, sizeof(uint8_t));
	(void)df_make_test_d64((df_test_c64_file_view){files, 1}, &d64_bytes);
	df_array_free(&prg_bytes);

	uint8_t d64_path_buf[DF_PATH_CAP];
	const dd_string d64_path = df_test_temps_next_path(df_cs(".d64"), dd_slice_of(d64_path_buf, sizeof d64_path_buf));
	(void)df_test_write_file(d64_path, df_array_bytes(&d64_bytes));

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	display->is_one = true;
	select_new_test_item(fx, display, sys_path_folder(d64_path), sys_path_file_name(d64_path), NULL, 0);
	(void)df_array_copy(&display->selected_item_data, &d64_bytes);
	df_array_free(&d64_bytes);
	set_test_display(fx, display);

	df_expect_bool_eq(t, true, display->selected_item_data.count > 0, "the disk is listed", __FILE__, __LINE__);
	df_view_state_start_c64(&fx->state, 0);
	df_expect_bool_eq(t, true, display->c64 != NULL, "its program runs", __FILE__, __LINE__);

	fx->state.is_full_screen = true;
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_MEDIA);
	df_expect_bool_eq(t, true,
	                  df_classify_media_presentation(&fx->state, display, true).kind == DF_MEDIA_PRES_C64_RUNNING,
	                  "full screen shows the machine", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, display->c64 != NULL, "which keeps running there", __FILE__, __LINE__);

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_EDIT);
	df_expect_bool_eq(t, true, display->c64 == NULL, "a task view stops it", __FILE__, __LINE__);

	df_display_state_release(display);
	set_test_display(fx, NULL);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// Even a small unused margin matters: keep the picture's shape without rounding down to a whole scale.
static void should_fit_the_commodore_64_picture(dd_test* t)
{
	bool whole = false;
	ld_size fit = df_fit_c64_picture((ld_size){800, 600}, &whole);
	df_expect_bool_eq(t, true, !whole && fit.width == 800 && fit.height == 567, "a fractional scale fills the width",
	                  __FILE__, __LINE__);

	fit = df_fit_c64_picture((ld_size){1000, 544}, &whole);
	df_expect_bool_eq(t, true, whole && fit.width == 768 && fit.height == 544, "an exact scale fills the height",
	                  __FILE__, __LINE__);

	fit = df_fit_c64_picture((ld_size){1000, 2000}, &whole);
	df_expect_bool_eq(t, true, !whole && fit.width == 1000 && abs(fit.height - 708) <= 1,
	                  "filling the width when a whole multiple would give up too much", __FILE__, __LINE__);

	fit = df_fit_c64_picture((ld_size){300, 300}, &whole);
	df_expect_bool_eq(t, true, !whole && fit.width == 300 && fit.height <= 300,
	                  "shrunk below its own size when it must be", __FILE__, __LINE__);

	fit = df_fit_c64_picture((ld_size){0, 300}, &whole);
	df_expect_bool_eq(t, true, fit.width == 0 && fit.height == 0, "nothing with no room", __FILE__, __LINE__);
}

// The Explore timeline reads down from today a line a day, a header above each year: months with nothing in
// them fold into one row, years with nothing into another, and a week or a month is drawn exactly where its days
// are, so what the pointer is over is the part it opens.
static void explore_add_sample(df_explore_request* req, uint32_t day, dd_string country)
{
	df_explore_sample* s = (df_explore_sample*)df_array_push(&req->samples);
	if (s != NULL)
	{
		s->day = day;
		s->kind = DF_EXPLORE_KIND_PHOTO;
		s->country = df_intern(country);
		char buf[128];
		(void)snprintf(buf, sizeof buf, "c:\\explore\\%" PRIu32 "-%zu.jpg", day, req->samples.count);
		s->path = df_intern(df_cs(buf));
	}
}

static void should_lay_out_the_explore_timeline(dd_test* t)
{
	df_explore_request req;
	df_explore_request_init(&req);
	req.today = df_explore_day(2025, 3, 20);

	explore_add_sample(&req, df_explore_day(2025, 3, 10), df_string_empty());
	explore_add_sample(&req, df_explore_day(2025, 3, 10), df_string_empty());
	explore_add_sample(&req, df_explore_day(2025, 1, 30), df_string_empty());
	explore_add_sample(&req, df_explore_day(2023, 6, 1), df_string_empty());

	const df_explore_model* model = df_build_explore_model(&req, NULL);
	df_explore_request_free(&req);
	if (!DD_EXPECT(t, model != NULL))
	{
		return;
	}

	df_explore_timeline_metrics metrics = df_explore_timeline_metrics_defaults();
	metrics.day_height = 3;
	df_explore_timeline_layout layout;
	df_explore_timeline_layout_init(&layout);
	df_layout_explore_timeline(model, &metrics, false, &layout);

	const df_explore_row_kind expected[] = {
		DF_EXPLORE_ROW_YEAR, DF_EXPLORE_ROW_DAYS, DF_EXPLORE_ROW_GAP,  DF_EXPLORE_ROW_DAYS, DF_EXPLORE_ROW_EMPTY_YEARS,
		DF_EXPLORE_ROW_YEAR, DF_EXPLORE_ROW_GAP,  DF_EXPLORE_ROW_DAYS, DF_EXPLORE_ROW_GAP,
	};
	df_expect_size_eq(t, sizeof expected / sizeof expected[0], layout.rows.count,
	                  "a row for each year, run of days and run of nothing", __FILE__, __LINE__);

	const size_t n = df_min_size(sizeof expected / sizeof expected[0], layout.rows.count);
	for (size_t i = 0; i < n; ++i)
	{
		const df_explore_timeline_row* r = (const df_explore_timeline_row*)df_array_at(&layout.rows, i);
		df_expect_bool_eq(t, true, expected[i] == r->kind, "row is what it should be", __FILE__, __LINE__);
		if (i > 0)
		{
			const df_explore_timeline_row* prev = (const df_explore_timeline_row*)df_array_at(&layout.rows, i - 1);
			df_expect_i32_eq(t, prev->bottom, r->top, "each row starts where the last ended", __FILE__, __LINE__);
		}
	}

	if (layout.rows.count >= 5)
	{
		const df_explore_timeline_row* march = (const df_explore_timeline_row*)df_array_at(&layout.rows, 1);
		df_expect_u32_eq(t, df_explore_day(2025, 3, 20), march->last_day, "the newest day, today, is at the top",
		                 __FILE__, __LINE__);
		df_expect_u32_eq(t, df_explore_day(2025, 3, 1), march->first_day, "down to the first of the month", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, 20 * 3, march->bottom - march->top, "a line a day", __FILE__, __LINE__);

		const df_explore_timeline_row* february = (const df_explore_timeline_row*)df_array_at(&layout.rows, 2);
		df_expect_u32_eq(t, df_explore_day(2025, 2, 1), february->first_day, "a month with nothing folds away",
		                 __FILE__, __LINE__);

		const df_explore_timeline_row* empty_2024 = (const df_explore_timeline_row*)df_array_at(&layout.rows, 4);
		df_expect_i32_eq(t, 2024, empty_2024->year, "a year with nothing folds away too", __FILE__, __LINE__);
	}

	const uint32_t check_days[] = {df_explore_day(2025, 3, 20), df_explore_day(2025, 3, 10),
	                               df_explore_day(2025, 1, 30)};
	for (size_t i = 0; i < 3; ++i)
	{
		int32_t top = 0;
		const bool has_top = df_explore_timeline_top_of(&layout, check_days[i], &top);
		df_expect_bool_eq(t, true, has_top, "a day drawn has a line", __FILE__, __LINE__);
		if (has_top)
		{
			uint32_t day_out = 0;
			df_expect_bool_eq(t, true, df_explore_timeline_day_at(&layout, top, &day_out) && day_out == check_days[i],
			                  "and the line is that day's", __FILE__, __LINE__);
			df_expect_bool_eq(t, true,
			                  df_explore_timeline_day_at(&layout, top + 2, &day_out) && day_out == check_days[i],
			                  "all the way down it", __FILE__, __LINE__);
			const df_explore_timeline_row* yr = df_explore_timeline_year_row_at(&layout, top);
			df_expect_bool_eq(t, true, yr != NULL && yr->year == 2025, "under its year's header", __FILE__, __LINE__);
		}
	}

	int32_t feb14_top = 0;
	df_expect_bool_eq(t, false, df_explore_timeline_top_of(&layout, df_explore_day(2025, 2, 14), &feb14_top),
	                  "a day folded away is not drawn", __FILE__, __LINE__);

	df_expect_size_eq(t, 3, layout.months.count, "the three months with items are drawn", __FILE__, __LINE__);
	for (size_t i = 0; i < layout.months.count; ++i)
	{
		const df_explore_timeline_span* span = (const df_explore_timeline_span*)df_array_at(&layout.months, i);
		const df_explore_month* month = (const df_explore_month*)df_array_at(&model->months, span->index);
		df_expect_i32_eq(t, (int32_t)(month->last_day - month->first_day + 1) * 3, span->bottom - span->top,
		                 "a month is as tall as its days", __FILE__, __LINE__);
	}

	uint32_t jan27_idx = UINT32_MAX;
	uint32_t feb10_idx = UINT32_MAX;
	const uint32_t jan27 = df_explore_day(2025, 1, 27);
	const uint32_t feb10 = df_explore_day(2025, 2, 10);
	for (size_t i = 0; i < model->weeks.count; ++i)
	{
		const df_explore_week* w = (const df_explore_week*)df_array_at(&model->weeks, i);
		if (w->first_day == jan27)
		{
			jan27_idx = (uint32_t)i;
		}
		if (w->first_day == feb10)
		{
			feb10_idx = (uint32_t)i;
		}
	}
	df_expect_bool_eq(t, true, jan27_idx != UINT32_MAX, "the week is in the model", __FILE__, __LINE__);
	const df_explore_timeline_span* drawn = NULL;
	const df_explore_timeline_span* feb_drawn = NULL;
	for (size_t i = 0; i < layout.weeks.count; ++i)
	{
		const df_explore_timeline_span* sp = (const df_explore_timeline_span*)df_array_at(&layout.weeks, i);
		if (sp->index == jan27_idx)
		{
			drawn = sp;
		}
		if (sp->index == feb10_idx)
		{
			feb_drawn = sp;
		}
	}
	df_expect_bool_eq(t, true, drawn != NULL, "and drawn", __FILE__, __LINE__);
	if (drawn != NULL)
	{
		df_expect_i32_eq(t, 5 * 3, drawn->bottom - drawn->top, "only as its five January days", __FILE__, __LINE__);
		const df_explore_timeline_span* at_pt = df_explore_timeline_span_at(&layout.weeks, drawn->top + 7);
		df_expect_bool_eq(t, true, at_pt != NULL && at_pt->index == drawn->index,
		                  "and what is under the pointer there is that week", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, feb_drawn == NULL, "a week wholly folded away is not drawn", __FILE__, __LINE__);

	const df_explore_timeline_row* last_row = (const df_explore_timeline_row*)df_array_last(&layout.rows);
	df_expect_i32_eq(t, last_row->bottom + metrics.bottom, layout.height, "the timeline ends after its last row",
	                 __FILE__, __LINE__);

	df_explore_timeline_layout_free(&layout);
	df_explore_model_release(model);
}

// A model Explore is handed is shown only once the timeline is laid out for it. Shown at once, one handed over
// while Explore was hidden was drawn, on showing, through the layout of the one before it.
static void should_show_an_explore_model_only_once_laid_out(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_explore_reset();
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});

	df_explore_request req;
	df_explore_request_init(&req);
	req.today = df_explore_day(2025, 3, 20);
	explore_add_sample(&req, df_explore_day(2025, 3, 10), df_cs("Australia"));
	const df_explore_model* first = df_build_explore_model(&req, NULL);
	df_explore_request_free(&req);

	df_explore_queue_model_for_tests(first);
	df_explore_layout_for_tests();
	df_expect_bool_eq(t, true, df_explore_current_model() == first, "laying out shows the model that arrived", __FILE__,
	                  __LINE__);

	df_explore_request req2;
	df_explore_request_init(&req2);
	req2.today = df_explore_day(2025, 3, 20);
	explore_add_sample(&req2, df_explore_day(2025, 3, 10), df_cs("Australia"));
	explore_add_sample(&req2, df_explore_day(2023, 6, 1), df_cs("Australia"));
	const df_explore_model* second = df_build_explore_model(&req2, NULL);
	df_explore_request_free(&req2);

	df_explore_queue_model_for_tests(second);
	df_expect_bool_eq(t, true, df_explore_current_model() == first, "one arriving later waits", __FILE__, __LINE__);
	/* Losing capture while turning must release the layout even without a button-up. */
	ui_view* view = df_view_explore_ops.view();
	ui_event pointer = {.type = UI_EV_POINTER,
	                    .id = view->def[1].id,
	                    .in.input = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = {200, 300}}};
	(void)df_view_explore_ops.fn(NULL, view, &pointer, NULL);
	df_explore_layout_for_tests();
	DD_EXPECT(t, df_explore_current_model() == first);
	pointer.in.input.kind = UI_IN_CAPTURE_LOST;
	(void)df_view_explore_ops.fn(NULL, view, &pointer, NULL);
	df_explore_layout_for_tests();
	df_expect_bool_eq(t, true, df_explore_current_model() == second, "until the timeline is laid out for it", __FILE__,
	                  __LINE__);

	df_explore_model_release(first);
	df_explore_model_release(second);
	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_test_fixture_destroy(fx);
}

static void should_show_one_close_action_in_each_history_view_toolbar(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	const df_bar_entry expected[] = {
		df_bar_cmd(DF_CMD_VIEW_MAXIMIZE),
		df_bar_cmd(DF_CMD_VIEW_RESTORE),
		df_bar_cmd(DF_CMD_VIEW_CLOSE),
	};

	const df_view_bars* explore_bars = df_view_explore_ops.bars(&fx->state);
	const df_view_bars* faces_bars = df_view_faces_ops.bars(&fx->state);

	df_expect_bool_eq(t, true, bar_has_entries(explore_bars->top, explore_bars->top_count, expected, 3),
	                  "Explore's Close stands without a separate Back", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, bar_has_entries(faces_bars->top, faces_bars->top_count, expected, 3),
	                  "Faces' Close stands without a separate Back", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

static void should_offer_person_review_in_the_faces_toolbar(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	const df_view_bars* bar = df_view_faces_ops.bars(&fx->state);
	const df_bar_entry expected_leading[] = {
		df_bar_ctrl(DF_BAR_CONTROL_FACE_FILTER),
		df_bar_ctrl(DF_BAR_CONTROL_FACE_SIZE),
	};
	df_expect_bool_eq(t, true, bar_has_entries(bar->bottom_leading, bar->bottom_leading_count, expected_leading, 2),
	                  "filter people and resize portraits without changing the review target", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  bar->bottom_count >= 3 && bar->bottom[bar->bottom_count - 3].command == DF_CMD_FACE_NAME &&
	                      bar->bottom[bar->bottom_count - 2].command == DF_CMD_FACE_REJECT &&
	                      bar->bottom[bar->bottom_count - 1].command == DF_CMD_FACE_CONFIRM,
	                  "naming and the two review decisions have priority over search", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// Explore stands where it was left: a new model - the collection changed while it was closed - finds its timeline at
// the same day, though every day has moved down it, and its globe faces where the sidebar's was last turned, whole.
static void should_keep_explore_where_it_was_left(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_explore_reset();
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});

	df_explore_request req;
	df_explore_request_init(&req);
	req.today = df_explore_day(2026, 1, 20);
	for (uint32_t day = df_explore_day(2022, 1, 1); day <= df_explore_day(2025, 12, 31); day += 3)
	{
		explore_add_sample(&req, day, df_cs("Australia"));
	}
	const df_explore_model* m1 = df_build_explore_model(&req, NULL);
	df_explore_model_arrived_for_tests(m1);
	df_explore_tick_model(&fx->state);

	const df_gps center = df_explore_globe_view();
	df_explore_step_globe_zoom(1);
	df_expect_bool_eq(t, true, df_explore_globe_zoom() > 1.0, "a zoom button magnifies the globe", __FILE__, __LINE__);
	df_expect_gps_eq(t, center, df_explore_globe_view(), "button zoom preserves globe facing", __FILE__, __LINE__);
	df_explore_step_globe_zoom(-1);
	df_expect_bool_eq(t, true, df_explore_globe_zoom() < 1.00001, "zoom out returns to the whole globe", __FILE__,
	                  __LINE__);

	df_explore_layout_for_tests();
	const ld_rect tb = df_explore_timeline_bounds_for_tests();
	df_explore_wheel_for_tests((ld_point){tb.left + 10, tb.top + 10}, 10.0f);
	const int32_t scrolled = df_explore_timeline_scroll();
	df_expect_bool_eq(t, true, scrolled > 0, "the timeline is scrolled back in time", __FILE__, __LINE__);

	const df_explore_timeline_layout* tl = df_explore_timeline();
	uint32_t day = 0;
	const bool has_day = df_explore_timeline_day_near(tl, scrolled + tl->year_height, &day);
	df_expect_bool_eq(t, true, has_day, "a day stands at the top", __FILE__, __LINE__);
	if (has_day)
	{
		int32_t top_before = 0;
		(void)df_explore_timeline_top_of(tl, day, &top_before);
		for (uint32_t added = df_explore_day(2026, 1, 1); added <= df_explore_day(2026, 1, 18); ++added)
		{
			explore_add_sample(&req, added, df_cs("Australia"));
		}
		const df_explore_model* m2 = df_build_explore_model(&req, NULL);
		df_explore_model_arrived_for_tests(m2);
		df_explore_tick_model(&fx->state);
		df_explore_layout_for_tests();
		const df_explore_timeline_layout* tl2 = df_explore_timeline();
		int32_t top_after = 0;
		const bool has_after = df_explore_timeline_top_of(tl2, day, &top_after);
		df_expect_bool_eq(t, true, has_after && top_after != top_before, "a newer month moves the day down", __FILE__,
		                  __LINE__);
		df_expect_i32_eq(t, top_before - scrolled, top_after - df_explore_timeline_scroll(),
		                 "and the timeline moves with it", __FILE__, __LINE__);
		df_explore_model_release(m2);
	}

	const df_gps sydney = {-33.9, 151.2};
	df_view_state_turn_globes(&fx->state, sydney);
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});
	df_expect_gps_eq(t, sydney, df_explore_globe_view(), "the globe faces where the sidebar's was turned", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 1.0, df_explore_globe_zoom(), "all of it in sight", __FILE__, __LINE__);

	df_explore_model_release(m1);
	df_explore_request_free(&req);
	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_test_fixture_destroy(fx);
}

// Show in Explore opens Explore at an item: its timeline at the week it was taken, marked in the middle of the view,
// and, where the item says where it was taken, its globe facing there, close.
static void should_show_an_item_in_explore(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_explore_reset();

	uint8_t dir_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string dir = df_test_files_folder(dd_slice_of(dir_buf, sizeof dir_buf));
	const dd_string path = path_combine(dir, df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));

	load_item_into_index(&fx->index, path);

	df_index_file file;
	memset(&file, 0, sizeof file);
	if (DD_EXPECT(t, df_index_state_find_item(&fx->index, path, &file)))
	{
		const int64_t taken = df_index_file_created(&file);
		df_expect_bool_eq(t, true, taken > 0, "the photo says when it was taken", __FILE__, __LINE__);
		if (taken > 0)
		{
			const uint32_t day = txt_date_to_days((txt_date){(uint64_t)taken});
			df_explore_request req;
			df_explore_request_init(&req);
			req.start_year = df_explore_date(day).year + 1;
			req.today = df_explore_day(req.start_year + DF_HISTORY_WINDOW_YEARS - 1, 12, 31);
			for (uint32_t d = day - 900; d <= day + 690; d += 2)
			{
				explore_add_sample(&req, d, df_cs("Australia"));
			}
			const df_explore_model* model = df_build_explore_model(&req, NULL);
			df_explore_request_free(&req);
			DD_EXPECT(t, model != NULL && model->tail_last_year == df_explore_date(day).year);
			df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});
			df_explore_model_arrived_for_tests(model);
			df_explore_tick_model(&fx->state);
			const ld_rect kb0 = df_explore_keyboard_bounds_for_tests();
			df_expect_bool_eq(t, true, kb0.right <= kb0.left || kb0.bottom <= kb0.top, "no week is marked at first",
			                  __FILE__, __LINE__);

			const df_explore_lens previous = df_explore_current_lens();
			df_explore_show_lens(&fx->state, DF_EXPLORE_LENS_CALENDAR);
			df_explore_show_item(&fx->state, path);
			df_explore_layout_for_tests();
			DD_EXPECT(t, df_explore_tail_unfolded());
			df_explore_tick_model(&fx->state);
			const ld_rect marked = df_explore_keyboard_bounds_for_tests();
			df_expect_bool_eq(t, true, marked.right > marked.left && marked.bottom > marked.top,
			                  "the week it was taken is marked", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, df_explore_timeline_scroll() > 0, "scrolled back to it", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, marked.top >= 0 && marked.bottom <= 800, "and in sight", __FILE__, __LINE__);

			if (DD_EXPECT(t, file.has_metadata && df_gps_is_valid(file.metadata.coordinate)))
			{
				DD_EXPECT(t, df_explore_current_lens() == DF_EXPLORE_LENS_PLACES);
				df_expect_gps_eq(t, file.metadata.coordinate, df_explore_globe_view(),
				                 "the globe faces where it was taken", __FILE__, __LINE__);
				df_expect_bool_eq(t, true, df_explore_globe_zoom() > 1.0, "close", __FILE__, __LINE__);
			}
			df_explore_show_lens(&fx->state, previous);
			df_explore_model_release(model);
		}
	}

	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_test_fixture_destroy(fx);
}

// What the pointer finds on Explore's timeline is what is drawn there: a trip's label where it hangs over its
// year's header, and the header held at the top while its year scrolls, all of it, even when the row at the very
// top is a shorter one of years with nothing in them. A week cut short by a month with nothing in it has its
// bubble beside the days it is drawn as.
static void should_show_explore_timeline_bubbles_before_turning_the_globe(dd_test* t)
{
	const bool help = df_setting()->show_help_tooltips;
	df_setting()->show_help_tooltips = true;

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		df_setting()->show_help_tooltips = help;
		return;
	}
	df_explore_reset();

	const df_gps start = {0.0, 0.0};
	df_view_state_turn_globes(&fx->state, start);
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});

	df_explore_request req;
	df_explore_request_init(&req);
	req.today = df_explore_day(2026, 1, 12);
	explore_add_sample(&req, req.today, df_cs("New Zealand"));
	((df_explore_sample*)df_array_last(&req.samples))->coordinate = (df_gps){-40.0, 175.0};
	((df_explore_sample*)df_array_last(&req.samples))->rank = 1;
	const dd_string year_picture = ((const df_explore_sample*)df_array_last(&req.samples))->path;
	const df_explore_model* model = df_build_explore_model(&req, NULL);
	df_explore_request_free(&req);

	df_explore_model_arrived_for_tests(model);
	df_explore_tick_model(&fx->state);
	(void)df_async_drain(100);

	const df_explore_timeline_row* year = df_explore_timeline_year_row(df_explore_timeline(), 2026);
	df_expect_bool_eq(t, true, year != NULL, "the year has a timeline header", __FILE__, __LINE__);
	if (year != NULL)
	{
		const ld_rect tb = df_explore_timeline_bounds_for_tests();
		const ld_point loc = {(tb.left + tb.right) / 2, tb.top + (year->top + year->bottom) / 2};
		df_expect_bool_eq(t, true, tb.right > tb.left, "the year is drawn", __FILE__, __LINE__);
		df_explore_hover_for_tests(loc);
		df_expect_bool_eq(t, true, df_explore_hovered_for_tests().kind == DF_EXPLORE_TARGET_YEAR,
		                  "the pointer is on the year", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_explore_has_tooltip_for_tests(), "the year has a preview", __FILE__, __LINE__);
		df_expect_text_eq(t, year_picture, df_explore_tooltip_picture_for_tests(), "the year shows its own picture",
		                  __FILE__, __LINE__);
		df_expect_gps_eq(t, start, df_explore_globe_view(), "the preview does not wait for a turn", __FILE__, __LINE__);
		df_expect_gps_eq(t, start, df_explore_globe_view(), "building the preview does not turn the globe", __FILE__,
		                 __LINE__);
		df_explore_tick_hover_turn_for_tests(499);
		df_expect_gps_eq(t, start, df_explore_globe_view(), "the pointer has not rested for long enough", __FILE__,
		                 __LINE__);
		df_explore_tick_hover_turn_for_tests(500);
		df_expect_bool_eq(t, false, df_gps_equal(df_explore_globe_view(), start),
		                  "a deliberate hover turns to the year's places", __FILE__, __LINE__);
	}

	df_explore_model_release(model);
	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_setting()->show_help_tooltips = help;
	df_test_fixture_destroy(fx);
}

static void should_point_explore_at_what_its_timeline_draws(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_explore_reset();
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});

	df_explore_request req;
	df_explore_request_init(&req);
	req.today = df_explore_day(2026, 1, 10);
	for (uint32_t day = df_explore_day(2025, 1, 1); day <= df_explore_day(2025, 12, 20); day += 2)
	{
		if (df_explore_date(day).month != 11)
		{
			explore_add_sample(&req, day, df_cs("Australia"));
		}
	}
	for (uint32_t day = df_explore_day(2025, 12, 29); day <= df_explore_day(2025, 12, 31); ++day)
	{
		explore_add_sample(&req, day, df_cs("Croatia"));
		explore_add_sample(&req, day, df_cs("Croatia"));
	}

	const df_explore_model* model = df_build_explore_model(&req, NULL);
	df_explore_request_free(&req);
	if (!DD_EXPECT(t, model != NULL))
	{
		df_view_explore_ops.deactivate(&fx->state);
		df_explore_reset();
		df_test_fixture_destroy(fx);
		return;
	}

	df_explore_model_arrived_for_tests(model);
	df_explore_tick_model(&fx->state);
	df_explore_layout_for_tests();
	df_expect_size_eq(t, 1, model->trips.count, "the days in Croatia are a trip", __FILE__, __LINE__);

	const df_explore_timeline_layout* layout = df_explore_timeline();
	if (DD_EXPECT(t, layout->rows.count > 0))
	{
		const df_explore_timeline_row* first = (const df_explore_timeline_row*)df_array_at(&layout->rows, 0);
		df_expect_bool_eq(t, true, first->kind == DF_EXPLORE_ROW_EMPTY_YEARS,
		                  "a year with nothing in it heads the timeline", __FILE__, __LINE__);
	}
	const df_explore_timeline_row* header = df_explore_timeline_year_row(layout, 2025);
	df_expect_bool_eq(t, true, header != NULL, "2025 has a header", __FILE__, __LINE__);
	if (header != NULL)
	{
		const ld_rect tb = df_explore_timeline_bounds_for_tests();
		int32_t year_top = -1;
		int32_t year_bottom = -1;
		for (int32_t y = tb.top; y < tb.bottom; y += 2)
		{
			const df_explore_target tg = df_explore_target_at_for_tests((ld_point){tb.left + 20, y});
			if (tg.kind == DF_EXPLORE_TARGET_YEAR || tg.kind == DF_EXPLORE_TARGET_YEAR_PLACE)
			{
				if (year_top < 0)
				{
					year_top = y;
				}
				year_bottom = y;
			}
			else if (year_top >= 0)
			{
				break;
			}
		}
		const int32_t content_top = year_top - header->top;
		df_expect_bool_eq(t, true, year_top >= 0 && year_bottom > year_top, "the year's label is drawn", __FILE__,
		                  __LINE__);

		bool trip_over_header = false;
		for (int32_t x = tb.left; x < tb.right; x += 4)
		{
			if (df_explore_target_at_for_tests((ld_point){x, year_bottom}).kind == DF_EXPLORE_TARGET_TRIP)
			{
				trip_over_header = true;
			}
		}
		df_expect_bool_eq(t, true, trip_over_header, "the trip's label answers where it hangs over the header",
		                  __FILE__, __LINE__);

		uint32_t week_idx = UINT32_MAX;
		const uint32_t oct27 = df_explore_day(2025, 10, 27);
		for (size_t i = 0; i < model->weeks.count; ++i)
		{
			const df_explore_week* w = (const df_explore_week*)df_array_at(&model->weeks, i);
			if (w->first_day == oct27)
			{
				week_idx = (uint32_t)i;
				break;
			}
		}
		const df_explore_timeline_span* drawn = NULL;
		for (size_t i = 0; i < layout->weeks.count; ++i)
		{
			const df_explore_timeline_span* sp = (const df_explore_timeline_span*)df_array_at(&layout->weeks, i);
			if (sp->index == week_idx)
			{
				drawn = sp;
				break;
			}
		}
		df_expect_bool_eq(t, true, drawn != NULL, "the week is drawn", __FILE__, __LINE__);
		if (drawn != NULL)
		{
			df_expect_i32_eq(t, 5 * layout->day_height, drawn->bottom - drawn->top, "as its October days", __FILE__,
			                 __LINE__);
			bool found_week = false;
			ld_point week_pt = {0, 0};
			for (int32_t x = tb.left; x < tb.right && !found_week; x += 4)
			{
				const ld_point pt = {x, content_top + drawn->top + 4};
				const df_explore_target tg = df_explore_target_at_for_tests(pt);
				if (tg.kind == DF_EXPLORE_TARGET_WEEK && tg.index == week_idx)
				{
					found_week = true;
					week_pt = pt;
				}
			}
			df_expect_bool_eq(t, true, found_week, "the pointer finds the week", __FILE__, __LINE__);
			if (found_week)
			{
				df_explore_hover_for_tests(week_pt);
				df_expect_bool_eq(t, true, df_explore_has_tooltip_for_tests(), "the week has a bubble", __FILE__,
				                  __LINE__);
			}
		}

		df_explore_wheel_for_tests((ld_point){tb.left + 10, tb.top + 10}, 12.0f);
		df_expect_bool_eq(t, true, df_explore_timeline_scroll() > 0,
		                  "scrolling over the introduction moves it with the dates", __FILE__, __LINE__);
		df_explore_wheel_for_tests((ld_point){tb.left + 10, tb.top + 10}, 200.0f);
		bool found_year = false;
		for (int32_t x = tb.left; x < tb.right; x += 4)
		{
			const df_explore_target tg = df_explore_target_at_for_tests(
				(ld_point){x, tb.top + layout->year_height - 4});
			if (tg.kind == DF_EXPLORE_TARGET_YEAR)
			{
				found_year = true;
			}
		}
		df_expect_bool_eq(t, true, found_year, "for its year", __FILE__, __LINE__);
		df_explore_wheel_for_tests((ld_point){tb.left + 10, tb.top + 10}, -(float)df_explore_timeline_scroll());
		df_expect_i32_eq(t, 0, df_explore_timeline_scroll(), "returning to the top reveals the introduction again",
		                 __FILE__, __LINE__);
	}

	df_explore_model_release(model);
	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_test_fixture_destroy(fx);
}

// The older years, before those the collection lives in, fold into one row at the foot of the timeline, which says what
// they hold and lists them when clicked. Its chevron unfolds them - on the calendar too - and the keyboard and an agent
// session reach both by name.
static void should_fold_the_older_years_on_explore_s_timeline(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_explore_reset();
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});

	df_explore_request req;
	df_explore_request_init(&req);
	req.today = df_explore_day(2025, 12, 31);
	for (uint32_t day = df_explore_day(2016, 1, 3); day <= df_explore_day(2025, 12, 20); day += 4)
	{
		explore_add_sample(&req, day, df_cs("Australia"));
	}
	explore_add_sample(&req, df_explore_day(1990, 1, 1), df_cs("Australia"));
	explore_add_sample(&req, df_explore_day(1990, 1, 1), df_cs("Australia"));

	const df_explore_model* model = df_build_explore_model(&req, NULL);
	df_explore_request_free(&req);
	if (!DD_EXPECT(t, model != NULL))
	{
		df_view_explore_ops.deactivate(&fx->state);
		df_explore_reset();
		df_test_fixture_destroy(fx);
		return;
	}

	df_explore_model_arrived_for_tests(model);
	df_explore_tick_model(&fx->state);
	df_explore_layout_for_tests();

	df_expect_bool_eq(t, true, df_explore_model_has_tail(model) && df_explore_counts_total(&model->tail) == 2u,
	                  "the older years hold two items", __FILE__, __LINE__);
	const df_explore_timeline_row* tail = df_explore_timeline_tail_row(df_explore_timeline());
	df_expect_bool_eq(t, true, tail != NULL, "they fold into one row at the foot", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_explore_timeline_year_row(df_explore_timeline(), 1990) == NULL,
	                  "and none of their years is laid out", __FILE__, __LINE__);

	const df_search tail_search = df_explore_tail_search(model);
	df_expect_bool_eq(t, true, !df_search_is_empty(&tail_search), "tail search is formed", __FILE__, __LINE__);

	if (tail != NULL)
	{
		const ld_rect tb = df_explore_timeline_bounds_for_tests();
		df_explore_wheel_for_tests((ld_point){tb.right - 10, (tb.top + tb.bottom) / 2}, 1000000.0f);
		const int32_t y = tb.top + (tail->top + tail->bottom) / 2 - df_explore_timeline_scroll();
		ld_point toggle_at = {0, 0};
		ld_point row_at = {0, 0};
		bool found_toggle = false;
		bool found_row = false;
		for (int32_t x = tb.left; x < tb.right; x += 2)
		{
			const df_explore_target target = df_explore_target_at_for_tests((ld_point){x, y});
			if (!found_toggle && target.kind == DF_EXPLORE_TARGET_TAIL_TOGGLE)
			{
				toggle_at = (ld_point){x, y};
				found_toggle = true;
			}
			if (!found_row && target.kind == DF_EXPLORE_TARGET_TAIL)
			{
				row_at = (ld_point){x, y};
				found_row = true;
			}
		}
		df_expect_bool_eq(t, true, found_toggle && found_row, "the pointer finds the chevron and the row", __FILE__,
		                  __LINE__);

		uint8_t name_buf[128];
		const dd_string toggle_name = df_explore_link_name_for_tests(
			(df_explore_target){.kind = DF_EXPLORE_TARGET_TAIL_TOGGLE}, dd_slice_of(name_buf, sizeof name_buf));
		df_expect_text_eq(t, df_tt(DF_T_EXPLORE_SHOW_YEARS), toggle_name, "and the chevron, named for what it does",
		                  __FILE__, __LINE__);
		const ld_rect tail_bounds = df_explore_link_bounds_for_tests(
			(df_explore_target){.kind = DF_EXPLORE_TARGET_TAIL});
		df_expect_bool_eq(t, true, tail_bounds.right > tail_bounds.left && tail_bounds.bottom > tail_bounds.top,
		                  "the keyboard reaches the row", __FILE__, __LINE__);
		DD_EXPECT(t, df_view_explore_ops.key_down(&fx->state, UI_KEY_TAB, 0));
		DD_EXPECT(t, df_view_explore_ops.key_down(&fx->state, UI_KEY_END, 0));
		DD_EXPECT(t, df_view_explore_ops.key_down(&fx->state, UI_KEY_LEFT, 0));
		DD_EXPECT(t, df_view_explore_ops.key_down(&fx->state, UI_KEY_SPACE, 0));
		DD_EXPECT(t, df_explore_tail_unfolded());
		DD_EXPECT(t, df_view_explore_ops.key_down(&fx->state, UI_KEY_ENTER, 0));
		DD_EXPECT(t, !df_explore_tail_unfolded());
		(void)df_view_explore_ops.key_down(&fx->state, UI_KEY_TAB, UI_MOD_SHIFT);

		if (found_row)
		{
			df_explore_click_for_tests(&fx->state, row_at);
			df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &tail_search),
			                  "clicking the row lists the older years", __FILE__, __LINE__);
		}

		if (found_toggle)
		{
			df_explore_click_for_tests(&fx->state, toggle_at);
		}
		else
		{
			df_explore_unfold_tail(&fx->state, true);
		}
		df_explore_layout_for_tests();
		df_expect_bool_eq(t, true, df_explore_tail_unfolded(), "the chevron unfolds them", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_explore_timeline_year_row(df_explore_timeline(), 1990) != NULL,
		                  "and their years are laid out as any other's", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1990, df_explore_calendar_first_year(), "the calendar shows them too", __FILE__, __LINE__);
		const dd_string fold_name = df_explore_link_name_for_tests(
			(df_explore_target){.kind = DF_EXPLORE_TARGET_TAIL_TOGGLE}, dd_slice_of(name_buf, sizeof name_buf));
		df_expect_text_eq(t, df_tt(DF_T_EXPLORE_FOLD_YEARS), fold_name, "and the chevron folds them again", __FILE__,
		                  __LINE__);
	}

	df_explore_model_release(model);
	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_test_fixture_destroy(fx);
}

// A trip's label ends in an ellipsis where its name is too long for it, rather than being cut.
static void should_end_explore_trip_labels_in_an_ellipsis(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_explore_reset();
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});

	df_explore_request req;
	df_explore_request_init(&req);
	req.today = df_explore_day(2026, 1, 10);
	for (uint32_t day = df_explore_day(2025, 1, 1); day <= df_explore_day(2025, 12, 20); day += 2)
	{
		if (df_explore_date(day).month != 8)
		{
			explore_add_sample(&req, day, df_cs("Australia"));
		}
	}
	const dd_string name = df_cs("Saint Vincent and the Grenadines");
	for (uint32_t day = df_explore_day(2025, 8, 3); day <= df_explore_day(2025, 8, 9); ++day)
	{
		explore_add_sample(&req, day, name);
		explore_add_sample(&req, day, name);
	}

	const df_explore_model* model = df_build_explore_model(&req, NULL);
	df_explore_request_free(&req);
	if (DD_EXPECT(t, model != NULL))
	{
		df_explore_model_arrived_for_tests(model);
		df_explore_tick_model(&fx->state);
		df_explore_layout_for_tests();

		df_expect_size_eq(t, 1, model->trips.count, "the week away is a trip", __FILE__, __LINE__);
		if (model->trips.count == 1)
		{
			bool found_trip = false;
			for (int32_t y = 0; y < 800 && !found_trip; y += 2)
			{
				for (int32_t x = 500; x < 1000 && !found_trip; x += 2)
				{
					if (df_explore_target_at_for_tests((ld_point){x, y}).kind == DF_EXPLORE_TARGET_TRIP)
					{
						found_trip = true;
					}
				}
			}
			df_expect_bool_eq(t, true, found_trip, "the pointer finds the trip's label", __FILE__, __LINE__);

			uint8_t link_buf[128];
			const dd_string link_name =
				df_explore_link_name_for_tests((df_explore_target){.kind = DF_EXPLORE_TARGET_TRIP, .index = 0},
			                                   dd_slice_of(link_buf, sizeof link_buf));
			df_expect_text_eq(t, name, link_name, "and its link is named whole", __FILE__, __LINE__);
		}
		df_explore_model_release(model);
	}

	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_test_fixture_destroy(fx);
}

// The rail is a minimap of the timeline, as Items' scroll bar is of its list: the timeline drawn small at one scale, and
// each year named where it starts. The names stand still as the timeline scrolls under the rail's window.
static void should_map_explore_s_timeline_on_its_rail(dd_test* t)
{
	struct
	{
		uint8_t arena_buf[65536];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_explore_reset();
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});

	df_explore_request req;
	df_explore_request_init(&req);
	req.today = df_explore_day(2025, 12, 31);
	for (uint32_t day = df_explore_day(2006, 1, 2); day <= df_explore_day(2025, 12, 30); day += 3)
	{
		explore_add_sample(&req, day, df_cs("Australia"));
	}
	const df_explore_model* model = df_build_explore_model(&req, NULL);
	df_explore_request_free(&req);
	if (DD_EXPECT(t, model != NULL))
	{
		df_explore_model_arrived_for_tests(model);
		df_explore_tick_model(&fx->state);
		df_explore_layout_for_tests();

		draw_text_host thost;
		draw_text_cache* tc = create_test_text_cache(t, &thost);
		if (tc != NULL)
		{
			dd_arena arena;
			dd_arena_init_growable_over(&arena,
			                            dd_slice_of(fixture_scratch->arena_buf, sizeof fixture_scratch->arena_buf),
			                            df_alloc(), 65536);
			draw_list dlist;
			memset(&dlist, 0, sizeof dlist);
			draw_recorder rec = draw_list_begin(&dlist, &arena);
			ui_paint_event pe;
			memset(&pe, 0, sizeof pe);
			pe.rec = &rec;
			pe.text = tc;
			pe.scratch = &arena;
			pe.scale = 1.0f;
			pe.pixels = (ld_rect){0, 0, 1000, 800};
			df_explore_paint_minimap_for_tests(&pe);
			(void)draw_list_end(&rec);

			const draw_cmd_view cmds = draw_list_commands(&dlist);
			size_t fill_rects = 0;
			int32_t text_ys[32];
			size_t text_y_count = 0;
			for (size_t i = 0; i < cmds.len; ++i)
			{
				if (cmds.p[i].op == DRAW_OP_FILL_RECT)
				{
					++fill_rects;
				}
				else if (cmds.p[i].op == DRAW_OP_TEXT && text_y_count < 32)
				{
					text_ys[text_y_count++] = cmds.p[i].p.text.origin.y;
				}
			}
			const df_explore_timeline_layout* layout = df_explore_timeline();
			df_expect_bool_eq(t, true, fill_rects > 1, "the rail is a minimap of the timeline", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, fill_rects > 10, "its days drawn small on it", __FILE__, __LINE__);
			df_expect_bool_eq(t, true,
			                  text_y_count >= 3 && df_explore_timeline_year_row(layout, 2025) != NULL &&
			                      df_explore_timeline_year_row(layout, 2015) != NULL &&
			                      df_explore_timeline_year_row(layout, 2006) != NULL,
			                  "each year is named where it starts", __FILE__, __LINE__);

			const ld_rect tb = df_explore_timeline_bounds_for_tests();
			df_explore_wheel_for_tests((ld_point){tb.left + 10, tb.top + 10}, 10.0f);
			df_expect_bool_eq(t, true, df_explore_timeline_scroll() > 0, "the timeline scrolls", __FILE__, __LINE__);

			memset(&dlist, 0, sizeof dlist);
			rec = draw_list_begin(&dlist, &arena);
			pe.rec = &rec;
			df_explore_paint_minimap_for_tests(&pe);
			(void)draw_list_end(&rec);
			const draw_cmd_view cmds2 = draw_list_commands(&dlist);
			size_t text_y2_count = 0;
			bool same_ys = true;
			for (size_t i = 0; i < cmds2.len; ++i)
			{
				if (cmds2.p[i].op == DRAW_OP_TEXT)
				{
					if (text_y2_count >= text_y_count || cmds2.p[i].p.text.origin.y != text_ys[text_y2_count])
					{
						same_ys = false;
						break;
					}
					++text_y2_count;
				}
			}
			df_expect_bool_eq(t, true, same_ys && text_y2_count == text_y_count,
			                  "and the years named on the rail stay where they are", __FILE__, __LINE__);
			dd_arena_free(&arena);
			draw_text_cache_destroy(tc, df_alloc());
		}
		df_explore_model_release(model);
	}

	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Explore's calendar, a lens in place of the globe: a row for each year shown and a column for each date. Pointing at a
// day or a date previews it, clicking lists it, the keyboard steps through the days, and the dates that come back are
// named for an agent session. Explore opens on the lens last chosen.
static void should_open_the_days_and_dates_of_explore_s_calendar(dd_test* t)
{
	const bool chosen = df_setting()->explore.calendar;
	df_setting()->explore.calendar = false;

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		df_setting()->explore.calendar = chosen;
		return;
	}
	df_explore_reset();
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});

	df_explore_request req;
	df_explore_request_init(&req);
	req.today = df_explore_day(2025, 12, 1);
	for (int32_t year = 2016; year <= 2025; ++year)
	{
		explore_add_sample(&req, df_explore_day(year, 8, 26), df_cs("Australia"));
		df_explore_sample* sample = df_array_last(&req.samples);
		sample->rank = year == 2021 ? 2 : 1;
		if (year == 2020 || year == 2021)
		{
			sample->path = df_intern(df_cs(year == 2020 ? "day.jpg" : "date.jpg"));
		}
		explore_add_sample(&req, df_explore_day(year, 3, 1 + year % 7), df_cs("Australia"));
		if (year < 2025)
		{
			explore_add_sample(&req, df_explore_day(year, 12, 24), df_cs("Australia"));
		}
	}
	const df_explore_model* model = df_build_explore_model(&req, NULL);
	df_explore_request_free(&req);
	if (!DD_EXPECT(t, model != NULL))
	{
		df_view_explore_ops.deactivate(&fx->state);
		df_explore_reset();
		df_setting()->explore.calendar = chosen;
		df_test_fixture_destroy(fx);
		return;
	}

	df_explore_model_arrived_for_tests(model);
	df_explore_tick_model(&fx->state);
	df_explore_layout_for_tests();

	df_expect_bool_eq(t, true, df_explore_current_lens() == DF_EXPLORE_LENS_PLACES, "Explore opens on Places", __FILE__,
	                  __LINE__);
	DD_EXPECT(t, df_explore_calendar_layouts_for_tests() == 0);
	df_explore_show_lens(&fx->state, DF_EXPLORE_LENS_CALENDAR);
	df_expect_bool_eq(t, true, df_setting()->explore.calendar, "the lens chosen is remembered", __FILE__, __LINE__);
	df_explore_layout_for_tests();

	df_expect_i32_eq(t, 2016, df_explore_calendar_first_year(), "a row for each year shown", __FILE__, __LINE__);
	df_explore_layout_for_tests();
	DD_EXPECT(t, df_explore_calendar_layouts_for_tests() == 1);
	const ui_event theme = {.type = UI_EV_THEME};
	(void)df_view_explore_ops.fn(NULL, df_view_explore_ops.view(), &theme, NULL);
	df_explore_layout_for_tests();
	DD_EXPECT(t, df_explore_calendar_layouts_for_tests() == 2);
	const int32_t column = df_explore_column_of(8, 26);
	const df_array* cols = df_explore_calendar_columns_now();
	if (DD_EXPECT(t, cols != NULL && (size_t)column < cols->count))
	{
		const df_explore_column* col = (const df_explore_column*)df_array_at(cols, (size_t)column);
		df_expect_bool_eq(t, true, df_explore_column_comes_back(col), "26 August comes back", __FILE__, __LINE__);
	}

	const uint32_t day = df_explore_day(2020, 8, 26);
	const df_search day_search = df_explore_days_search(day, day);
	const df_search col_search = df_explore_column_search(column);
	df_expect_bool_eq(t, true, !df_search_is_empty(&day_search) && !df_search_is_empty(&col_search),
	                  "day and column searches are valid", __FILE__, __LINE__);

	const ld_rect cell = df_explore_calendar_day_bounds(day);
	df_expect_bool_eq(t, false, cell.right <= cell.left || cell.bottom <= cell.top, "the day is drawn", __FILE__,
	                  __LINE__);
	if (cell.right > cell.left && cell.bottom > cell.top)
	{
		const ld_point cell_c = {(cell.left + cell.right) / 2, (cell.top + cell.bottom) / 2};
		df_explore_hover_for_tests(cell_c);
		df_expect_bool_eq(t, true,
		                  df_explore_target_eq(df_explore_hovered_for_tests(),
		                                       (df_explore_target){DF_EXPLORE_TARGET_CALENDAR_DAY, day, 0}),
		                  "the pointer finds the day", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_explore_has_tooltip_for_tests(), "and previews it", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("day.jpg"), df_explore_tooltip_picture_for_tests(),
		                  "a day cannot borrow a better-rated picture from another year", __FILE__, __LINE__);
		df_explore_click_for_tests(&fx->state, cell_c);
		df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &day_search), "clicking a day lists it", __FILE__,
		                  __LINE__);
	}

	const ld_rect date_b = df_explore_calendar_column_bounds(column);
	const ld_point over_date = {date_b.left, date_b.top + 4};
	df_explore_hover_for_tests(over_date);
	df_expect_bool_eq(t, true,
	                  df_explore_target_eq(df_explore_hovered_for_tests(),
	                                       (df_explore_target){DF_EXPLORE_TARGET_CALENDAR_COLUMN, (uint32_t)column, 0}),
	                  "over the days, the pointer finds the date", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("date.jpg"), df_explore_tooltip_picture_for_tests(),
	                  "the date can use the best picture across years", __FILE__, __LINE__);
	df_explore_click_for_tests(&fx->state, over_date);
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &col_search), "clicking a date lists it in every year",
	                  __FILE__, __LINE__);

	const ld_rect leap_day = df_explore_calendar_day_bounds(df_explore_day(2024, 2, 29));
	const ld_rect common_row = df_explore_calendar_day_bounds(df_explore_day(2023, 2, 28));
	df_explore_hover_for_tests((ld_point){leap_day.left + 1, (common_row.top + common_row.bottom) / 2});
	df_expect_bool_eq(t, true, df_explore_target_is_none(df_explore_hovered_for_tests()),
	                  "a common year has no 29 February", __FILE__, __LINE__);

	const ld_rect christmas = df_explore_calendar_day_bounds(df_explore_day(2024, 12, 24));
	const ld_rect this_year = df_explore_calendar_day_bounds(df_explore_day(2025, 11, 1));
	df_explore_hover_for_tests((ld_point){christmas.left + 1, (this_year.top + this_year.bottom) / 2});
	df_expect_bool_eq(t, true, df_explore_target_is_none(df_explore_hovered_for_tests()), "nor is a day still to come",
	                  __FILE__, __LINE__);

	uint8_t name_buf[DF_LINE_CAP];
	const dd_string col_name = df_explore_link_name_for_tests((df_explore_target){DF_EXPLORE_TARGET_CALENDAR_COLUMN,
	                                                                              (uint32_t)column, 0},
	                                                          dd_slice_of(name_buf, sizeof name_buf));
	df_expect_bool_eq(t, true, col_name.len > 0, "a date that comes back is a part of its own", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_str_starts(col_name, df_cs("26 ")), "named by its date", __FILE__, __LINE__);

	const int32_t eve = df_explore_column_of(12, 24);
	if (cols != NULL && (size_t)eve < cols->count)
	{
		const df_explore_column* eve_col = (const df_explore_column*)df_array_at(cols, (size_t)eve);
		df_expect_bool_eq(t, true, df_explore_column_comes_back(eve_col), "Christmas Eve comes back", __FILE__,
		                  __LINE__);
	}
	const dd_string occ_name = df_occasion_display_name(DF_OCCASION_CHRISTMAS_EVE, df_cs(df_setting()->language));
	const dd_string eve_name = df_explore_link_name_for_tests((df_explore_target){DF_EXPLORE_TARGET_CALENDAR_COLUMN,
	                                                                              (uint32_t)eve, 0},
	                                                          dd_slice_of(name_buf, sizeof name_buf));
	df_expect_bool_eq(t, true, occ_name.len > 0 && txt_contains(eve_name, occ_name),
	                  "and a public occasion is named as one", __FILE__, __LINE__);

	const df_view_bars* bars = df_view_explore_ops.bars(&fx->state);
	bool has_cal_cmd = false;
	for (uint32_t i = 0; i < bars->bottom_leading_count; ++i)
	{
		if (bars->bottom_leading[i].command == DF_CMD_EXPLORE_CALENDAR)
		{
			has_cal_cmd = true;
		}
	}
	df_expect_bool_eq(t, true, has_cal_cmd, "the status bar offers the calendar", __FILE__, __LINE__);

	df_explore_model_release(model);
	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_setting()->explore.calendar = chosen;
	df_test_fixture_destroy(fx);
}

// docs/product.md#explore: a person's years - Explore scoped to someone named in Faces - show their name, a face for
// each year with their items and the people most often with them in place of the globe, and offer neither lens. Each
// part opens its search narrowed to them, a year's face `person:"Anna"! original:2024`; Back returns to Faces and comes
// back to them, even after Explore was opened on the whole collection, as it is any other way; and where nothing names
// someone, the timeline says where names come from.
static void should_show_a_persons_years_in_explore(dd_test* t)
{
	struct
	{
		df_search yr2024;
		df_search scoped_yr;
		df_search comp_search;
		df_search days_s;
		df_search wk_s;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_explore_reset();

	df_index_state_cache_load_complete(&fx->index);
	df_index_state_index_folders(&fx->index, &df_test_cancel, df_test_cancel_gen, false);
	df_index_state_scan_uncached(&fx->index, &df_test_cancel, df_test_cancel_gen);

	df_view_state_open_in_history(&fx->state, DF_VIEW_TYPE_FACES, NULL);
	df_explore_open_person(&fx->state, df_cs("Anna"));
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});
	df_expect_text_eq(t, df_cs("Anna"), df_explore_person(), "Explore is scoped to her", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_contains(df_view_explore_ops.title(&fx->state), df_cs("Anna")), "and says so",
	                  __FILE__, __LINE__);
	df_expect_u32_eq(t, 0, df_view_explore_ops.bars(&fx->state)->bottom_leading_count,
	                 "offering neither lens nor the globe's zoom", __FILE__, __LINE__);

	df_explore_request req;
	df_explore_request_init(&req);
	req.today = df_explore_day(2025, 12, 31);
	req.person = df_intern(df_cs("Anna"));
	for (uint32_t day = df_explore_day(2024, 1, 3); day <= df_explore_day(2025, 11, 30); day += 9)
	{
		explore_add_sample(&req, day, df_cs("Australia"));
		explore_add_sample(&req, day + 1, df_cs("Australia"));
		((df_explore_sample*)df_array_last(&req.samples))->scope = DF_EXPLORE_SCOPE_OTHER;
	}
	explore_add_sample(&req, df_explore_day(2023, 6, 6), df_cs("Australia"));
	((df_explore_sample*)df_array_last(&req.samples))->scope = DF_EXPLORE_SCOPE_SUGGESTED;
	explore_add_sample(&req, req.today, df_cs("Australia"));
	((df_explore_sample*)df_array_last(&req.samples))->scope = DF_EXPLORE_SCOPE_SUGGESTED;
	for (size_t i = 0; i < req.samples.count; ++i)
	{
		((df_explore_sample*)df_array_at(&req.samples, i))->rank = 1;
	}
	df_explore_face* face = (df_explore_face*)df_array_push(&req.faces);
	if (face != NULL)
	{
		face->year = 2024;
		face->path = ((const df_explore_sample*)df_array_at(&req.samples, 0))->path;
		face->area = (df_rectd){0.3, 0.2, 0.2, 0.25};
	}
	df_explore_companion* comp = (df_explore_companion*)df_array_push(&req.companions);
	if (comp != NULL)
	{
		df_explore_companion_init(comp);
		comp->name = df_intern(df_cs("Jan"));
		comp->items = 4;
		uint32_t* d0 = (uint32_t*)df_array_push(&comp->days);
		uint32_t* d1 = (uint32_t*)df_array_push(&comp->days);
		if (d0 != NULL)
		{
			*d0 = df_explore_day(2024, 1, 3);
		}
		if (d1 != NULL)
		{
			*d1 = df_explore_day(2025, 2, 1);
		}
	}
	req.suggested_faces = 7;

	const df_explore_model* model = df_build_explore_model(&req, NULL);
	df_explore_request_free(&req);
	if (!DD_EXPECT(t, model != NULL))
	{
		df_view_explore_ops.deactivate(&fx->state);
		df_explore_reset();
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_explore_model_arrived_for_tests(model);
	df_explore_tick_model(&fx->state);
	df_expect_size_eq(t, 2, model->faces.count, "a face for each year with her items, none for one only suggested",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Anna"), df_explore_person(), "her name heads the left half", __FILE__, __LINE__);

	const ld_rect rev = df_explore_link_bounds_for_tests((df_explore_target){DF_EXPLORE_TARGET_PERSON_REVIEW, 0, 0});
	const ld_rect y2025 = df_explore_link_bounds_for_tests((df_explore_target){DF_EXPLORE_TARGET_PERSON_YEAR, 2025, 0});
	const ld_rect y2024 = df_explore_link_bounds_for_tests((df_explore_target){DF_EXPLORE_TARGET_PERSON_YEAR, 2024, 0});
	const ld_rect y2023 = df_explore_link_bounds_for_tests((df_explore_target){DF_EXPLORE_TARGET_PERSON_YEAR, 2023, 0});
	const ld_rect comp0 = df_explore_link_bounds_for_tests((df_explore_target){DF_EXPLORE_TARGET_COMPANION, 0, 0});
	df_expect_bool_eq(t, true, comp0.right > comp0.left, "over the people most often with her", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, rev.right > rev.left, "the faces suggested as her are a part", __FILE__, __LINE__);
	uint8_t nbuf[128];
	char exp_rev[128];
	df_format_plural(DF_P_EXPLORE_REVIEW_SUGGESTED_FMT, 7, 0, dd_slice_of((uint8_t*)exp_rev, sizeof exp_rev));
	df_expect_text_eq(t, df_cs(exp_rev),
	                  df_explore_link_name_for_tests((df_explore_target){DF_EXPLORE_TARGET_PERSON_REVIEW, 0, 0},
	                                                 dd_slice_of(nbuf, sizeof nbuf)),
	                  "named for what it does", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, y2025.right > y2025.left && y2024.right > y2024.left, "so is each year's face", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, y2023.right <= y2023.left, "but for a year she is only suggested in", __FILE__,
	                  __LINE__);
	const dd_string comp_name = df_explore_link_name_for_tests((df_explore_target){DF_EXPLORE_TARGET_COMPANION, 0, 0},
	                                                           dd_slice_of(nbuf, sizeof nbuf));
	df_expect_bool_eq(t, true, txt_str_starts(comp_name, df_cs("Jan")), "and someone most often with her, by name",
	                  __FILE__, __LINE__);

	const ld_point face_pt = {(y2024.left + y2024.right) / 2, (y2024.top + y2024.bottom) / 2};
	df_explore_hover_for_tests(face_pt);
	df_expect_bool_eq(t, true,
	                  df_explore_target_eq(df_explore_hovered_for_tests(),
	                                       (df_explore_target){DF_EXPLORE_TARGET_PERSON_YEAR, 2024, 0}),
	                  "the pointer finds a year's face", __FILE__, __LINE__);
	df_explore_click_for_tests(&fx->state, face_pt);
	fixture_scratch->yr2024 = df_explore_year_search(2024);
	fixture_scratch->scoped_yr = df_explore_scoped_search(df_cs("Anna"), &fixture_scratch->yr2024);
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &fixture_scratch->scoped_yr),
	                  "and opens it: person:\"Anna\"! original:2024", __FILE__, __LINE__);

	df_view_state_browse_back(&fx->state);
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});
	df_expect_bool_eq(t, true,
	                  fx->state.view_mode == DF_VIEW_TYPE_EXPLORE && dd_string_eq(df_explore_person(), df_cs("Anna")),
	                  "Back from her year comes to her years", __FILE__, __LINE__);
	df_view_state_browse_back(&fx->state);
	df_expect_bool_eq(t, true, fx->state.view_mode == DF_VIEW_TYPE_FACES, "and Back from them to Faces", __FILE__,
	                  __LINE__);
	df_view_state_browse_forward(&fx->state);
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});
	df_expect_text_eq(t, df_cs("Anna"), df_explore_person(), "Forward returns to her years", __FILE__, __LINE__);

	const ld_point comp_pt = {(comp0.left + comp0.right) / 2, (comp0.top + comp0.bottom) / 2};
	df_explore_click_for_tests(&fx->state, comp_pt);
	fixture_scratch->comp_search = df_explore_companion_search(df_cs("Anna"), (const df_explore_companion*)
	                                                                              df_array_at(&model->companions, 0));
	df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &fixture_scratch->comp_search),
	                  "someone most often with her opens what they share", __FILE__, __LINE__);

	const ld_rect tb = df_explore_timeline_bounds_for_tests();
	df_explore_target week_target = {DF_EXPLORE_TARGET_NONE, 0, 0};
	ld_point week_pt = {0, 0};
	for (int32_t y = tb.top; y < tb.bottom && df_explore_target_is_none(week_target); y += 4)
	{
		for (int32_t x = tb.left; x < tb.right && df_explore_target_is_none(week_target); x += 8)
		{
			const df_explore_target tg = df_explore_target_at_for_tests((ld_point){x, y});
			if (tg.kind == DF_EXPLORE_TARGET_WEEK &&
			    ((const df_explore_week*)df_array_at(&model->weeks, tg.index))->suggested > 0)
			{
				week_target = tg;
				week_pt = (ld_point){x, y};
			}
		}
	}
	df_expect_bool_eq(t, true, week_target.kind == DF_EXPLORE_TARGET_WEEK, "the timeline draws her weeks", __FILE__,
	                  __LINE__);
	if (week_target.kind == DF_EXPLORE_TARGET_WEEK)
	{
		uint8_t detail_buf[256];
		df_explore_hover_for_tests(week_pt);
		const dd_string detail = df_explore_tooltip_detail_for_tests(dd_slice_of(detail_buf, sizeof detail_buf));
		const dd_string suggestion = df_format_plural(DF_P_FACES_SUGGESTED_COUNT_FMT, 1, 0,
		                                              dd_slice_of(nbuf, sizeof nbuf));
		DD_EXPECT(t, txt_contains(detail, suggestion));
		DD_EXPECT(t, txt_contains(detail, df_tt(DF_T_EXPLORE_CLICK_WEEK)));
		DD_EXPECT(t, !txt_contains(detail, df_tt(DF_T_EXPLORE_NONE_TAKEN)));
		df_explore_click_for_tests(&fx->state, week_pt);
		const df_explore_week* wk = (const df_explore_week*)df_array_at(&model->weeks, week_target.index);
		fixture_scratch->days_s = df_explore_days_search(wk->first_day, wk->last_day);
		fixture_scratch->wk_s = df_explore_scoped_search(df_cs("Anna"), &fixture_scratch->days_s);
		df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &fixture_scratch->wk_s),
		                  "a week opens her items in it", __FILE__, __LINE__);
	}

	df_explore_open_person(&fx->state, df_cs("Bob"));
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});
	df_explore_request nobody;
	df_explore_request_init(&nobody);
	nobody.today = df_explore_day(2025, 12, 31);
	nobody.person = df_intern(df_cs("Bob"));
	explore_add_sample(&nobody, df_explore_day(2025, 5, 5), df_cs("Australia"));
	((df_explore_sample*)df_array_last(&nobody.samples))->scope = DF_EXPLORE_SCOPE_OTHER;
	const df_explore_model* bob_model = df_build_explore_model(&nobody, NULL);
	df_explore_request_free(&nobody);
	df_explore_model_arrived_for_tests(bob_model);
	df_expect_bool_eq(t, true, bob_model != NULL && bob_model->faces.count == 0,
	                  "where nothing names someone, Explore says where names come from", __FILE__, __LINE__);
	df_explore_model_release(bob_model);

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	df_explore_open(&fx->state);
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});
	df_expect_text_eq(t, df_string_empty(), df_explore_person(),
	                  "Explore opened any other way shows the whole collection", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_explore_ops.bars(&fx->state)->bottom_leading_count > 0, "with its lenses",
	                  __FILE__, __LINE__);
	for (int32_t i = 0; i < 3; ++i)
	{
		df_view_state_browse_back(&fx->state);
	}
	df_view_explore_ops.activate(&fx->state, (ld_size){1000, 800});
	df_expect_bool_eq(t, true,
	                  fx->state.view_mode == DF_VIEW_TYPE_EXPLORE && dd_string_eq(df_explore_person(), df_cs("Anna")),
	                  "Back finds her years as they were", __FILE__, __LINE__);

	df_explore_model_release(model);
	df_view_explore_ops.deactivate(&fx->state);
	df_explore_reset();
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case view_3_cases[] = {
	{"Should validate frame view definitions on first show", should_validate_frame_view_definitions_on_first_show},
	{"Should fit the Fullscreen monitor stack to the window", should_fit_the_fullscreen_monitor_stack_to_the_window},
	{"Should route monitor controls in Items and Fullscreen", should_route_monitor_controls_in_items_and_fullscreen},
	{"Should fit the Items monitors and separate the playback times",
     should_fit_items_monitors_and_separate_playback_times},
	{"Should not scrub a replacement Fullscreen selection", should_not_scrub_a_replacement_fullscreen_selection},
	{"Should keep single video Fullscreen when controls fade", should_keep_single_video_fullscreen_when_controls_fade},
	{"Should draw published C64 frames in Items and Fullscreen",
     should_draw_published_c64_frames_in_items_and_fullscreen},
	{"Should lay out the SID monitor", should_lay_out_the_sid_monitor},
	{"Should lay out the explore timeline", should_lay_out_the_explore_timeline},
	{"Should show an explore model only once laid out", should_show_an_explore_model_only_once_laid_out},
	{"Should show one Close action in each history view toolbar",
     should_show_one_close_action_in_each_history_view_toolbar},
	{"Should offer person review in the Faces toolbar", should_offer_person_review_in_the_faces_toolbar},
	{"Should keep explore where it was left", should_keep_explore_where_it_was_left},
	{"Should show an item in explore", should_show_an_item_in_explore},
	{"Should point explore at what its timeline draws", should_point_explore_at_what_its_timeline_draws},
	{"Should show Explore timeline bubbles before turning the globe",
     should_show_explore_timeline_bubbles_before_turning_the_globe},
	{"Should fold the older years on explore's timeline", should_fold_the_older_years_on_explore_s_timeline},
	{"Should end explore trip labels in an ellipsis", should_end_explore_trip_labels_in_an_ellipsis},
	{"Should map explore's timeline on its rail", should_map_explore_s_timeline_on_its_rail},
	{"Should open the days and dates of explore's calendar", should_open_the_days_and_dates_of_explore_s_calendar},
	{"Should show a person's years in explore", should_show_a_persons_years_in_explore},
	{"Should keep music scrubbers usable in narrow panels", should_keep_music_scrubbers_usable_in_narrow_panels},
	{"Should fit every tracker channel before any scrolls away",
     should_fit_every_tracker_channel_before_any_scrolls_away},
	{"Should keep tracker channel headers in view", should_keep_tracker_channel_headers_in_view},
	{"Should share ordinary media transport with native monitors",
     should_share_ordinary_media_transport_with_native_monitors},
	{"Should keep optional stream panels outside primary media",
     should_keep_optional_stream_panels_outside_primary_media},
	{"Should present pictures alone and the rest as a stack", should_present_pictures_alone_and_the_rest_as_a_stack},
	{"Should show the selection on another screen without its panel",
     should_show_the_selection_on_another_screen_without_its_panel},
	{"Should caption a picture on the other screen once chosen",
     should_caption_a_picture_on_the_other_screen_once_chosen},
	{"Should relayout the other screen when the selection changes",
     should_relayout_the_other_screen_when_the_selection_changes},
	{"Should lay out the other screen apart from the window", should_lay_out_the_other_screen_apart_from_the_window},
	{"Should zoom the other screen apart from the window", should_zoom_the_other_screen_apart_from_the_window},
	{"Should fill the screen with a zoomed photo", should_fill_the_screen_with_a_zoomed_photo},
	{"Should fill the items view with a zoomed photo", should_fill_the_items_view_with_a_zoomed_photo},
	{"Should compare two photos while the gap is held", should_compare_two_photos_while_the_gap_is_held},
	{"Should open the selected search result's folder from its properties",
     should_open_the_selected_search_results_folder_from_its_properties},
	{"Should show a photo at full size while it is pressed", should_show_a_photo_at_full_size_while_it_is_pressed},
	{"Should zoom the other screen with a click", should_zoom_the_other_screen_with_a_click},
	{"Should zoom the other screen with the wheel", should_zoom_the_other_screen_with_the_wheel},
	{"Should step through the items with the wheel over a photo",
     should_step_through_the_items_with_the_wheel_over_a_photo},
	{"Should project only a zoomed panorama", should_project_only_a_zoomed_panorama},
	{"Should keep a clicked panorama flat at full size", should_keep_a_clicked_panorama_flat_at_full_size},
	{"Should keep a panorama looking where it was dragged", should_keep_a_panorama_looking_where_it_was_dragged},
	{"Should show the zoom navigator at the top right", should_show_the_zoom_navigator_at_the_top_right},
	{"Should look where the zoom navigator is pressed", should_look_where_the_zoom_navigator_is_pressed},
	{"Should zoom with the navigator buttons", should_zoom_with_the_navigator_buttons},
	{"Should flatten a panorama from the navigator", should_flatten_a_panorama_from_the_navigator},
	{"Should show the other screen's zoom on its navigator", should_show_the_other_screens_zoom_on_its_navigator},
	{"Should zoom to a scale chosen from the zoom menu", should_zoom_to_a_scale_chosen_from_the_zoom_menu},
	{"Should link the folder of an item found elsewhere", should_link_the_folder_of_an_item_found_elsewhere},
	{"Should link the day shown in selection facts", should_link_the_day_shown_in_selection_facts},
	{"Should name the people in a picture", should_name_the_people_in_a_picture},
	{"Should link On this day beside a picture's date", should_link_on_this_day_beside_a_pictures_date},
	{"Should ask again for answers whose work was refused", should_ask_again_for_answers_whose_work_was_refused},
	{"Should list a search whose query was refused", should_list_a_search_whose_query_was_refused},
	{"Should show no visits rather than the last listing's", should_show_no_visits_rather_than_the_last_listings},
	{"Should show a tag review whose query was refused as failed",
     should_show_a_tag_review_whose_query_was_refused_as_failed},
	{"Should build explore again after a build is lost", should_build_explore_again_after_a_build_is_lost},
	{"Should layout nested metadata document panels", should_layout_nested_metadata_document_panels},
	{"Should fit the SID monitor to its space", should_fit_the_sid_monitor_to_its_space},
	{"Should fade SID register activity", should_fade_sid_register_activity},
	{"Should move the SID monitor with the tune", should_move_the_sid_monitor_with_the_tune},
	{"Should draw an audio clip for a movie", should_draw_an_audio_clip_for_a_movie},
	{"Should draw movie text screens and captions", should_draw_movie_text_screens_and_captions},
	{"Should draw a YouTube Short", should_draw_a_youtube_short},
	{"Should toggle a SID voice after its monitor is rebuilt", should_toggle_a_sid_voice_after_its_monitor_is_rebuilt},
	{"Should run a Commodore disk from its listing", should_run_a_commodore_disk_from_its_listing},
	{"Should open the Commodore files in an archive", should_open_the_commodore_files_in_an_archive},
	{"Should start a Commodore cartridge", should_start_a_commodore_cartridge},
	{"Should keep a Commodore 64 running only where it is seen",
     should_keep_a_commodore_64_running_only_where_it_is_seen},
	{"Should fit the Commodore 64 picture", should_fit_the_commodore_64_picture},
	{"Should track the active row across a reorder", should_track_the_active_row_across_a_reorder},
	{"Should plan a tag renamed or taken off everywhere", should_plan_a_tag_renamed_or_taken_off_everywhere},
	{"Should complete a tag name from the collection's tags", should_complete_a_tag_name_from_the_collections_tags},
	{"Should complete a tag typed in the Tags editor", should_complete_a_tag_typed_in_the_tags_editor},
	{"Should take a tag off everywhere and put it back", should_take_a_tag_off_everywhere_and_put_it_back},
	{"Should offer every favourite tag in the Tags task", should_offer_every_favourite_tag_in_the_tags_task},
	{"Should resolve list rows by work index", should_resolve_list_rows_by_work_index},
	{"Should open an address in a title", should_open_an_address_in_a_title},
	{"Should keep a picture's shape in a flex line", should_keep_a_pictures_shape_in_a_flex_line},
	{"Should limit comparison to like pairs", should_limit_comparison_to_like_pairs},
	{"Should shape the tile by what it draws", should_shape_the_tile_by_what_it_draws},
	{"Should not justify a tile shaped by a thumbnail", should_not_justify_a_tile_shaped_by_a_thumbnail},
	{"Should keep tile aspect when laying out a row", should_keep_tile_aspect_when_laying_out_a_row},
	{"Should order shows and albums by number", should_order_shows_and_albums_by_number},
	{"Should keep each sort's own direction", should_keep_each_sorts_own_direction},
	{"Should group by year, artist and genre", should_group_by_year_artist_and_genre},
	{"Issue #271: Should group by size in the size direction", should_group_by_size_in_the_size_direction},
	{"Should sort and size a detail group from its headings", should_sort_and_size_a_detail_group_from_its_headings},
	{"Should hide a details column from its headings", should_hide_a_details_column_from_its_headings},
	{"Should mark the hovered item at once", should_mark_the_hovered_item_at_once},
	{"Should play on to the next episode", should_play_on_to_the_next_episode},
};

const dd_test_suite df_test_view_3_suite = {
	"view_3",
	view_3_cases,
	sizeof view_3_cases / sizeof view_3_cases[0],
};
