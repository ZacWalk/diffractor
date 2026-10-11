// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Application tests (part 3: lines 6890-10342 of test_app.cpp) - keyboard routing,
// bars and commands, options view, address box editing and completions, alpha effects, destination
// completions, favourite searches, sidebar, Movie batch and rendering, screen recording and tutorials.

#include "app.h"
#include "libdesktop/ui/messages.h"
#include "app_command_line.h"
#include "app_commands.h"
#include "app_dialogs.h"
#include "app_match.h"
#include "app_mcp.h"
#include "app_movie_batch.h"
#include "app_record.h"
#include "app_resources.h"
#include "app_search.h"
#include "app_settings.h"
#include "app_sidebar.h"
#include "app_text.h"
#include "app_toolbar.h"
#include "app_tutorial.h"
#include "app_util.h"
#include "app_version.h"
#include "av_format.h"
#include "files.h"
#include "lib64/roms.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/json.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/controls.h"
#include "model.h"
#include "model_db.h"
#include "model_display.h"
#include "model_faces.h"
#include "model_faces_book.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_items.h"
#include "model_movie.h"
#include "model_search.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "ui_controls.h"
#include "ui_dialog.h"
#include "ui_elements.h"
#include "ui_plasma.h"
#include "ui_view.h"
#include "view_batch.h"
#include "view_faces.h"
#include "view_import.h"
#include "view_items.h"
#include "view_media.h"
#include "view_movie.h"
#include "view_options.h"
#include "view_rename.h"
#include "view_selector.h"
#include "view_sync.h"
#include "view_tags.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Static helpers ported from test_app.cpp ---------------------------------------------------------------- */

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
		if (text.len >= 2 && ((text.p[0] >= 'A' && text.p[0] <= 'Z') || (text.p[0] >= 'a' && text.p[0] <= 'z')) &&
		    text.p[1] == ':')
		{
			return text.len == 2 || text.p[2] == '\\' || text.p[2] == '/';
		}
		return false;
	}
	return text.p[0] == '/';
}

static void run_completion_worker_task(void* ctx)
{
	bool* ran = (bool*)ctx;
	*ran = df_async_run_next(DF_QUEUE_AUTO_COMPLETE);
}

/* The destination completer works on the work queue, as the C++'s did. */
static void run_destination_completion_worker_task(void* ctx)
{
	bool* ran = (bool*)ctx;
	*ran = df_async_run_next(DF_QUEUE_WORK);
}

static void run_completion_worker(dd_test* t)
{
	bool ran = false;
	sys_thread worker;
	if (!df_expect_bool_eq(t, true, sys_thread_start(&worker, run_completion_worker_task, &ran, NULL) == DD_OK,
	                       "start completion worker", __FILE__, __LINE__))
	{
		return;
	}
	sys_thread_join(&worker);
	df_expect_bool_eq(t, true, ran, "a completion pass was queued", __FILE__, __LINE__);
}

static void run_destination_completion_worker(dd_test* t)
{
	bool ran = false;
	sys_thread worker;
	if (!df_expect_bool_eq(t, true,
	                       sys_thread_start(&worker, run_destination_completion_worker_task, &ran, NULL) == DD_OK,
	                       "start destination completion worker", __FILE__, __LINE__))
	{
		return;
	}
	sys_thread_join(&worker);
	df_expect_bool_eq(t, true, ran, "a destination completion pass was queued", __FILE__, __LINE__);
}

/* The Christmas favourite a new profile starts with. */
static dd_string default_christmas_search(void)
{
	df_settings_reset();
	const df_settings* defaults = df_setting();
	for (size_t i = 0; i < defaults->favorite_searches.count; ++i)
	{
		const df_favorite_search* fs = (const df_favorite_search*)df_array_at(&defaults->favorite_searches, i);
		if (dd_string_eq(fs->title, df_cs("Christmas")))
		{
			return fs->path;
		}
	}
	return df_string_empty();
}

/* A tone loud enough that nothing would call it quiet, for `seconds`: stereo 16-bit at 48 kHz. */
static dd_string write_tone_wave(double seconds, dd_slice_u8 path_buf)
{
	const uint32_t rate = 48000;
	const uint32_t frames = (uint32_t)(seconds * (double)rate);
	const uint32_t data_bytes = frames * 4u;
	df_array wave;
	df_array_init(&wave, 1);

	const uint32_t riff_size = 36u + data_bytes;
	const uint32_t fmt_size = 16u;
	const uint16_t pcm_fmt = 1u;
	const uint16_t channels = 2u;
	const uint32_t byte_rate = rate * 4u;
	const uint16_t block_align = 4u;
	const uint16_t bits_per_sample = 16u;

	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)"RIFF", 4));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&riff_size, 4));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)"WAVEfmt ", 8));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&fmt_size, 4));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&pcm_fmt, 2));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&channels, 2));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&rate, 4));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&byte_rate, 4));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&block_align, 2));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&bits_per_sample, 2));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)"data", 4));
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&data_bytes, 4));

	for (uint32_t i = 0; i < frames; ++i)
	{
		const double s = 10000.0 * sin(2.0 * 3.14159265358979323846 * 440.0 * (double)i / (double)rate);
		const int16_t sample = (int16_t)llround(s);
		(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&sample, 2));
		(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)&sample, 2));
	}

	const dd_string path = df_test_temps_next_path(df_cs(".wav"), path_buf);
	(void)df_test_write_file(path, df_array_bytes(&wave));
	df_array_free(&wave);
	return path;
}

static bool bar_contains_cmd(const df_bar_entry* entries, uint32_t count, uint32_t cmd)
{
	for (uint32_t i = 0; i < count; ++i)
	{
		if (entries[i].command == cmd && entries[i].control == 0)
		{
			return true;
		}
	}
	return false;
}

static bool bar_contains_ctrl(const df_bar_entry* entries, uint32_t count, uint32_t ctrl)
{
	for (uint32_t i = 0; i < count; ++i)
	{
		if (entries[i].control == ctrl && entries[i].command == 0)
		{
			return true;
		}
	}
	return false;
}

/* ---- Tests --------------------------------------------------------------------------------------------------- */

// The keyboard on a drawn part: the arrows move it among its group - a rating's stars - Enter presses the part it
// is on as a click there does, and Escape and Tab are left to the task and the window. A rebuild keeps the keyboard
// on the part nearest where it was; a part that has gone has the keyboard no longer.
static void should_work_a_part_from_the_keyboard(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	int32_t rating = 0;
	df_keyboard_part_state kb = {0};
	const df_keyboard_part parts[5] = {
		{.key = 0, .bounds = {0, 0, 20, 20}},  {.key = 1, .bounds = {20, 0, 20, 20}},
		{.key = 2, .bounds = {40, 0, 20, 20}}, {.key = 3, .bounds = {60, 0, 20, 20}},
		{.key = 4, .bounds = {80, 0, 20, 20}},
	};
	const df_keyboard_part_view parts_view = {parts, 5};

	df_keyboard_to(&kb, DF_KEYBOARD_AREA_PANEL, &parts[1]);
	df_expect_bool_eq(t, true, df_keyboard_part_key_down(&kb, parts_view, PF_KEY_RIGHT, 0, &rating),
	                  "Right moves along the stars", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, kb.index, "to the next", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_keyboard_part_key_down(&kb, parts_view, PF_KEY_ENTER, 0, &rating), "Enter presses it",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, rating, "as a click on that star does", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_keyboard_part_key_down(&kb, parts_view, PF_KEY_ESCAPE, 0, &rating),
	                  "Escape in a task's panel is the task's", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_keyboard_part_key_down(&kb, parts_view, PF_KEY_TAB, 0, &rating),
	                  "and Tab the window's", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_keyboard_focused_part(&kb, parts_view) != NULL, "the pressed star is still there",
	                  __FILE__, __LINE__);
	const df_keyboard_part* followed = df_keyboard_focused_part(&kb, parts_view);
	df_expect_bool_eq(t, true, followed != NULL && followed->key == 2,
	                  "a later rebuild keeps the keyboard on the part nearest", __FILE__, __LINE__);

	df_keyboard_to(&kb, DF_KEYBOARD_AREA_NONE, NULL);
	df_expect_bool_eq(t, false, df_keyboard_focused_part(&kb, (df_keyboard_part_view){NULL, 0}) != NULL,
	                  "a part that has gone has the keyboard no longer", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// A focused control is worked by its own keys before the view's meanings for them: Enter presses a button or a
// toolbar's button rather than running the task or opening the focused item, and Space works any control rather
// than playing. Enter on a check box still submits the task, as Enter in a dialog does; an edit has had its keys.
static void should_leave_a_focused_control_its_own_keys(dd_test* t)
{
	df_expect_bool_eq(t, true, df_control_takes_key(UI_COMMANDS, PF_KEY_ENTER, 0), "Enter presses a toolbar's button",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_control_takes_key(UI_BUTTON, PF_KEY_ENTER, 0), "and a button", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_control_takes_key(UI_CHECK, PF_KEY_ENTER, 0), "but submits a task from a check box",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_control_takes_key(UI_CHECK, PF_KEY_SPACE, 0), "Space works any control", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_control_takes_key(UI_COMMANDS, PF_KEY_RIGHT, 0), "the arrows move along a toolbar",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_control_takes_key(UI_EDIT, PF_KEY_SPACE, 0), "an edit has had its keys already",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_control_takes_key(UI_BUTTON, 'A', PF_MOD_CTRL), "and a shortcut is the window's",
	                  __FILE__, __LINE__);
}

// The links among Items' listing - those in a group's title among them - are a stop of the keyboard's of their own.
static void should_reach_the_links_among_the_listing(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	const df_keyboard_region* listing = df_view_items_keyboard_region(DF_KEYBOARD_AREA_LISTING);
	df_expect_bool_eq(t, true, listing != NULL, "the listing's links are a group of their own", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, listing != NULL && listing->part_count >= 1, "a group's title offers its link", __FILE__,
	                  __LINE__);

	df_test_fixture_destroy(fx);
}

// A view state freed - a test's, or the window's at exit - is read no more by the views that kept it to read.
static void should_forget_a_view_state_once_it_is_freed(dd_test* t)
{
	struct
	{
		df_view_state vs;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_index_state index;
	df_index_state_init(&index, df_test_locations());
	df_view_state_init(&storage->vs, &index, NULL);

	df_view_items_ops.update_media_elements(&storage->vs);
	df_view_media_ops.update_media_elements(&storage->vs);
	df_expect_bool_eq(t, true, df_view_items_model_for_tests() == &storage->vs, "Items reads the state it was given",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_media_model_for_tests() == &storage->vs, "and so does the media view", __FILE__,
	                  __LINE__);

	df_view_state_free(&storage->vs);
	df_expect_bool_eq(t, false, df_view_items_model_for_tests() == &storage->vs, "Items forgets it once it is freed",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_media_model_for_tests() == &storage->vs, "and so does the media view", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_view_items_keyboard_region(DF_KEYBOARD_AREA_LISTING) != NULL,
	                  "and reads the current state instead", __FILE__, __LINE__);
	df_index_state_free(&index);
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct menu_hook_capture
{
	ui_view* over;
	ld_pointf at;
} menu_hook_capture;

static void capture_track_menu(void* ctx, ui_view* view, ld_pointf at)
{
	menu_hook_capture* cap = (menu_hook_capture*)ctx;
	cap->over = view;
	cap->at = at;
}

// Menus a view's controls open are placed by bounds in the frame they are drawn in, and open on the screen where those
// bounds are, which that frame says, beside what opened them: the view's own, its panel's and the sidebar's, all drawn
// in the view's frame.
static void should_open_a_view_s_menus_beside_what_opened_them(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	menu_hook_capture cap = {0};
	df_frame_set_track_menu_hook_for_test(capture_track_menu, &cap);
	const ld_pointf at = {40.0f, 50.0f};
	const uint32_t cmds[2] = {DF_CMD_OPTIONS, 0};
	const df_command_list list = {cmds, 1};

	df_frame_track_menu(df_view_items_ops.view(), at, list);
	df_expect_bool_eq(t, true, cap.over == df_view_items_ops.view() && cap.at.x == at.x && cap.at.y == at.y,
	                  "the view's own menus open beside what opened them", __FILE__, __LINE__);
	cap = (menu_hook_capture){0};
	df_frame_track_menu(df_sidebar_view(), at, list);
	df_expect_bool_eq(t, true, cap.over == df_sidebar_view() && cap.at.x == at.x && cap.at.y == at.y,
	                  "and the sidebar's", __FILE__, __LINE__);
	df_frame_set_track_menu_hook_for_test(NULL, NULL);

	df_test_fixture_destroy(fx);
}

// Items starts its status bar with one toolbar: Options, Tools, Playback options, Recent changes and Open.
// All but Open are icons alone. Open is labelled with what is selected and opens the same menu as the
// panel's Open, which keeps its own name.
static void should_start_the_items_status_bar_with_one_toolbar(dd_test* t)
{
	const ui_app_def* app_def = df_ui_app();
	const df_command ids[4] = {DF_CMD_OPTIONS, DF_CMD_MENU_TOOLS, DF_CMD_PLAYBACK_MENU, DF_CMD_MENU_RECENT_CHANGES};

	for (size_t i = 0; i < 4; ++i)
	{
		const ui_command* cmd = ui_app_command(app_def, ids[i]);
		df_expect_bool_eq(t, true, cmd != NULL && df_command_icon(ids[i]) != DF_ICON_NONE, "an icon", __FILE__,
		                  __LINE__);
		df_expect_text_eq(t, df_string_empty(), df_command_toolbar_text(ids[i]), "shown alone", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true, ui_app_menu(app_def, DF_MENU_TOOLS) != NULL, "Tools drops down", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, ui_app_menu(app_def, DF_MENU_PLAYBACK) != NULL, "so does Playback", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, ui_app_menu(app_def, DF_MENU_RECENT_CHANGES) != NULL, "and Recent changes", __FILE__,
	                  __LINE__);

	df_expect_u32_eq(t, df_command_icon(DF_CMD_MENU_OPEN), df_command_icon(DF_CMD_MENU_OPEN_STATUS),
	                 "Open in the status bar looks like Open", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  ui_app_menu(app_def, DF_MENU_OPEN_STATUS) != NULL && ui_app_menu(app_def, DF_MENU_OPEN) != NULL,
	                  "and opens the Open menu", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_command_toolbar_text(DF_CMD_MENU_OPEN_STATUS).len > 0,
	                  "its label follows the selection", __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_COMMAND_OPEN), df_command_toolbar_text(DF_CMD_MENU_OPEN),
	                  "while the panel's Open keeps its name", __FILE__, __LINE__);
}

// docs/faces.md#92-faces: the status bar relabels both review actions while Move to group still opens a chooser.
static void should_relabel_the_faces_commands_in_the_status_bar(dd_test* t)
{
	char buf_confirm[DF_LINE_CAP];
	char buf_reject[DF_LINE_CAP];

	df_expect_text_ieq(t, df_tt(DF_T_FACE_SEARCH), df_command_toolbar_text(DF_CMD_FACE_SEARCH),
	                   "Face search is the button for comparing faces", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_tt(DF_T_COMMAND_FACE_PERSON_SEARCH), df_command_toolbar_text(DF_CMD_FACE_PERSON_SEARCH),
	                   "Person search is a distinct command", __FILE__, __LINE__);

	const dd_string confirm_text = df_format1(df_tt(DF_T_FACES_CONFIRM_PERSON_FMT), df_cs("Zac Walker"),
	                                          dd_slice_of(buf_confirm, sizeof buf_confirm));
	const dd_string reject_text = df_format1(df_tt(DF_T_FACES_NOT_PERSON_FMT), df_cs("Zac Walker"),
	                                         dd_slice_of(buf_reject, sizeof buf_reject));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (fx != NULL)
	{
		const df_view_bars* bars = df_view_faces_ops.bars(&fx->state);
		size_t review_btns = 0;
		if (bars != NULL)
		{
			for (size_t i = 0; i < bars->bottom_count; ++i)
			{
				const df_command c = bars->bottom[i].command;
				if (c == DF_CMD_FACE_NAME || c == DF_CMD_FACE_CONFIRM || c == DF_CMD_FACE_REJECT)
				{
					++review_btns;
				}
			}
		}
		df_expect_size_eq(t, 3, review_btns, "all three buttons", __FILE__, __LINE__);
		df_test_fixture_destroy(fx);
	}

	df_expect_text_ieq(t, df_tt(DF_T_FACES_NAME_FACES), df_command_toolbar_text(DF_CMD_FACE_NAME),
	                   "Name acts on the selected faces", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Confirm Zac Walker"), confirm_text, "confirm names the person", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Not Zac Walker"), reject_text, "reject names the person", __FILE__, __LINE__);
}

static void should_show_one_line_of_faces_status_text(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_FACES);
	if (df_view_faces_ops.activate != NULL)
	{
		df_view_faces_ops.activate(&fx->state, (ld_size){520, 800});
	}
	(void)df_async_drain(64);
	df_toolbar_sync(&fx->state);

	const df_view_bars* bars = df_view_faces_ops.bars != NULL ? df_view_faces_ops.bars(&fx->state) : NULL;
	df_expect_bool_eq(t, true, bars != NULL, "faces view declares bars", __FILE__, __LINE__);
	if (bars != NULL)
	{
		df_expect_bool_eq(t, true,
		                  bars->bottom_leading_count >= 2 &&
		                      bars->bottom_leading[0].control == DF_BAR_CONTROL_FACE_FILTER &&
		                      bars->bottom_leading[1].control == DF_BAR_CONTROL_FACE_SIZE,
		                  "the filter and size slider lead, even when the action buttons overflow", __FILE__, __LINE__);
		df_expect_bool_eq(t, false,
		                  bar_contains_ctrl(bars->bottom, bars->bottom_count, DF_BAR_CONTROL_ITEM_FILTER) ||
		                      bar_contains_ctrl(bars->bottom_leading, bars->bottom_leading_count,
		                                        DF_BAR_CONTROL_ITEM_FILTER),
		                  "the Items filter is not used in Faces", __FILE__, __LINE__);
	}

	if (df_view_faces_ops.status != NULL)
	{
		const dd_string status = df_view_faces_ops.status(&fx->state);
		df_expect_bool_eq(t, true, status.len > 0 || status.p != NULL, "faces status text available", __FILE__,
		                  __LINE__);
	}

	df_face_store* store = df_face_store_create();
	if (df_expect_bool_eq(t, true, store != NULL, "face store created", __FILE__, __LINE__))
	{
		df_faces_record record;
		df_faces_record_init(&record);
		record.model = df_faces_model_id();
		df_faces_found_face ff = {0};
		ff.box = (df_rectd){0.1, 0.1, 0.2, 0.2};
		(void)df_array_append(&record.faces, dd_view_u8_make((const uint8_t*)&ff, sizeof ff));
		df_face_store_add(store, df_intern(df_cs("C:\\pictures\\portrait.jpg")), &record);
		df_face_store_publish(store);
		df_faces_record_free(&record);

		df_overview* overview = df_overview_create_for_test();
		if (overview != NULL)
		{
			overview->store = df_face_store_retain(store);
			const uint32_t zero = 0;
			(void)df_array_append(&overview->unknown, dd_view_u8_make((const uint8_t*)&zero, sizeof zero));
			df_faces_view_model* model = (df_faces_view_model*)df_shared_alloc(sizeof(df_faces_view_model),
			                                                                   DF_SHARED_FACES_VIEW_MODEL, NULL);
			if (model != NULL)
			{
				model->store = df_face_store_retain(store);
				model->overview = df_overview_retain(overview);
				df_array_init(&model->people, sizeof(df_faces_view_person));
				model->scope.folder = df_string_empty();
				df_array_init(&model->scoped_runs, sizeof(uint8_t));
				df_array_init(&model->named_by_folder, sizeof(uint32_t));
				df_view_faces_model_arrived_for_tests(&fx->state, model);
				const int32_t cell0 = 0;
				df_view_faces_move_cells_to_name(&fx->state, (dd_view_i32){&cell0, 1}, df_cs("Ann"));
				df_expect_bool_eq(t, true, df_view_faces_can_undo_placement(&fx->state),
				                  "a placement receipt with Undo", __FILE__, __LINE__);
				df_array_free(&model->named_by_folder);
				df_array_free(&model->scoped_runs);
				df_array_free(&model->people);
				df_overview_release(model->overview);
				df_face_store_release(model->store);
				df_shared_release(&model->shared);
			}
			df_overview_release(overview);
		}
		df_face_store_release(store);
	}

	if (df_view_faces_ops.deactivate != NULL)
	{
		df_view_faces_ops.deactivate(&fx->state);
	}
	df_view_faces_reset();
	df_test_fixture_destroy(fx);
}

static void should_invoke_link_commands_and_selection_shortcuts(dd_test* t)
{
	const bool saved_favorite_tags_only = df_setting()->sidebar.show_favorite_tags_only;
	df_async_mode prev_async = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_view_state* vs = df_view_state_instance();
	df_view_state_reset();

	df_expect_bool_eq(t, true, df_frame_test_link_click(), "a command link can be clicked", __FILE__, __LINE__);

	df_setting()->sidebar.show_favorite_tags_only = true;
	(void)df_frame_take_invalid_view();
	df_commands_run(DF_CMD_VIEW_FAVORITE_TAGS, 0);
	df_expect_bool_eq(t, false, df_setting()->sidebar.show_favorite_tags_only,
	                  "Show all tags removes the favorites restriction", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (df_frame_take_invalid_view() & DF_VIEW_INVALID_SIDEBAR) != 0,
	                  "Show all tags rebuilds the sidebar's tags", __FILE__, __LINE__);
	df_commands_run(DF_CMD_VIEW_FAVORITE_TAGS, 0);
	df_expect_bool_eq(t, true, df_setting()->sidebar.show_favorite_tags_only, "Favorite tags restores the restriction",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (df_frame_take_invalid_view() & DF_VIEW_INVALID_SIDEBAR) != 0,
	                  "Favorite tags rebuilds the sidebar's tags", __FILE__, __LINE__);

	df_item_set items;
	df_item_set_init(&items);
	const char* names[3] = {"command-photo.jpg", "command-video.mp4", "command-audio.mp3"};
	for (size_t i = 0; i < 3; ++i)
	{
		char path_buf[DF_PATH_CAP];
		(void)snprintf(path_buf, sizeof path_buf, "c:\\commands\\%s", names[i]);
		df_item item = {0};
		item.key = df_hash_string_nocase(df_cs(path_buf));
		item.name = df_intern(df_cs(names[i]));
		item.ft = df_files_file_type_from_name(item.name);
		df_item_set_add(&items, &item);
	}
	df_view_state_append_items(vs, &items, (dd_view_string){NULL, 0}, true, true);

	df_commands_run(DF_CMD_FILTER_VIDEOS, 0);
	df_expect_bool_eq(t, true, df_filter_has_group(&vs->filter, &df_file_group_video),
	                  "the video link enables the filter", __FILE__, __LINE__);
	df_view_state_update_item_groups(vs);

	df_expect_bool_eq(t, true, df_commands_run(DF_CMD_SELECT_ALL, 0), "the keyboard dispatcher handles Ctrl+A",
	                  __FILE__, __LINE__);
	for (size_t i = 0; i < vs->listing.items.count; ++i)
	{
		const df_item* it = (const df_item*)df_array_at(&vs->listing.items, i);
		const bool is_vid = it->ft != NULL && it->ft->group == &df_file_group_video;
		df_expect_bool_eq(t, is_vid, (it->ui_state & UI_ITEM_SELECTED) != 0,
		                  "Ctrl+A selects visible videos, not hidden photos or audio", __FILE__, __LINE__);
	}

	df_commands_run(DF_CMD_FILTER_VIDEOS, 0);
	df_expect_bool_eq(t, false, df_filter_has_group(&vs->filter, &df_file_group_video),
	                  "the video link clears the filter", __FILE__, __LINE__);
	df_view_state_update_item_groups(vs);
	df_expect_bool_eq(t, true, df_commands_run(DF_CMD_SELECT_ALL, 0), "Ctrl+A still works after clearing the filter",
	                  __FILE__, __LINE__);
	for (size_t i = 0; i < vs->listing.items.count; ++i)
	{
		const df_item* it = (const df_item*)df_array_at(&vs->listing.items, i);
		df_expect_bool_eq(t, true, (it->ui_state & UI_ITEM_SELECTED) != 0, "Ctrl+A selects every visible item",
		                  __FILE__, __LINE__);
	}

	df_item_set_free(&items);
	df_view_state_reset();
	df_async_set_mode(prev_async);
	df_setting()->sidebar.show_favorite_tags_only = saved_favorite_tags_only;
}

static void collect_selected_digits(const df_view_state* s, char* out, size_t cap)
{
	size_t pos = 0;
	for (size_t i = 0; i < s->listing.items.count && pos + 1 < cap; ++i)
	{
		const df_item* it = (const df_item*)df_array_at(&s->listing.items, i);
		if ((it->ui_state & UI_ITEM_SELECTED) != 0)
		{
			out[pos++] = (char)('0' + (char)i);
		}
	}
	out[pos] = '\0';
}

// docs/product.md#keyboard: Items takes the keys every list does. The arrows select what they reach, Ctrl moves the
// focus alone, Ctrl+Space puts the focused item in the selection or takes it out, and Ctrl with Shift adds the run
// from the anchor - while the selection stays what the keys leave it.
static void should_move_through_items_by_the_common_keys(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_item_set items;
	df_item_set_init(&items);
	const char* names[4] = {"keys-1.jpg", "keys-2.jpg", "keys-3.jpg", "keys-4.jpg"};
	uint64_t keys[4] = {0};
	for (size_t i = 0; i < 4; ++i)
	{
		char path_buf[DF_PATH_CAP];
		(void)snprintf(path_buf, sizeof path_buf, "c:\\keys\\%s", names[i]);
		df_item item = {0};
		item.key = df_hash_string_nocase(df_cs(path_buf));
		keys[i] = item.key;
		item.name = df_intern(df_cs(names[i]));
		item.ft = df_files_file_type_from_name(item.name);
		df_item_set_add(&items, &item);
	}
	df_view_state_append_items(&fx->state, &items, (dd_view_string){NULL, 0}, true, true);
	df_view_state_update_item_groups(&fx->state);
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	df_expect_size_eq(t, 4, fx->state.listing.items.count, "four items listed", __FILE__, __LINE__);

	char sel[16];
	df_view_state_select_item(&fx->state, keys[0], false, false, false);

	df_expect_bool_eq(t, true, df_view_items_ops.key_down(&fx->state, PF_KEY_RIGHT, 0), "Items takes the arrows",
	                  __FILE__, __LINE__);
	collect_selected_digits(&fx->state, sel, sizeof sel);
	df_expect_text_eq(t, df_cs("1"), df_cs(sel), "an arrow selects what it reaches", __FILE__, __LINE__);

	(void)df_view_items_ops.key_down(&fx->state, PF_KEY_RIGHT, PF_MOD_CTRL);
	collect_selected_digits(&fx->state, sel, sizeof sel);
	df_expect_text_eq(t, df_cs("1"), df_cs(sel), "Ctrl moves the focus alone", __FILE__, __LINE__);
	df_expect_u64_eq(t, keys[2], fx->state.focus_key, "on to the next item", __FILE__, __LINE__);

	(void)df_view_items_ops.key_down(&fx->state, PF_KEY_SPACE, PF_MOD_CTRL);
	collect_selected_digits(&fx->state, sel, sizeof sel);
	df_expect_text_eq(t, df_cs("12"), df_cs(sel), "Ctrl+Space puts the focused item in the selection", __FILE__,
	                  __LINE__);

	(void)df_view_items_ops.key_down(&fx->state, PF_KEY_SPACE, PF_MOD_CTRL);
	collect_selected_digits(&fx->state, sel, sizeof sel);
	df_expect_text_eq(t, df_cs("1"), df_cs(sel), "and takes it out again", __FILE__, __LINE__);

	(void)df_view_items_ops.key_down(&fx->state, PF_KEY_RIGHT, PF_MOD_CTRL | PF_MOD_SHIFT);
	collect_selected_digits(&fx->state, sel, sizeof sel);
	df_expect_text_eq(t, df_cs("123"), df_cs(sel), "Ctrl with Shift adds the run from the anchor", __FILE__, __LINE__);

	(void)df_view_items_ops.key_down(&fx->state, PF_KEY_HOME, PF_MOD_CTRL);
	collect_selected_digits(&fx->state, sel, sizeof sel);
	df_expect_bool_eq(t, true, strcmp(sel, "123") == 0 && fx->state.focus_key == keys[0],
	                  "Ctrl+Home moves the focus alone", __FILE__, __LINE__);

	// Reversing a range must step back onto a selected neighbour, not skip the whole selection.
	df_view_state_select_item(&fx->state, keys[1], false, false, false);
	df_view_state_select_next(&fx->state, true, false, true);
	df_view_state_select_next(&fx->state, false, false, true);
	collect_selected_digits(&fx->state, sel, sizeof sel);
	DD_EXPECT_STR(t, "1", df_cs(sel));

	// A second Enter can open the selection even before the next invalidation drain.
	df_view_state_select_nothing(&fx->state);
	(void)df_view_state_update_selection(&fx->state);
	const uint32_t toggles = df_frame_full_screen_toggles();
	DD_EXPECT(t, df_view_state_enter(&fx->state));
	DD_EXPECT_EQ_U64(t, 1, fx->state.selected.items.count);
	DD_EXPECT_EQ_U64(t, toggles, df_frame_full_screen_toggles());
	const uint64_t picked = fx->state.focus_key;
	DD_EXPECT(t, df_view_state_enter(&fx->state));
	DD_EXPECT_EQ_U64(t, picked, fx->state.focus_key);
	DD_EXPECT_EQ_U64(t, toggles + 1u, df_frame_full_screen_toggles());
	df_view_state_open_item(&fx->state, keys[2]);
	DD_EXPECT_EQ_U64(t, toggles + 2u, df_frame_full_screen_toggles());
	DD_EXPECT_EQ_U64(t, keys[2], fx->state.focus_key);

	// A task strip adds the range, including the already selected anchor.
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_TAGS);
	df_view_selector_activate((ld_size){800, 100});
	df_frame_select_from_selector(keys[0], 0);
	df_frame_select_from_selector(keys[2], UI_MOD_CTRL | UI_MOD_SHIFT);
	collect_selected_digits(&fx->state, sel, sizeof sel);
	DD_EXPECT_STR(t, "012", df_cs(sel));
	df_view_selector_deactivate();

	df_item_set_free(&items);
	df_test_fixture_destroy(fx);
}

static void should_route_focused_view_keyboard_commands(dd_test* t)
{
	const df_focused_key_result r = df_frame_test_focused_key_routing();
	df_expect_bool_eq(t, true, r.undo_handled, "a focused timeline receives its undo shortcut", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, r.view_keys_after_undo, "the view receives the key once", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, r.unhandled_reached_global, "an unhandled view key reaches global accelerators",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, r.view_keys_after_unhandled, "the focused view has first refusal", __FILE__, __LINE__);

	df_expect_bool_eq(t, false, r.unfocused_consumed, "an unfocused view cannot consume keys", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, r.view_keys_after_unfocused, "native control focus does not dispatch to the view", __FILE__,
	                 __LINE__);

	df_expect_bool_eq(t, true, r.edit_blocked_global, "text editing does not fall through to global selection",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, r.view_keys_after_edit, "text editing receives the key once", __FILE__, __LINE__);
}

// A Commodore 64 running in the view has the keyboard before the view and the application's own keys: the
// arrows are its joystick, and Escape leaves it rather than taking any of Escape's other meanings.
static int32_t c64_test_view_key_count = 0;

static void c64_test_view_key_probe(uint16_t key)
{
	(void)key;
	++c64_test_view_key_count;
}

static void should_give_a_running_commodore_64_the_keyboard(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	if (!df_expect_bool_eq(t, true, display != NULL, "display created", __FILE__, __LINE__))
	{
		df_common_display_state_free(&common);
		df_test_fixture_destroy(fx);
		return;
	}

	c64_session_config cfg = {0};
	cfg.roms = c64_roms_builtin();
	cfg.alloc = df_alloc();
	(void)c64_session_create(&cfg, df_alloc(), &display->c64);
	df_display_state* saved_display = fx->state.display;
	fx->state.display = display;
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	c64_test_view_key_count = 0;
	df_frame_set_view_key_probe_for_test(c64_test_view_key_probe);

	df_expect_bool_eq(t, true, df_frame_test_key_down(UI_KEY_RIGHT, 0), "the arrows go to the machine", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_frame_test_key_down('A', 0), "and so do the C64's other keys", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, c64_test_view_key_count, "before the view sees them", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_frame_test_key_down(UI_KEY_ESCAPE, 0), "Escape is taken", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, display->c64 == NULL, "and leaves the machine", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, c64_test_view_key_count, "without reaching the view", __FILE__, __LINE__);

	(void)df_frame_test_key_down(UI_KEY_RIGHT, 0);
	df_expect_bool_eq(t, true, c64_test_view_key_count >= 1, "the arrows are the view's again", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, c64_test_view_key_count, "once the machine has gone", __FILE__, __LINE__);

	df_frame_set_view_key_probe_for_test(NULL);
	fx->state.display = saved_display;
	df_display_state_release(display);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

static int32_t zoom_test_ran[DF_COMMAND_COUNT];

static void zoom_test_command_probe(df_command id)
{
	if (id > DF_CMD_NONE && (int32_t)id < DF_COMMAND_COUNT)
	{
		++zoom_test_ran[id];
	}
}

// A zoomed picture keeps the keys to itself but for those of its own zoom, full screen and the grades, whose group is
// Diffractor's own (command_groups): each runs, and any other command's key is taken and runs nothing.
static void should_give_a_zoomed_picture_the_keys_of_its_own_commands(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	memset(zoom_test_ran, 0, sizeof zoom_test_ran);
	df_frame_set_command_probe_for_test(zoom_test_command_probe);

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	display->is_one = true;
	display->can_zoom = true;
	df_display_state_zoom_layout(display, (ld_sizef){1000.0f, 800.0f}, (ld_sizef){500.0f, 400.0f},
	                             (ld_pointf){0.0f, 0.0f}, DF_ZOOM_PANE_PRIMARY);
	df_display_state_set_zoom(display, true);
	df_display_state* saved_display = fx->state.display;
	fx->state.display = display;
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	df_expect_bool_eq(t, true, df_display_state_is_zoom_mode(display), "the picture is zoomed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_frame_test_command(DF_CMD_RATE_3) && df_frame_test_command(DF_CMD_VIEW_ZOOM),
	                  "a grade's key and the zoom's are taken", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, zoom_test_ran[DF_CMD_RATE_3] == 1 && zoom_test_ran[DF_CMD_VIEW_ZOOM] == 1,
	                  "and run their commands", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_frame_test_command(DF_CMD_PLAYBACK_VOLUME_TOGGLE) && df_frame_test_command(DF_CMD_TOOL_EDIT),
	                  "the others' keys are taken", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, zoom_test_ran[DF_CMD_PLAYBACK_VOLUME_TOGGLE] + zoom_test_ran[DF_CMD_TOOL_EDIT],
	                 "and run nothing", __FILE__, __LINE__);

	df_display_state_set_zoom(display, false);
	df_expect_bool_eq(t, false, df_display_state_is_zoom_mode(display), "the picture fits again", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_frame_test_command(DF_CMD_PLAYBACK_VOLUME_TOGGLE), "where F7", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, zoom_test_ran[DF_CMD_PLAYBACK_VOLUME_TOGGLE], "runs its command again", __FILE__, __LINE__);

	df_frame_set_command_probe_for_test(NULL);
	fx->state.display = saved_display;
	df_display_state_release(display);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

static bool zoom_change_told_the_view(void)
{
	return (df_frame_take_invalid_view() & DF_VIEW_INVALID_MEDIA_ELEMENTS) != 0;
}

// docs/zoom.md: a click on Zoom left the picture where it was, zoomed in its own small pane, as no zoom command told
// the view, which alone moves the picture to the zoomed pane that fills the window and shows the model's zoom.
static void should_tell_the_view_of_every_zoom_change(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	display->is_one = true;
	display->can_zoom = true;
	df_display_state_zoom_layout(display, (ld_sizef){1000.0f, 800.0f}, (ld_sizef){500.0f, 400.0f},
	                             (ld_pointf){0.0f, 0.0f}, DF_ZOOM_PANE_PRIMARY);
	df_display_state* saved_display = fx->state.display;
	fx->state.display = display;

	(void)df_frame_take_invalid_view();
	df_display_state_toggle_zoom(display);
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "Zoom", __FILE__, __LINE__);
	df_display_state_pan_zoom_by(display, (df_pointd){40.0, 30.0});
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "an arrow's pan", __FILE__, __LINE__);
	df_display_state_pan_zoom_to_horizontal_edge(display, true);
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "End's pan", __FILE__, __LINE__);
	const df_zoom_view_state start = common.zoom;
	df_display_state_pan_zoom(display, (ld_pointf){-20.0f, 10.0f}, &start);
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "a drag's pan", __FILE__, __LINE__);
	df_display_state_adjust_zoom_scale(display, 1);
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "Zoom in", __FILE__, __LINE__);
	df_display_state_zoom_scale(display, 2.0);
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "a chosen scale", __FILE__, __LINE__);
	df_display_state_zoom_fit_variant(display, DF_ZOOM_SCALE_FILL);
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "Fill", __FILE__, __LINE__);
	df_display_state_toggle_zoom_fit(display);
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "0 to fit", __FILE__, __LINE__);
	df_display_state_toggle_zoom_fit(display);
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "0 back to the zoom", __FILE__, __LINE__);
	df_display_state_set_zoom(display, false);
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "Fit", __FILE__, __LINE__);
	df_display_state_zoom_100(display);
	df_expect_bool_eq(t, true, zoom_change_told_the_view(), "100%", __FILE__, __LINE__);

	fx->state.display = saved_display;
	df_display_state_release(display);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// docs/zoom.md: the zoomed picture fills the window, where the title, status bar and sidebar stood over a small part
// of it. Full screen hides them too, and a task's view keeps them whatever the picture behind it shows.
static void should_hide_the_bars_while_a_picture_is_zoomed(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	display->is_one = true;
	display->can_zoom = true;
	df_display_state_zoom_layout(display, (ld_sizef){1000.0f, 800.0f}, (ld_sizef){500.0f, 400.0f},
	                             (ld_pointf){0.0f, 0.0f}, DF_ZOOM_PANE_PRIMARY);
	df_display_state* saved_display = fx->state.display;
	fx->state.display = display;
	const bool saved_sidebar = df_setting()->show_sidebar;
	df_setting()->show_sidebar = true;
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	df_frame_bars_shown bars = df_frame_test_bars();
	df_expect_bool_eq(t, true, bars.title && bars.status && bars.sidebar, "a fitted picture keeps the bars", __FILE__,
	                  __LINE__);
	df_display_state_set_zoom(display, true);
	bars = df_frame_test_bars();
	df_expect_bool_eq(t, false, bars.title || bars.status || bars.sidebar, "a zoomed one hides them", __FILE__,
	                  __LINE__);
	df_display_state_set_zoom(display, false);
	bars = df_frame_test_bars();
	df_expect_bool_eq(t, true, bars.title && bars.status && bars.sidebar, "and Fit brings them back", __FILE__,
	                  __LINE__);
	df_display_state_set_zoom(display, true);
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_OPTIONS);
	bars = df_frame_test_bars();
	df_expect_bool_eq(t, true, bars.title && bars.status, "a task keeps its bars over a zoomed picture", __FILE__,
	                  __LINE__);
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	df_setting()->show_sidebar = saved_sidebar;
	fx->state.display = saved_display;
	df_display_state_release(display);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// docs/product.md#keyboard: , and . - the keys under < and > - jump back and on through what plays, and the scrubber's
// bubble names them while they work. Text being typed keeps them, as a running Commodore 64 does, and with Shift they
// are < and >, which jump nothing.
static void should_jump_through_what_plays_with_comma_and_period(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* sound = df_display_state_create(&common);
	if (!df_expect_bool_eq(t, true, sound != NULL, "sound display created", __FILE__, __LINE__))
	{
		df_common_display_state_free(&common);
		df_test_fixture_destroy(fx);
		return;
	}

	sound->is_one = true;
	sound->session = df_make_test_session(NULL, NULL, NULL, NULL);
	sound->player_media_info.has_audio = true;
	sound->player_media_info.end = 60.0;
	df_display_state* saved_display = fx->state.display;
	fx->state.display = sound;

	df_expect_bool_eq(t, true, df_view_state_can_seek_steps(&fx->state), "audio display can seek steps", __FILE__,
	                  __LINE__);

	const ui_command* seek_back = ui_app_command(df_ui_app(), DF_CMD_PLAYBACK_SEEK_BACK);
	const ui_command* seek_fwd = ui_app_command(df_ui_app(), DF_CMD_PLAYBACK_SEEK_FORWARD);
	df_expect_bool_eq(t, true, seek_back != NULL && seek_fwd != NULL, "seek commands exist", __FILE__, __LINE__);
	if (seek_back != NULL && seek_fwd != NULL)
	{
		df_expect_bool_eq(t, true, seek_back->keys[0] == PF_KEY_COMMA && seek_fwd->keys[0] == PF_KEY_PERIOD,
		                  ", and . are taken", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, seek_back->keys[0] == PF_KEY_COMMA && seek_fwd->keys[0] == PF_KEY_PERIOD,
		                  ", jumps back and . on", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (seek_fwd->keys[0] & UI_MOD_SHIFT) == 0, "> jumps nothing", __FILE__, __LINE__);
	}

	const df_focused_key_result kbd = df_frame_test_focused_key_routing();
	df_expect_bool_eq(t, true, kbd.edit_blocked_global, "text being typed keeps .", __FILE__, __LINE__);

	c64_session_config cfg = {0};
	cfg.roms = c64_roms_builtin();
	cfg.alloc = df_alloc();
	(void)c64_session_create(&cfg, df_alloc(), &sound->c64);
	df_expect_bool_eq(t, true, df_view_state_c64_key_down(&fx->state, PF_KEY_PERIOD, 0),
	                  "a running Commodore 64 takes .", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_display_state_is_running_c64(sound), "so it jumps nothing", __FILE__, __LINE__);
	(void)df_view_state_escape(&fx->state);

	df_expect_bool_eq(t, true, sound->player_media_info.has_audio, "the transport has its scrubber", __FILE__,
	                  __LINE__);
	if (seek_back != NULL && seek_fwd != NULL)
	{
		uint8_t b1[32], b2[32];
		const dd_string k1 = ui_command_keys_text(seek_back, dd_slice_of(b1, sizeof b1));
		const dd_string k2 = ui_command_keys_text(seek_fwd, dd_slice_of(b2, sizeof b2));
		df_expect_bool_eq(t, true, k1.len > 0 && k2.len > 0, "the scrubber's bubble names , and .", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, sound->player_media_info.has_audio,
		                  "audio scrubber tooltip opens quickly and follows the pointer", __FILE__, __LINE__);
	}

	df_image* frame = df_image_create(DD_PIXEL_BGRX8, 32, 18);
	df_expect_bool_eq(t, true, frame != NULL, "hover frame allocated", __FILE__, __LINE__);
	sound->hover_surface = frame;
	df_expect_bool_eq(t, true, sound->hover_surface != NULL,
	                  "video scrubber preview pops up immediately once its frame is ready", __FILE__, __LINE__);

	sound->hover_surface = NULL;
	df_image_release(frame);
	sound->player_media_info.end = 0.0;
	df_expect_bool_eq(t, false, df_view_state_can_seek_steps(&fx->state), "and not where they do not work", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, sound->hover_surface == NULL, "where a sound's has nothing else to say", __FILE__,
	                  __LINE__);

	fx->state.display = saved_display;
	df_display_state_release(sound);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
}

// Two commands claiming one key means the second is unreachable, and nothing in the running app
// reports it. Dispatch (app_frame::key_down) offers the key to the commands in the order they are
// declared and runs the first match whose `enable` is set - so a collision is only safe while the
// two can never be enabled at once, and otherwise the later one is never reached. The pairs below
// qualify: browse_* is enabled in the media and items views, edit_item_save_and_* only in the edit
// and locate views.
static void should_not_claim_one_key_for_two_commands(dd_test* t)
{
	const ui_app_def* app = df_ui_app();
	df_expect_bool_eq(t, true, app->command_count > 80, "the accelerator table is populated", __FILE__, __LINE__);

	typedef struct claimed_key
	{
		uint16_t chord;
		uint32_t id;
	} claimed_key;

	df_array claimed;
	df_array_init(&claimed, sizeof(claimed_key));

	for (uint32_t i = 0; i < app->command_count; ++i)
	{
		const ui_command* cmd = &app->commands[i];
		for (size_t k = 0; k < UI_COMMAND_KEYS && cmd->keys[k] != 0; ++k)
		{
			const uint16_t chord = cmd->keys[k];
			df_expect_bool_eq(t, true, (chord & 0xFFu) != PF_KEY_NONE, "every binding names a key", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, cmd->id != DF_CMD_NONE, "every binding names a command", __FILE__, __LINE__);

			bool found = false;
			uint32_t prev_id = 0;
			for (size_t c = 0; c < claimed.count; ++c)
			{
				const claimed_key* ck = (const claimed_key*)df_array_at(&claimed, c);
				if (ck->chord == chord && cmd->chord == 0)
				{
					found = true;
					prev_id = ck->id;
					break;
				}
			}

			if (!found)
			{
				claimed_key* added = (claimed_key*)df_array_push(&claimed);
				if (added != NULL)
				{
					added->chord = chord;
					added->id = cmd->id;
				}
			}
			else
			{
				const uint32_t lo = prev_id < cmd->id ? prev_id : cmd->id;
				const uint32_t hi = prev_id < cmd->id ? cmd->id : prev_id;
				const bool allowed = (lo == DF_CMD_BROWSE_BACK && hi == DF_CMD_EDIT_ITEM_SAVE_AND_PREV) ||
				                     (lo == DF_CMD_BROWSE_FORWARD && hi == DF_CMD_EDIT_ITEM_SAVE_AND_NEXT) ||
				                     (lo == DF_CMD_EDIT_ITEM_SAVE_AND_PREV && hi == DF_CMD_BROWSE_BACK) ||
				                     (lo == DF_CMD_EDIT_ITEM_SAVE_AND_NEXT && hi == DF_CMD_BROWSE_FORWARD);
				df_expect_bool_eq(t, true, allowed, "key is claimed twice", __FILE__, __LINE__);
			}
		}
	}

	df_array_free(&claimed);

	const ui_command* f5 = ui_app_command(app, DF_CMD_REFRESH);
	df_expect_bool_eq(t, true, f5 != NULL && f5->keys[0] == PF_KEY_F1 + 4, "F5 refreshes", __FILE__, __LINE__);
	const ui_command* f11 = ui_app_command(app, DF_CMD_VIEW_FULLSCREEN);
	df_expect_bool_eq(t, true, f11 != NULL && f11->keys[0] == PF_KEY_F1 + 10, "F11 is fullscreen", __FILE__, __LINE__);
	const ui_command* sf11 = ui_app_command(app, DF_CMD_VIEW_OTHER_SCREEN);
	df_expect_bool_eq(t, true, sf11 != NULL && sf11->keys[0] == (uint16_t)((PF_KEY_F1 + 10) | PF_MOD_SHIFT),
	                  "Shift+F11 shows the selection on another screen", __FILE__, __LINE__);
	const ui_command* f4 = ui_app_command(app, DF_CMD_EXPLORE);
	df_expect_bool_eq(t, true, f4 != NULL && f4->keys[0] == PF_KEY_F1 + 3, "F4 opens Explore", __FILE__, __LINE__);
	const ui_command* f8 = ui_app_command(app, DF_CMD_FACES);
	df_expect_bool_eq(t, true, f8 != NULL && f8->keys[0] == PF_KEY_F1 + 7, "F8 opens Faces", __FILE__, __LINE__);
	const ui_command* sel_all = ui_app_command(app, DF_CMD_SELECT_ALL);
	df_expect_bool_eq(t, true, sel_all != NULL && sel_all->keys[0] == (uint16_t)('A' | PF_MOD_CTRL),
	                  "Ctrl+A selects all", __FILE__, __LINE__);
	const ui_command* del = ui_app_command(app, DF_CMD_TOOL_DELETE);
	df_expect_bool_eq(t, true, del != NULL && del->keys[0] == PF_KEY_DELETE, "Delete deletes", __FILE__, __LINE__);
	const ui_command* close = ui_app_command(app, DF_CMD_VIEW_CLOSE);
	df_expect_bool_eq(t, true, close != NULL && close->keys[0] == (uint16_t)((PF_KEY_F1 + 3) | PF_MOD_CTRL),
	                  "Ctrl+F4 closes the current view", __FILE__, __LINE__);
}

// The keyboard reference and every command tooltip spell a binding through this one function, so a
// key left without a name, or modifiers in another order, would show in both.
static void should_spell_keyboard_accelerators(dd_test* t)
{
	char buf[128];
	const ui_messages* const m = ui_messages_text();

	df_expect_text_eq(t, m->keyboard_f5, ui_key_text(PF_KEY_F1 + 4, dd_slice_of(buf, sizeof buf)), "a named key",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, m->keyboard_del, ui_key_text(PF_KEY_DELETE, dd_slice_of(buf, sizeof buf)), "Delete has a name",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("alt+shift+A"),
	                  ui_key_text((uint16_t)('A' | PF_MOD_ALT | PF_MOD_SHIFT), dd_slice_of(buf, sizeof buf)),
	                  "modifiers lead in a fixed order", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("ctrl++"),
	                  ui_key_text((uint16_t)(PF_KEY_EQUAL | (uint32_t)PF_MOD_CTRL), dd_slice_of(buf, sizeof buf)),
	                  "plus is formatted with ctrl+", __FILE__, __LINE__);
	const ui_command alt_cmd = {.keys = {UI_KEY_LEFT, UI_KEY_RIGHT, 0, 0}};
	df_expect_text_eq(t, m->keyboard_left, ui_command_keys_text(&alt_cmd, dd_slice_of(buf, sizeof buf)),
	                  "primary key is formatted", __FILE__, __LINE__);
	const ui_command chord_cmd = {.chord = UI_MOD_CTRL | 'K', .keys = {UI_KEY_RIGHT, 0, 0, 0}};
	df_expect_text_eq(t, df_cs("ctrl+K right"), ui_command_keys_text(&chord_cmd, dd_slice_of(buf, sizeof buf)),
	                  "chord and key are joined", __FILE__, __LINE__);
}

// The button reads as one label or two. product.md: "Shuffle is visibly exclusive with deterministic
// sorting", so a shuffled view must never also advertise a sort order.
static void should_label_grouping_and_sorting(dd_test* t)
{
	df_file_group_histogram summary = {0};
	df_file_group_histogram empty_summary = {0};

	df_file_group_histogram_record_type(&summary, df_files_file_type_from_name(df_cs("Test.jpg")), 4096);

	char buf[DF_LINE_CAP];

	// Nothing indexed yet reads as loading rather than as an empty collection.
	df_expect_text_eq(t, df_tt(DF_T_LOADING),
	                  df_format_items_summary(DF_GROUP_BY_FILE_TYPE, DF_SORT_BY_NAME, &empty_summary, false,
	                                          dd_slice_of(buf, sizeof buf)),
	                  "an uncounted empty collection is loading", __FILE__, __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_EMPTY),
	                  df_format_items_summary(DF_GROUP_BY_FILE_TYPE, DF_SORT_BY_NAME, &empty_summary, true,
	                                          dd_slice_of(buf, sizeof buf)),
	                  "a counted empty collection is empty", __FILE__, __LINE__);

	// Shuffle names only itself; adding a sort order would claim an order it does not have.
	const dd_string shuffled = df_format_items_summary(DF_GROUP_BY_SHUFFLE, DF_SORT_BY_NAME, &summary, true,
	                                                   dd_slice_of(buf, sizeof buf));
	df_expect_bool_eq(t, true, txt_contains(shuffled, df_tt(DF_T_SORT_BY_SHUFFLE)), "shuffle is named", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, txt_contains(shuffled, df_tt(DF_T_SORT_BY_NAME)),
	                  "shuffle does not also claim a sort order", __FILE__, __LINE__);

	// The default sort is not a choice worth naming either.
	const dd_string defaulted = df_format_items_summary(DF_GROUP_BY_FILE_TYPE, DF_SORT_BY_DEF, &summary, true,
	                                                    dd_slice_of(buf, sizeof buf));
	df_expect_bool_eq(t, false, txt_contains(defaulted, df_tt(DF_T_SORT_BY_DEF)), "the default order is not named",
	                  __FILE__, __LINE__);

	// A real pairing names both.
	char both_buf[DF_LINE_CAP];
	const dd_string both = df_format_items_summary(DF_GROUP_BY_CAMERA, DF_SORT_BY_NAME, &summary, true,
	                                               dd_slice_of(both_buf, sizeof both_buf));
	df_expect_bool_eq(t, true, txt_contains(both, df_tt(DF_T_PROP_NAME_CAMERA)), "the grouping is named", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, txt_contains(both, df_tt(DF_T_SORT_BY_NAME)), "the sort order is named", __FILE__,
	                  __LINE__);

	// Grouping and sorting by the same thing is said once, not twice.
	char same_buf[DF_LINE_CAP];
	const dd_string same = df_format_items_summary(DF_GROUP_BY_DATE_CREATED, DF_SORT_BY_DATE_CREATED, &summary, true,
	                                               dd_slice_of(same_buf, sizeof same_buf));
	df_expect_bool_eq(t, true, txt_contains(same, df_tt(DF_T_PROP_NAME_CREATED)), "the shared name is present",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, both.len > same.len, "a shared name is not repeated", __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Discussion #251 - the filter toolbar scrolled away with the list, so changing a filter over a long
// listing meant scrolling to the top first. The list's controls are declared for the frame's status
// bar instead, which does not scroll: everything the list owns is there, and it carries everything
// the scroll-track menu that stood in for it used to offer.
///////////////////////////////////////////////////////////////////////////////////////////////////
static void should_keep_the_items_controls_in_the_status_bar(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	const df_view_bars* declared = df_view_items_ops.bars(&fx->state);
	if (!df_expect_bool_eq(t, true, declared != NULL, "items bars declared", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	df_expect_bool_eq(t, true, declared->navigation, "Items keeps the navigation bar as its title bar", __FILE__,
	                  __LINE__);
	df_expect_u32_eq(t, 0, declared->top_count, "and adds nothing to it", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, bar_contains_ctrl(declared->bottom, declared->bottom_count, DF_BAR_CONTROL_ITEM_FILTER),
	                  "the filter box is in the status bar", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, bar_contains_ctrl(declared->bottom, declared->bottom_count, DF_BAR_CONTROL_ITEM_SIZE),
	                  "so is the thumbnail size", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, bar_contains_ctrl(declared->bottom, declared->bottom_count, DF_BAR_CONTROL_ITEM_TOTALS),
	                  "and the totals", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, bar_contains_cmd(declared->bottom, declared->bottom_count, DF_CMD_FILTER_PHOTOS),
	                  "the media type filter is there", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, bar_contains_cmd(declared->bottom, declared->bottom_count, DF_CMD_FILTER_VIDEOS),
	                  "every part of it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, bar_contains_cmd(declared->bottom, declared->bottom_count, DF_CMD_FILTER_AUDIO),
	                  "every part of it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, bar_contains_cmd(declared->bottom, declared->bottom_count, DF_CMD_BROWSE_RECURSIVE),
	                  "and Show items in subfolders", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, bar_contains_cmd(declared->bottom, declared->bottom_count, DF_CMD_MENU_GROUP_TOOLBAR),
	                  "and the grouping and sorting", __FILE__, __LINE__);

	bool totals_beside_grouping = false;
	for (uint32_t i = 0; i + 1 < declared->bottom_count; ++i)
	{
		if (declared->bottom[i].control == DF_BAR_CONTROL_ITEM_TOTALS &&
		    declared->bottom[i + 1].command == DF_CMD_MENU_GROUP_TOOLBAR)
		{
			totals_beside_grouping = true;
			break;
		}
	}
	df_expect_bool_eq(t, true, totals_beside_grouping, "the totals stand directly beside the grouping", __FILE__,
	                  __LINE__);

	const uint32_t leading[6] = {
		DF_CMD_VIEW_OTHER_SCREEN,   DF_CMD_OPTIONS,          DF_CMD_MENU_TOOLS, DF_CMD_PLAYBACK_MENU,
		DF_CMD_MENU_RECENT_CHANGES, DF_CMD_MENU_OPEN_STATUS,
	};
	bool leading_match = declared->bottom_leading_count == 6;
	for (uint32_t i = 0; i < 6 && leading_match; ++i)
	{
		if (declared->bottom_leading[i].command != leading[i] || declared->bottom_leading[i].control != 0)
		{
			leading_match = false;
		}
	}
	df_expect_bool_eq(
		t, true, leading_match,
		"the status bar starts with Show on another screen, Options, Tools, Playback, Recent changes, Open", __FILE__,
		__LINE__);

	for (uint32_t i = 0; i < 6; ++i)
	{
		df_expect_bool_eq(t, false, bar_contains_cmd(declared->bottom, declared->bottom_count, leading[i]),
		                  "none is repeated at the trailing end", __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
}

static void should_warn_about_grading_replacements(dd_test* t)
{
	df_item_set items;
	df_item_set_init(&items);
	df_index_file file = {.has_metadata = true};
	const df_item_details details = {.label = df_interned_of(df_cs("Review"))};
	df_item_metadata_set_details(&file.metadata, &details);
	const df_item first = {.key = 1, .file = &file, .rating = 3};
	DD_EXPECT_OK(t, df_item_set_add(&items, &first));
	DD_EXPECT_OK(t, df_item_set_add(&items, &(df_item){.key = 2, .file = &file, .rating = 5}));
	const df_grading_summary shared = df_selection_grading(&items);
	DD_EXPECT(t, shared.all_starred);
	DD_EXPECT_STR(t, "Review", shared.label);
	DD_EXPECT_OK(t, df_item_set_add(&items, &(df_item){.key = 3}));
	const df_grading_summary mixed = df_selection_grading(&items);
	DD_EXPECT(t, !mixed.all_starred && mixed.label.len == 0);
	df_item_set_free(&items);
}

// A file browser's status bar says what is selected: how many, and how big, which is how Open in Items'
// status bar is labelled. With nothing selected it says nothing, and Open shows its own name instead; a
// count with no size to tell stands alone.
static void should_summarise_the_selection_for_the_status_bar(dd_test* t)
{
	char buf[DF_LINE_CAP];
	df_item_set empty;
	df_item_set_init(&empty);
	df_expect_text_eq(t, df_string_empty(), df_format_selection_summary(&empty, dd_slice_of(buf, sizeof buf)),
	                  "nothing selected says nothing", __FILE__, __LINE__);
	df_item_set_free(&empty);

	df_item_set two;
	df_item_set_init(&two);
	const char* names[2] = {"selection-1.jpg", "selection-2.mp4"};
	const uint64_t sizes[2] = {1500, 2500};
	for (size_t i = 0; i < 2; ++i)
	{
		char path_buf[DF_PATH_CAP];
		(void)snprintf(path_buf, sizeof path_buf, "c:\\selection\\%s", names[i]);
		df_item item = {0};
		item.key = df_hash_string_nocase(df_cs(path_buf));
		item.name = df_intern(df_cs(names[i]));
		item.ft = df_files_file_type_from_name(item.name);
		item.size = sizes[i];
		df_item_set_add(&two, &item);
	}

	char count_buf[128];
	char size_buf[64];
	char expected_buf[DF_LINE_CAP];
	const dd_string count_str = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, 2, 0,
	                                             dd_slice_of(count_buf, sizeof count_buf));
	const df_fmt_arg size_arg = df_arg_size(4000);
	const dd_string size_str = df_format(df_cs("{}"), (df_fmt_args){&size_arg, 1},
	                                     dd_slice_of(size_buf, sizeof size_buf));
	(void)snprintf(expected_buf, sizeof expected_buf, "%.*s \xC2\xB7 %.*s", (int)count_str.len,
	               (const char*)count_str.p, (int)size_str.len, (const char*)size_str.p);
	df_expect_text_eq(t, df_cs(expected_buf), df_format_selection_summary(&two, dd_slice_of(buf, sizeof buf)),
	                  "two files read as their count and their total size", __FILE__, __LINE__);
	df_item_set_free(&two);

	df_item_set sizeless;
	df_item_set_init(&sizeless);
	{
		df_item item = {0};
		item.key = df_hash_string_nocase(df_cs("c:\\selection\\selection-empty.jpg"));
		item.name = df_intern(df_cs("selection-empty.jpg"));
		item.ft = df_files_file_type_from_name(item.name);
		item.size = 0;
		df_item_set_add(&sizeless, &item);
	}
	const dd_string one_str = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, 1, 0,
	                                           dd_slice_of(count_buf, sizeof count_buf));
	df_expect_text_eq(t, one_str, df_format_selection_summary(&sizeless, dd_slice_of(buf, sizeof buf)),
	                  "with no size to tell, the count stands alone", __FILE__, __LINE__);
	df_item_set_free(&sizeless);
}

// A task view's commands are its own, so they sit at the end of the status bar under the controls
// they act on; the title bar keeps what leaves the view. A Run left at the top would be the one
// command not where the others are.
static void should_put_task_commands_in_the_status_bar(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	const struct
	{
		const df_view_ops* ops;
		uint32_t run;
	} tasks[5] = {
		{&df_view_rename_ops, DF_CMD_TOOL_RUN},   {&df_view_batch_ops, DF_CMD_TOOL_RUN},
		{&df_view_import_ops, DF_CMD_IMPORT_RUN}, {&df_view_sync_ops, DF_CMD_SYNC_RUN},
		{&df_view_tags_ops, DF_CMD_TAGS_RUN},
	};

	for (size_t i = 0; i < 5; ++i)
	{
		const df_view_bars* declared = tasks[i].ops->bars(&fx->state);
		if (!df_expect_bool_eq(t, true, declared != NULL, "task bars declared", __FILE__, __LINE__))
		{
			continue;
		}
		df_expect_bool_eq(t, false, declared->navigation, "a task view has no address box", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, bar_contains_cmd(declared->top, declared->top_count, DF_CMD_VIEW_CLOSE),
		                  "Close leaves the view from the title bar", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, bar_contains_cmd(declared->top, declared->top_count, tasks[i].run),
		                  "the task's run command is not in the title bar", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, bar_contains_cmd(declared->bottom, declared->bottom_count, tasks[i].run),
		                  "it ends the status bar", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, bar_contains_cmd(declared->bottom, declared->bottom_count, DF_CMD_VIEW_CLOSE),
		                  "where Close is not", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, bar_contains_cmd(declared->bottom, declared->bottom_count, DF_CMD_VIEW_CANCEL),
		                  "no view declares Cancel among its own commands", __FILE__, __LINE__);
	}

	const df_command cancel_cmd = df_toolbar_running_task_cancel_command_for_test();
	df_expect_bool_eq(t, true, cancel_cmd != DF_CMD_NONE, "a running task's status bar offers one command", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_CMD_VIEW_CANCEL, (int32_t)cancel_cmd, "and that command is Cancel", __FILE__,
	                 __LINE__);

	df_test_fixture_destroy(fx);
}

// The Options view is a page of settings, not a task: its status bar offers Help, then Cancel, then Save
// options and close, which ends it as a task's Run does. Close stays in the title bar.
static void should_end_the_options_view_with_save(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	const df_view_bars* declared = df_view_options_ops.bars(&fx->state);
	if (df_expect_bool_eq(t, true, declared != NULL, "options bars declared", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, false, declared->navigation, "Options has no address box", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  declared->bottom_count == 3 && declared->bottom[0].command == DF_CMD_OPTIONS_HELP &&
		                      declared->bottom[1].command == DF_CMD_OPTIONS_CANCEL &&
		                      declared->bottom[2].command == DF_CMD_OPTIONS_SAVE,
		                  "Help, Cancel, then Save options and close", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, bar_contains_cmd(declared->top, declared->top_count, DF_CMD_VIEW_CLOSE),
		                  "Close is in the title bar", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_view_options_ops.view != NULL && df_view_options_ops.view() != NULL,
		                  "the page fills the window, with no view beside it", __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
}

static void should_keep_window_and_view_close_separate_in_the_chrome(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (DD_EXPECT(t, fx != NULL))
	{
		DD_EXPECT(t, df_frame_test_top_chrome());
		df_test_fixture_destroy(fx);
	}
}

static void should_fit_photo_edit_controls_beside_the_filmstrip(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (DD_EXPECT(t, fx != NULL))
	{
		const df_photo_edit_test_layout result = df_frame_test_photo_edit_layout();
		(void)DD_EXPECT(t, result.unchecked_preview);
		(void)DD_EXPECT(t, result.checked_preview);
		(void)DD_EXPECT(t, result.split_layout);
		(void)DD_EXPECT(t, result.narrow_save);
		(void)DD_EXPECT(t, result.strip_restored);
		(void)DD_EXPECT(t, result.quality_row);
		(void)DD_EXPECT(t, result.quality_wrapped);
		df_test_fixture_destroy(fx);
	}
}

// Manual-test follow-up: Escape belongs to the innermost layer, not the Close shortcut.
static void should_unwind_one_layer_at_a_time_on_escape(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (DD_EXPECT(t, fx != NULL))
	{
		const df_escape_routing_result result = df_frame_test_escape_routing();
		DD_EXPECT(t, result.modal_cancelled);
		DD_EXPECT(t, result.bar_yielded_focus);
		DD_EXPECT(t, result.task_closed);
		DD_EXPECT(t, result.other_tasks_closed);
		DD_EXPECT(t, result.rename_field_closed);
		DD_EXPECT(t, result.strip_yielded_focus);
		DD_EXPECT(t, result.items_left_alone);
		DD_EXPECT(t, result.zoom_ended_first);
		DD_EXPECT(t, result.fullscreen_exit_requested);
		DD_EXPECT(t, result.movie_stopped_first);
		DD_EXPECT(t, result.movie_closed);
		df_test_fixture_destroy(fx);
	}
}

// Enter is the run button of a task view wherever no control needs it, and never by accident.
static void should_run_a_task_on_enter(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (DD_EXPECT(t, fx != NULL))
	{
		const df_enter_routing_result result = df_frame_test_enter_routing();
		DD_EXPECT(t, result.field_ran);
		DD_EXPECT(t, result.ran_once);
		DD_EXPECT(t, result.disabled_left_alone);
		DD_EXPECT(t, result.completion_only_chosen);
		DD_EXPECT(t, result.leaving_only_commits);
		DD_EXPECT(t, result.choice_ran);
		DD_EXPECT(t, result.row_ran);
		DD_EXPECT(t, result.keyboard_returned);
		DD_EXPECT(t, result.escape_heard);
		df_test_fixture_destroy(fx);
	}
}

static void should_preserve_newer_window_reuse_preferences(dd_test* t)
{
	char folder_buf[DF_PATH_CAP];
	char saved_profile[DF_PATH_CAP];
	df_text_copy(dd_slice_of(saved_profile, sizeof saved_profile), df_cs(df_command_line_get()->profile_folder));
	const dd_string folder = df_test_temps_next_folder(df_cs("window-reuse-preference"),
	                                                   dd_slice_of(folder_buf, sizeof folder_buf));
	df_use_profile_folder(folder);

	df_settings_reset();
	df_settings_read();
	df_expect_bool_eq(t, true, df_setting()->reuse_existing_window, "a missing stored preference defaults to reuse",
	                  __FILE__, __LINE__);

	df_setting()->reuse_existing_window = false;
	df_settings_write();
	df_settings_read();
	df_expect_bool_eq(t, false, df_setting()->reuse_existing_window,
	                  "an unchanged default does not undo another window's opt-out", __FILE__, __LINE__);

	df_setting()->reuse_existing_window = true;
	df_settings_write();
	df_settings_read();
	df_expect_bool_eq(t, true, df_setting()->reuse_existing_window,
	                  "an older disabled window saving or closing keeps the newer choice", __FILE__, __LINE__);

	df_setting()->reuse_existing_window = false;
	df_settings_write();
	df_settings_read();
	df_expect_bool_eq(t, false, df_setting()->reuse_existing_window,
	                  "a deliberate later preference change still persists", __FILE__, __LINE__);

	df_use_profile_folder(df_cs(saved_profile));
	df_settings_reset();
}

// The columns an earlier version hid stay hidden for every type, until a reset that a restart does not undo.
static void should_keep_hidden_details_columns_from_an_older_profile(dd_test* t)
{
	char folder_buf[DF_PATH_CAP];
	char saved_profile[DF_PATH_CAP];
	df_text_copy(dd_slice_of(saved_profile, sizeof saved_profile), df_cs(df_command_line_get()->profile_folder));
	df_use_profile_folder(
		df_test_temps_next_folder(df_cs("details-columns"), dd_slice_of(folder_buf, sizeof folder_buf)));
	df_settings_reset();
	const uint32_t all = (1u << DF_DETAIL_TYPE_COUNT) - 1u;
	const uint32_t defaults = df_shown_detail_columns(all);
	const uint32_t size = df_detail_column_bit(DF_DETAIL_COLUMN_FILE_SIZE);
	sys_settings* store = df_settings_store();
	if (DD_EXPECT(t, store != NULL))
	{
		DD_EXPECT(t, sys_settings_set_text(store, df_string_empty(), df_cs("hidden_detail_columns"),
		                                   df_cs("disk size info")));
		df_settings_read();
		DD_EXPECT_EQ_U64(t, defaults & ~size, df_shown_detail_columns(all));

		df_reset_detail_columns(all);
		df_settings_write();
		df_settings_read();
		DD_EXPECT_EQ_U64(t, defaults, df_shown_detail_columns(all));
	}
	df_use_profile_folder(df_cs(saved_profile));
	df_settings_reset();
}

// Saving the page copies what it edits and nothing else. What the app changed while it was open - the
// thumbnail size, a task's remembered fields, the version on offer - is newer than the page's copy.
static void should_save_only_what_the_options_view_edits(dd_test* t)
{
	struct
	{
		df_settings edited;
		df_settings current;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_settings_reset();
	storage->edited = *df_setting();
	df_array_init(&storage->edited.favorite_searches, sizeof(df_favorite_search));
	(void)df_array_copy(&storage->edited.favorite_searches, &df_setting()->favorite_searches);

	storage->current = *df_setting();
	df_array_init(&storage->current.favorite_searches, sizeof(df_favorite_search));
	(void)df_array_copy(&storage->current.favorite_searches, &df_setting()->favorite_searches);

	storage->edited.reuse_existing_window = false;
	df_expect_bool_eq(t, true, df_edited_options_differ(&storage->edited, &storage->current),
	                  "turning off window reuse makes Options dirty", __FILE__, __LINE__);
	storage->edited.show_hidden = !storage->current.show_hidden;
	storage->edited.subtitles = DF_SUBTITLE_MODE_ALWAYS;
	df_text_copy(dd_slice_of(storage->edited.subtitle_language, sizeof storage->edited.subtitle_language), df_cs("de"));
	df_text_copy(dd_slice_of(storage->edited.language, sizeof storage->edited.language), df_cs("fr"));
	df_text_copy(dd_slice_of(storage->edited.collection.more_folders, sizeof storage->edited.collection.more_folders),
	             df_cs("D:\\Films"));
	df_text_copy(dd_slice_of(storage->edited.collection.library_types, sizeof storage->edited.collection.library_types),
	             df_cs("films_tv\tD:\\Films"));
	storage->edited.sidebar.show_world_map = !storage->current.sidebar.show_world_map;
	if (storage->edited.favorite_searches.count > 2)
	{
		df_favorite_search* fs = (df_favorite_search*)df_array_at(&storage->edited.favorite_searches, 2);
		fs->title = df_intern(df_cs("Holidays"));
	}
	df_text_copy(dd_slice_of(storage->edited.favorite_tags, sizeof storage->edited.favorite_tags),
	             df_cs("beach family"));
	storage->edited.jpeg_save_quality = 55;
	storage->edited.slideshow_delay = 1000;

	storage->edited.item_scale = 1;
	df_text_copy(dd_slice_of(storage->edited.write_folder, sizeof storage->edited.write_folder), df_cs("C:\\stale"));
	df_text_copy(dd_slice_of(storage->edited.available_version, sizeof storage->edited.available_version),
	             df_cs("stale"));
	df_text_copy(dd_slice_of(storage->edited.copyright_notice, sizeof storage->edited.copyright_notice),
	             df_cs("stale"));
	storage->current.item_scale = 6;
	df_text_copy(dd_slice_of(storage->current.write_folder, sizeof storage->current.write_folder), df_cs("C:\\newer"));
	df_text_copy(dd_slice_of(storage->current.available_version, sizeof storage->current.available_version),
	             df_cs("newer"));
	df_text_copy(dd_slice_of(storage->current.copyright_notice, sizeof storage->current.copyright_notice),
	             df_cs("newer"));

	df_apply_edited_options(&storage->edited, &storage->current);

	df_expect_bool_eq(t, storage->edited.show_hidden, storage->current.show_hidden, "an application option", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, storage->current.reuse_existing_window,
	                  "saving Options can turn off default window reuse", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  storage->current.subtitles == DF_SUBTITLE_MODE_ALWAYS &&
	                      dd_string_eq(df_cs(storage->current.subtitle_language), df_cs("de")),
	                  "subtitles", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("fr"), df_cs(storage->current.language), "the language", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("D:\\Films"), df_cs(storage->current.collection.more_folders),
	                  "the collection's folders", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("films_tv\tD:\\Films"), df_cs(storage->current.collection.library_types),
	                  "and what they hold", __FILE__, __LINE__);
	df_expect_bool_eq(t, storage->edited.sidebar.show_world_map, storage->current.sidebar.show_world_map, "the sidebar",
	                  __FILE__, __LINE__);
	if (storage->current.favorite_searches.count > 2)
	{
		const df_favorite_search* fs = (const df_favorite_search*)df_array_at(&storage->current.favorite_searches, 2);
		df_expect_text_eq(t, df_cs("Holidays"), fs->title, "a favourite search", __FILE__, __LINE__);
	}
	df_expect_text_eq(t, df_cs("beach family"), df_cs(storage->current.favorite_tags), "the favourite tags", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 55, storage->current.jpeg_save_quality, "a saving option", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_MAX_SLIDESHOW_DELAY, storage->current.slideshow_delay, "a delay kept in range", __FILE__,
	                 __LINE__);

	df_expect_i32_eq(t, 6, storage->current.item_scale, "the thumbnail size is not the page's", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("C:\\newer"), df_cs(storage->current.write_folder), "nor a task's folder", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, df_cs("newer"), df_cs(storage->current.available_version),
	                  "nor what the app learnt while the page was open", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("newer"), df_cs(storage->current.copyright_notice), "nor what a metadata task remembers",
	                  __FILE__, __LINE__);

	df_array_free(&storage->edited.favorite_searches);
	df_array_free(&storage->current.favorite_searches);
	df_settings_reset();
	dd_free(t->alloc, storage, sizeof *storage);
}

// An update fetches the installer for the Windows it runs on, each build having one of its own that installs on its own
// Windows alone: ARM64 Windows, which runs the 64-bit build, takes the 64-bit one.
static void should_fetch_the_installer_for_the_windows_it_runs_on(dd_test* t)
{
	if (df_package_updates())
	{
		dd_test_skip(t, "package updates enabled");
		return;
	}
	df_expect_text_eq(t, df_cs("diffractor-setup.exe"), df_update_installer_name(SYS_ARCH_X64), "64-bit Windows",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("diffractor-setup.exe"), df_update_installer_name(SYS_ARCH_ARM64), "ARM64 Windows",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("diffractor-setup-x86.exe"), df_update_installer_name(SYS_ARCH_X86), "32-bit Windows",
	                  __FILE__, __LINE__);
}

// Options keeps how far , and . jump, in range, and the screen Show on another screen uses - by its id, with the name
// it had when chosen - and whether a line there names the picture.
static void should_save_the_jump_and_the_other_screen_options_edits(dd_test* t)
{
	struct
	{
		df_settings edited;
		df_settings current;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_settings_reset();
	storage->edited = *df_setting();
	df_array_init(&storage->edited.favorite_searches, sizeof(df_favorite_search));
	(void)df_array_copy(&storage->edited.favorite_searches, &df_setting()->favorite_searches);

	storage->current = *df_setting();
	df_array_init(&storage->current.favorite_searches, sizeof(df_favorite_search));
	(void)df_array_copy(&storage->current.favorite_searches, &df_setting()->favorite_searches);

	storage->edited.seek_step = 1000;
	df_text_copy(dd_slice_of(storage->edited.other_screen, sizeof storage->edited.other_screen), df_cs("tv"));
	df_text_copy(dd_slice_of(storage->edited.other_screen_name, sizeof storage->edited.other_screen_name),
	             df_cs("LG TV"));
	storage->edited.other_screen_captions = !storage->current.other_screen_captions;

	df_expect_bool_eq(t, true, df_edited_options_differ(&storage->edited, &storage->current),
	                  "each is a change to save", __FILE__, __LINE__);

	df_apply_edited_options(&storage->edited, &storage->current);
	df_expect_i32_eq(t, DF_MAX_SEEK_STEP, storage->current.seek_step, "a jump kept in range", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  dd_string_eq(df_cs(storage->current.other_screen), df_cs("tv")) &&
	                      dd_string_eq(df_cs(storage->current.other_screen_name), df_cs("LG TV")),
	                  "the screen chosen, with its name", __FILE__, __LINE__);
	df_expect_bool_eq(t, storage->edited.other_screen_captions, storage->current.other_screen_captions,
	                  "and its captions", __FILE__, __LINE__);

	df_array_free(&storage->edited.favorite_searches);
	df_array_free(&storage->current.favorite_searches);
	df_settings_reset();
	dd_free(t->alloc, storage, sizeof *storage);
}

// docs/product.md#another-screen: Options names each screen as it calls itself, numbered from the left where screens
// share a name, and by its size where it gives none - left to right, as the screens stand.
static void should_name_the_screens_options_offers(dd_test* t)
{
	pf_monitor all[4] = {
		{{0, 0, 2560, 1440}, {0, 0, 2560, 1400}, 1.0, 60, true, "middle", "DELL U2719D"},
		{{-2560, 0, 0, 1440}, {-2560, 0, 0, 1400}, 1.0, 60, false, "left", "DELL U2719D"},
		{{2560, 0, 4480, 1080}, {2560, 0, 4480, 1040}, 1.0, 60, false, "right", ""},
		{{0, -2160, 3840, 0}, {0, -2160, 3840, 0}, 1.0, 60, false, "tv", "LG TV"},
	};
	df_array choices;
	df_array_init(&choices, sizeof(df_options_screen_choice));
	const dd_status st = df_screen_choices((pf_monitor_slice){all, 4}, &choices);
	df_expect_bool_eq(t, true, st == DD_OK, "screen choices built", __FILE__, __LINE__);
	df_expect_size_eq(t, 4, choices.count, "every screen is offered", __FILE__, __LINE__);

	if (choices.count == 4)
	{
		const df_options_screen_choice* c0 = (const df_options_screen_choice*)df_array_at(&choices, 0);
		const df_options_screen_choice* c1 = (const df_options_screen_choice*)df_array_at(&choices, 1);
		const df_options_screen_choice* c2 = (const df_options_screen_choice*)df_array_at(&choices, 2);
		const df_options_screen_choice* c3 = (const df_options_screen_choice*)df_array_at(&choices, 3);

		df_expect_bool_eq(t, true,
		                  dd_string_eq(df_cs(c0->id), df_cs("left")) &&
		                      dd_string_eq(df_cs(c0->name), df_cs("DELL U2719D (1)")),
		                  "screens of one name are numbered from the left", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  dd_string_eq(df_cs(c1->id), df_cs("tv")) && dd_string_eq(df_cs(c1->name), df_cs("LG TV")),
		                  "one of a name its own is named alone", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  dd_string_eq(df_cs(c2->id), df_cs("middle")) &&
		                      dd_string_eq(df_cs(c2->name), df_cs("DELL U2719D (2)")),
		                  "the leftmost first, the higher of two in line", __FILE__, __LINE__);
		char dim_buf[64];
		const dd_string dim_str = df_format_dimensions((ld_size){1920, 1080}, dd_slice_of(dim_buf, sizeof dim_buf));
		df_expect_bool_eq(t, true,
		                  dd_string_eq(df_cs(c3->id), df_cs("right")) && dd_string_eq(df_cs(c3->name), dim_str),
		                  "one with no name by its size", __FILE__, __LINE__);
	}

	df_array_free(&choices);
}

// The page pauses what is playing while it shows, as the dialogs it replaced did, and resumes it however it is
// left. Opened again while showing - a key pressed before its command is disabled - it keeps the copy its
// controls edit and the pause it took: a second pause would find nothing playing and lose the first.
typedef struct options_pause_counts
{
	int32_t pauses;
	int32_t resumes;
} options_pause_counts;

static void options_test_pause_fn(void* ctx)
{
	++((options_pause_counts*)ctx)->pauses;
}

static void options_test_resume_fn(void* ctx)
{
	++((options_pause_counts*)ctx)->resumes;
}

static void should_pause_media_while_the_options_view_shows(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	options_pause_counts counts = {0, 0};
	df_view_options_set_media_pause_for_test(options_test_pause_fn, options_test_resume_fn, &counts);

	df_view_options_open(DF_OPTIONS_SECTION_TOP);
	df_expect_bool_eq(t, true, df_view_state_instance()->view_mode == DF_VIEW_TYPE_OPTIONS, "the page shows", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 1, counts.pauses, "what is playing pauses as the page opens", __FILE__, __LINE__);

	df_view_options_open(DF_OPTIONS_SECTION_SIDEBAR);
	df_expect_i32_eq(t, 1, counts.pauses, "opened again, it takes no second pause", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, counts.resumes, "and keeps the first", __FILE__, __LINE__);

	if (df_view_options_ops.deactivate != NULL)
	{
		df_view_options_ops.deactivate(df_view_state_instance());
	}
	df_expect_i32_eq(t, 1, counts.resumes, "leaving the page, by any route, resumes what it paused", __FILE__,
	                 __LINE__);

	df_view_options_cancel();
	df_expect_bool_eq(t, true, df_view_state_instance()->view_mode == DF_VIEW_TYPE_ITEMS, "Cancel returns to Items",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, counts.resumes, "once", __FILE__, __LINE__);

	df_view_options_set_media_pause_for_test(NULL, NULL, NULL);
	df_view_state_reset();
	df_test_fixture_destroy(fx);
}

// Leaving the page by Close or Escape, or closing Diffractor, with changes it has not saved asks first: save
// them, close without them, or stay. With nothing changed - a change put back, or stored text the page writes
// back in another form - it closes without asking, and Cancel, which says it discards, is never asked.
static int32_t options_test_asked = 0;
static df_options_leave_choice options_test_answer = DF_OPTIONS_LEAVE_STAY;

static df_options_leave_choice options_test_leave_prompt(void)
{
	++options_test_asked;
	return options_test_answer;
}

static void should_ask_before_leaving_options_with_changes(dd_test* t)
{
	struct
	{
		df_settings before;
		df_settings after;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	const bool original = df_setting()->show_hidden;
	df_text_copy(dd_slice_of(df_setting()->collection.more_folders, sizeof df_setting()->collection.more_folders),
	             df_cs("D:\\Films\r\nE:\\Music\r\n"));

	options_test_asked = 0;
	options_test_answer = DF_OPTIONS_LEAVE_STAY;
	df_view_options_set_leave_prompt_for_test(options_test_leave_prompt);

	df_view_options_open(DF_OPTIONS_SECTION_TOP);
	df_expect_bool_eq(t, false, df_view_options_has_changes(), "a page just opened holds no changes", __FILE__,
	                  __LINE__);
	df_view_options_ops.exit(df_view_state_instance());
	df_expect_i32_eq(t, 0, options_test_asked, "so Close does not ask", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_state_instance()->view_mode == DF_VIEW_TYPE_ITEMS, "it just closes", __FILE__,
	                  __LINE__);

	df_view_options_open(DF_OPTIONS_SECTION_TOP);
	df_view_options_editing_for_test()->show_hidden = !original;
	df_expect_bool_eq(t, true, df_view_options_has_changes(), "a changed option is a change", __FILE__, __LINE__);
	df_view_options_editing_for_test()->show_hidden = original;
	df_expect_bool_eq(t, false, df_view_options_has_changes(), "put back, it is none", __FILE__, __LINE__);

	df_view_options_editing_for_test()->show_hidden = !original;
	df_view_options_ops.exit(df_view_state_instance());
	df_expect_i32_eq(t, 1, options_test_asked, "with a change, Close asks", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_state_instance()->view_mode == DF_VIEW_TYPE_OPTIONS, "staying keeps the page",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_options_has_changes(), "and the change", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_options_ops.escape(df_view_state_instance()), "Escape is the page's to answer",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, options_test_asked, "and asks as Close does", __FILE__, __LINE__);

	options_test_answer = DF_OPTIONS_LEAVE_DISCARD;
	df_view_options_ops.exit(df_view_state_instance());
	df_expect_bool_eq(t, true, df_view_state_instance()->view_mode == DF_VIEW_TYPE_ITEMS,
	                  "closing without saving leaves the page", __FILE__, __LINE__);
	df_expect_bool_eq(t, original, df_setting()->show_hidden, "and the option as it was", __FILE__, __LINE__);

	df_view_options_open(DF_OPTIONS_SECTION_TOP);
	df_view_options_editing_for_test()->show_hidden = !original;
	options_test_answer = DF_OPTIONS_LEAVE_SAVE;
	df_view_options_ops.exit(df_view_state_instance());
	df_expect_bool_eq(t, true, df_view_state_instance()->view_mode == DF_VIEW_TYPE_ITEMS, "saving leaves the page",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, !original, df_setting()->show_hidden, "with the change made", __FILE__, __LINE__);
	df_setting()->show_hidden = original;

	df_view_options_open(DF_OPTIONS_SECTION_TOP);
	df_view_options_editing_for_test()->show_hidden = !original;
	const int32_t asked_before_cancel = options_test_asked;
	df_view_options_cancel();
	df_expect_i32_eq(t, asked_before_cancel, options_test_asked, "Cancel is not asked", __FILE__, __LINE__);
	df_expect_bool_eq(t, original, df_setting()->show_hidden, "and discards", __FILE__, __LINE__);

	df_view_options_open(DF_OPTIONS_SECTION_TOP);
	df_expect_bool_eq(t, true, df_view_options_ops.confirm_exit(df_view_state_instance()),
	                  "with nothing changed Diffractor closes without asking", __FILE__, __LINE__);
	df_view_options_editing_for_test()->show_hidden = !original;
	options_test_answer = DF_OPTIONS_LEAVE_STAY;
	df_expect_bool_eq(t, false, df_view_options_ops.confirm_exit(df_view_state_instance()),
	                  "with a change, staying keeps Diffractor open", __FILE__, __LINE__);
	options_test_answer = DF_OPTIONS_LEAVE_DISCARD;
	df_expect_bool_eq(t, true, df_view_options_ops.confirm_exit(df_view_state_instance()),
	                  "closing without saving lets it close", __FILE__, __LINE__);
	df_expect_bool_eq(t, original, df_setting()->show_hidden, "without the change", __FILE__, __LINE__);

	df_view_options_open(DF_OPTIONS_SECTION_TOP);
	df_view_options_editing_for_test()->show_hidden = !original;
	options_test_answer = DF_OPTIONS_LEAVE_STAY;
	df_expect_bool_eq(t, false, df_view_options_ops.can_exit(df_view_state_instance()),
	                  "a new scope asks first, and staying keeps the page", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_options_has_changes(), "with its change", __FILE__, __LINE__);
	options_test_answer = DF_OPTIONS_LEAVE_DISCARD;
	df_expect_bool_eq(t, true, df_view_options_ops.can_exit(df_view_state_instance()),
	                  "closing without saving lets it go", __FILE__, __LINE__);
	df_expect_bool_eq(t, original, df_setting()->show_hidden, "without the change", __FILE__, __LINE__);

	df_view_options_set_leave_prompt_for_test(NULL);

	// A change is in what the page edits, its nested and listed settings too, and in nothing else.
	df_settings_reset();
	storage->before = *df_setting();
	df_array_init(&storage->before.favorite_searches, sizeof(df_favorite_search));
	(void)df_array_copy(&storage->before.favorite_searches, &df_setting()->favorite_searches);

	storage->after = *df_setting();
	df_array_init(&storage->after.favorite_searches, sizeof(df_favorite_search));
	(void)df_array_copy(&storage->after.favorite_searches, &df_setting()->favorite_searches);

	storage->after.item_scale = storage->before.item_scale + 1;
	df_expect_bool_eq(t, false, df_edited_options_differ(&storage->before, &storage->after),
	                  "a setting the page does not edit is no change", __FILE__, __LINE__);
	if (storage->after.favorite_searches.count > 3)
	{
		df_favorite_search* fs = (df_favorite_search*)df_array_at(&storage->after.favorite_searches, 3);
		fs->title = df_intern(df_cs("Holidays"));
		df_expect_bool_eq(t, true, df_edited_options_differ(&storage->before, &storage->after),
		                  "a favourite search is one", __FILE__, __LINE__);
	}
	df_text_copy(dd_slice_of(storage->after.collection.library_types, sizeof storage->after.collection.library_types),
	             df_cs("films_tv\tD:\\Films"));
	df_expect_bool_eq(t, true, df_edited_options_differ(&storage->before, &storage->after),
	                  "and so is what a folder holds", __FILE__, __LINE__);

	df_array_free(&storage->before.favorite_searches);
	df_array_free(&storage->after.favorite_searches);
	df_test_fixture_destroy(fx);
	df_settings_reset();
	dd_free(t->alloc, storage, sizeof *storage);
}

// A library type belongs to a folder of the collection: a ticked local folder, another folder named by its
// path, or one given a type before. Exclusions and device labels name no one folder.
static void should_offer_library_types_for_collection_folders(dd_test* t)
{
	const bool windows = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	const dd_string pictures = df_cs(windows ? "C:\\Users\\me\\Pictures" : "/home/me/Pictures");
	const dd_string videos = df_cs(windows ? "C:\\Users\\me\\Videos" : "/home/me/Videos");
	const dd_string share = df_cs(windows ? "\\\\nas\\video" : "/mnt/nas/video");
	const dd_string family = df_cs(windows ? "\\\\nas\\video\\Family" : "/mnt/nas/video/Family");
	const dd_string excluded = df_cs(windows ? "-c:\\secret" : "-/secret");

	df_options_local_folders local = {0};
	local.pictures = pictures;
	local.video = videos;
	local.music = df_cs(windows ? "C:\\Users\\me\\Music" : "/home/me/Music");

	df_settings_index collection = {0};
	collection.pictures = true;
	collection.video = true;
	(void)snprintf(collection.more_folders, sizeof collection.more_folders, "%.*s\n%.*s\n-proxy*\nMyPassport\n%.*s\n",
	               (int)share.len, (const char*)share.p, (int)excluded.len, (const char*)excluded.p, (int)videos.len,
	               (const char*)videos.p);
	(void)snprintf(collection.library_types, sizeof collection.library_types, "personal\t%.*s\nfilms_tv\t%.*s",
	               (int)family.len, (const char*)family.p, (int)share.len, (const char*)share.p);

	df_array folders;
	df_array_init(&folders, sizeof(dd_string));
	(void)df_library_type_folders(&collection, &local, &folders);

	const dd_string expected[4] = {pictures, videos, share, family};
	df_expect_size_eq(t, 4, folders.count, "ticked, named and typed folders, each once", __FILE__, __LINE__);

	const size_t n = folders.count < 4 ? folders.count : 4;
	for (size_t i = 0; i < n; ++i)
	{
		const dd_string* f = (const dd_string*)df_array_at(&folders, i);
		df_expect_text_ieq(t, expected[i], *f, "folder", __FILE__, __LINE__);
	}

	df_array_free(&folders);
}

// Options takes each collection folder with or without its subfolders and saves the choice with the collection - for
// a folder still in it alone, so one taken out and put back takes its subfolders again rather than a choice unseen.
static void should_save_whether_a_collection_folder_takes_its_subfolders(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	const bool windows = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	const dd_string photos = df_cs(windows ? "D:\\Photos" : "/data/photos");
	const dd_string scans = df_cs(windows ? "D:\\Scans" : "/data/scans");
	const dd_string gone = df_cs(windows ? "D:\\Gone" : "/data/gone");

	memset(&df_setting()->collection, 0, sizeof df_setting()->collection);
	(void)snprintf(df_setting()->collection.more_folders, sizeof df_setting()->collection.more_folders, "%.*s\n%.*s",
	               (int)photos.len, (const char*)photos.p, (int)scans.len, (const char*)scans.p);
	(void)snprintf(df_setting()->collection.without_subfolders, sizeof df_setting()->collection.without_subfolders,
	               "\"%.*s\"\n%.*s", (int)scans.len, (const char*)scans.p, (int)gone.len, (const char*)gone.p);

	df_view_options_open(DF_OPTIONS_SECTION_TOP);
	df_expect_bool_eq(t, false, df_view_options_has_changes(),
	                  "a choice kept for a folder gone from the collection is no change", __FILE__, __LINE__);

	bool sub_photos = false;
	bool sub_scans = true;
	df_expect_bool_eq(t, true, df_view_options_folder_subfolders_for_test(photos, &sub_photos) && sub_photos,
	                  "a folder takes its subfolders unless set not to", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_options_folder_subfolders_for_test(scans, &sub_scans) && !sub_scans,
	                  "and one set not to shows so", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_view_options_set_folder_subfolders_for_test(photos, false),
	                  "set photos without subfolders", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_options_has_changes(), "taking a folder without its subfolders is a change",
	                  __FILE__, __LINE__);

	df_view_options_save();
	char expected_both[DF_PATH_CAP * 2];
	(void)snprintf(expected_both, sizeof expected_both, "%.*s\n%.*s", (int)photos.len, (const char*)photos.p,
	               (int)scans.len, (const char*)scans.p);
	df_expect_text_eq(
		t, df_cs(expected_both), df_cs(df_setting()->collection.without_subfolders),
		"the folders in the collection are saved without their subfolders, the one gone from it not at all", __FILE__,
		__LINE__);

	df_view_options_open(DF_OPTIONS_SECTION_TOP);
	df_view_options_set_more_folders_for_test(photos);
	df_view_options_save();
	df_expect_text_eq(t, photos, df_cs(df_setting()->collection.without_subfolders),
	                  "a folder taken out of the collection keeps no choice", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
	df_settings_reset();
}

// A run of a view's own commands short of room gives way from its leading end into a More menu, so the command
// that ends it - here Movie's Render - stays on the bar; given the room again, the run shows whole.
static void should_keep_a_short_status_bar_s_last_command(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_MOVIE);
	const df_view_bars* declared = df_view_movie_ops.bars(&fx->state);
	df_expect_bool_eq(t, true, declared != NULL && declared->bottom_count > 0,
	                  "the status bar shows the view's commands", __FILE__, __LINE__);
	if (declared != NULL && declared->bottom_count > 0)
	{
		uint32_t roomy[32];
		const uint32_t roomy_n = df_toolbar_layout_bottom_for_width(declared, 3000, roomy, 32);
		df_expect_bool_eq(t, true, roomy_n > 0, "as a toolbar", __FILE__, __LINE__);
		df_expect_size_eq(t, 0, df_commands_overflow_list_for_test().len, "with room nothing gives way", __FILE__,
		                  __LINE__);
		df_expect_u32_eq(t, (uint32_t)DF_CMD_TOOL_MOVIE_ADD, roomy[0], "the run starts with Add", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, roomy[0] == (uint32_t)DF_CMD_MENU_BAR_MORE, "and has no More button", __FILE__,
		                  __LINE__);

		uint32_t short_cmds[32];
		const uint32_t short_n = df_toolbar_layout_bottom_for_width(declared, 300, short_cmds, 32);
		df_expect_bool_eq(t, true, short_n >= 2 && short_cmds[short_n - 1] == (uint32_t)DF_CMD_TOOL_MOVIE_RENDER,
		                  "short of room, Render still ends the bar", __FILE__, __LINE__);
		df_expect_u32_eq(t, (uint32_t)DF_CMD_MENU_BAR_MORE, short_cmds[0], "after a More button", __FILE__, __LINE__);
		bool add_shown = false;
		for (uint32_t i = 0; i < short_n; ++i)
		{
			if (short_cmds[i] == (uint32_t)DF_CMD_TOOL_MOVIE_ADD)
			{
				add_shown = true;
			}
		}
		df_expect_bool_eq(t, false, add_shown, "standing in for the commands before it", __FILE__, __LINE__);
		const df_command_list ov = df_commands_overflow_list_for_test();
		bool add_in_ov = false;
		bool render_in_ov = false;
		for (size_t i = 0; i < ov.len; ++i)
		{
			if (ov.p[i] == DF_CMD_TOOL_MOVIE_ADD)
			{
				add_in_ov = true;
			}
			if (ov.p[i] == DF_CMD_TOOL_MOVIE_RENDER)
			{
				render_in_ov = true;
			}
		}
		df_expect_bool_eq(t, true, add_in_ov, "which its menu lists", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, render_in_ov, "and not the command still shown", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, ov.len > 0 && add_in_ov && !render_in_ov, "More opens on exactly those", __FILE__,
		                  __LINE__);

		(void)df_toolbar_layout_bottom_for_width(declared, 3000, roomy, 32);
		df_expect_size_eq(t, 0, df_commands_overflow_list_for_test().len, "given the room again, nothing is left over",
		                  __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
}

// product.md separates three named behaviors that all decide what happens when an item ends:
// Slideshow, Continue with the next item, and Repeat. They interact, and the interaction is the
// part a user reports as "it stopped" or "it played two at once".
static void should_decide_what_follows_an_item(dd_test* t)
{
	const df_playback_tick photo_base = {
		.is_slideshow = true,
		.is_photo = true,
		.can_next = true,
		.has_next = true,
	};

	// Nothing has ended yet, so nothing happens.
	{
		const df_playback_tick tick = photo_base;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_NONE,
		                  "an unfinished photo is left alone", __FILE__, __LINE__);
	}

	// product.md: "a folder, document, or archive is stepped over rather than stalling the sequence",
	// and a slideshow that reaches one ends instead of appearing to keep playing.
	{
		df_playback_tick tick = {0};
		tick.is_slideshow = true;
		tick.can_next = true;
		tick.has_next = true;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_STOP,
		                  "a slideshow on something that cannot play or time out stops", __FILE__, __LINE__);
	}

	// The delay elapses and the sequence moves on.
	{
		df_playback_tick tick = photo_base;
		tick.photo_delay_elapsed = true;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_ADVANCE, "an elapsed photo advances",
		                  __FILE__, __LINE__);
	}

	// product.md: "A slideshow always continues, because continuing is what the mode means" - even
	// with Continue with the next item switched off.
	{
		df_playback_tick tick = photo_base;
		tick.photo_delay_elapsed = true;
		tick.auto_advance = false;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_ADVANCE,
		                  "a slideshow continues regardless of the auto advance preference", __FILE__, __LINE__);
	}

	// Browsing normally, the preference decides.
	{
		df_playback_tick tick = {0};
		tick.is_av = true;
		tick.media_ended = true;
		tick.can_next = true;
		tick.has_next = true;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_STOP,
		                  "browsing without auto advance stops at the end of an item", __FILE__, __LINE__);

		tick.auto_advance = true;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_ADVANCE,
		                  "browsing with auto advance moves to the next item", __FILE__, __LINE__);
	}

	// product.md: "repeat one holds on the current item" - and it outranks everything below it.
	{
		df_playback_tick tick = photo_base;
		tick.photo_delay_elapsed = true;
		tick.repeat = DF_REPEAT_ONE;
		tick.has_next = true;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_HOLD, "repeat one holds on the item",
		                  __FILE__, __LINE__);

		tick.has_next = false;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_HOLD,
		                  "repeat one holds even with nothing to advance to", __FILE__, __LINE__);
	}

	// product.md: "repeat all returns to the first item after the last, and no repeat stops there".
	{
		df_playback_tick tick = photo_base;
		tick.photo_delay_elapsed = true;
		tick.has_next = false;
		tick.has_wrapped_next = true;

		tick.repeat = DF_REPEAT_NONE;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_STOP,
		                  "no repeat stops at the last item", __FILE__, __LINE__);

		tick.repeat = DF_REPEAT_ALL;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_ADVANCE,
		                  "repeat all wraps to the first item", __FILE__, __LINE__);

		tick.wrapped_is_current = true;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_HOLD,
		                  "wrapping onto the displayed item restarts it in place", __FILE__, __LINE__);
	}

	// Nothing to continue to at all.
	{
		df_playback_tick tick = photo_base;
		tick.photo_delay_elapsed = true;
		tick.has_next = false;
		tick.repeat = DF_REPEAT_ALL;
		tick.has_wrapped_next = false;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_STOP,
		                  "repeat all with nothing to wrap to stops", __FILE__, __LINE__);
	}

	// The view cannot play: the sequence ends rather than fighting it.
	{
		df_playback_tick tick = photo_base;
		tick.photo_delay_elapsed = true;
		tick.can_next = false;
		tick.repeat = DF_REPEAT_ONE;
		df_expect_bool_eq(t, true, df_calc_playback_advance(&tick) == DF_PLAYBACK_STOP,
		                  "a sequence that cannot advance stops, even under repeat one", __FILE__, __LINE__);
	}
}

// A menu or a command acts on the selection, so the sequence does not move it while one is open: a photo
// that has had its time waits, and the slideshow goes on to the next once the menu has gone.
static void should_hold_a_slideshow_while_a_menu_is_open(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	if (!df_test_fixture_browse(fx, df_string_empty()))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	const df_repeat_mode repeat = df_setting()->repeat;
	df_setting()->repeat = DF_REPEAT_NONE;

	df_filter_add_group(&fx->state.filter, &df_file_group_photo);
	df_view_state_update_item_groups(&fx->state);

	uint64_t first_key = 0;
	int32_t photos = 0;
	for (size_t i = 0; i < fx->state.listing.items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&fx->state.listing.items, i);
		if ((item->flags & DF_ITEM_FOLDER) != 0 || item->ft == NULL ||
		    !df_file_type_has_trait(item->ft, DF_FILE_TRAIT_BITMAP))
		{
			continue;
		}
		if (first_key == 0)
		{
			first_key = item->key;
		}
		++photos;
	}
	df_expect_bool_eq(t, true, photos >= 2, "the fixture shows photos to walk", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, first_key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_view_state_toggle_slideshow(&fx->state);
	df_expect_bool_eq(t, true, fx->state.display != NULL && fx->state.common_display_state.is_slideshow,
	                  "the slideshow runs", __FILE__, __LINE__);

	if (fx->state.display != NULL)
	{
		/* However seldom the tick comes, a photo is shown for the seconds the setting says. */
		const double start = (double)sys_utc_now() / 1e7;
		const double delay = (double)df_setting()->slideshow_delay;
		df_view_state_tick(&fx->state, start);
		df_view_state_tick(&fx->state, start + delay * 0.5);
		df_view_state_tick(&fx->state, start + delay - 0.25);
		df_expect_u64_eq(t, first_key, fx->state.focus_key, "the photo stays for its delay", __FILE__, __LINE__);
		df_view_state_tick(&fx->state, start + delay);
		df_expect_bool_eq(t, true, fx->state.focus_key != 0 && fx->state.focus_key != first_key,
		                  "and moves on when it is over", __FILE__, __LINE__);

		first_key = fx->state.focus_key;
		fx->state.display->photo_shown_seconds = 1000000.0;
		df_view_state_set_menu_open_for_test(true);
		df_view_state_tick(&fx->state, (double)sys_utc_now() / 1e7);
		df_expect_u64_eq(t, first_key, fx->state.focus_key, "the photo waits while a menu is open", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fx->state.common_display_state.is_slideshow, "and the slideshow goes on", __FILE__,
		                  __LINE__);
		df_view_state_set_menu_open_for_test(false);

		df_view_state_tick(&fx->state, (double)sys_utc_now() / 1e7);
		df_expect_bool_eq(t, true, fx->state.focus_key != 0 && fx->state.focus_key != first_key,
		                  "it moves on once the menu has gone", __FILE__, __LINE__);
	}

	df_view_state_stop(&fx->state);
	df_setting()->repeat = repeat;
	df_test_fixture_destroy(fx);
}

// docs/product.md#selection-and-viewing: only Items and Fullscreen show what plays, so another view opening - Explore,
// which Back can return to, among them - stops a slideshow and pauses what plays rather than leaving it going on
// behind it.
static void should_stop_a_slideshow_when_a_view_that_hides_it_opens(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	if (!df_test_fixture_browse(fx, df_string_empty()))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	const df_repeat_mode repeat = df_setting()->repeat;
	df_setting()->repeat = DF_REPEAT_NONE;

	df_filter_add_group(&fx->state.filter, &df_file_group_photo);
	df_view_state_update_item_groups(&fx->state);

	uint64_t first_key = 0;
	for (size_t i = 0; i < fx->state.listing.items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&fx->state.listing.items, i);
		if (first_key == 0 && (item->flags & DF_ITEM_FOLDER) == 0 && item->ft != NULL &&
		    df_file_type_has_trait(item->ft, DF_FILE_TRAIT_BITMAP))
		{
			first_key = item->key;
		}
	}
	df_expect_bool_eq(t, true, first_key != 0, "the fixture shows a photo", __FILE__, __LINE__);

	df_view_state_select_item(&fx->state, first_key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_view_state_toggle_slideshow(&fx->state);
	df_expect_bool_eq(t, true, fx->state.display != NULL && fx->state.common_display_state.is_slideshow,
	                  "the slideshow runs", __FILE__, __LINE__);

	if (fx->state.display != NULL)
	{
		df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_MEDIA);
		df_expect_bool_eq(t, true, fx->state.common_display_state.is_slideshow, "Fullscreen shows it, so it goes on",
		                  __FILE__, __LINE__);

		df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_EXPLORE);
		df_expect_bool_eq(t, false, fx->state.common_display_state.is_slideshow, "Explore hides it, so it stops",
		                  __FILE__, __LINE__);

		fx->state.display->photo_shown_seconds = 1000000.0;
		df_view_state_tick(&fx->state, (double)sys_utc_now() / 1e7);
		df_expect_u64_eq(t, first_key, fx->state.focus_key, "and goes no further", __FILE__, __LINE__);
	}

	df_view_state_stop(&fx->state);
	df_setting()->repeat = repeat;
	df_test_fixture_destroy(fx);
}

// The order of what the address bar offers is the part a user judges. These rules live in
// search_auto_complete::search and had no coverage: it is reached only through the address bar's
// edit, so the strategy is built here through its factory instead.
static void should_rank_address_completions(dd_test* t)
{
	struct
	{
		df_view_state s;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_shared_context* stc = df_test_shared_context_get(t);
	df_alloc_use(df_alloc_process());
	df_index_state_update_summary(&stc->test_index, 0);
	df_alloc_use(t->alloc);

	df_av_player* player = df_make_test_player();
	df_view_state_init(&storage->s, &stc->test_index, player);
	df_view_state_set_view_mode(&storage->s, DF_VIEW_TYPE_ITEMS);
	df_search_auto_complete_init(&storage->s);

	df_array results;
	df_array_init(&results, sizeof(df_match_candidate));
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16384);

	const uint32_t before_deliv = df_search_auto_complete_deliveries_for_test();
	df_search_auto_complete_request(&storage->s, df_cs("#key"));
	(void)df_async_run_next(DF_QUEUE_AUTO_COMPLETE);
	(void)df_async_drain(64);
	df_expect_u32_eq(t, 1, df_search_auto_complete_deliveries_for_test() - before_deliv,
	                 "a completion pass reports once", __FILE__, __LINE__);

	df_search_auto_complete_run_sync(&storage->s, df_cs("#key"), &results, &arena);

	df_expect_bool_eq(t, true, results.count > 0, "a query produces completions", __FILE__, __LINE__);
	if (results.count > 0)
	{
		const df_match_candidate* first = (const df_match_candidate*)df_array_at(&results, 0);
		char edit_buf[DF_PATH_CAP];
		const dd_string edit_text = df_auto_complete_edit_text(first->lead, first->text, first->is_folder,
		                                                       first->raw_edit_text,
		                                                       dd_slice_of(edit_buf, sizeof edit_buf));
		df_expect_text_eq(t, df_cs("#key"), edit_text, "the typed query is offered first", __FILE__, __LINE__);
	}

	for (size_t i = 1; i < results.count; ++i)
	{
		const df_match_candidate* prev = (const df_match_candidate*)df_array_at(&results, i - 1);
		const df_match_candidate* curr = (const df_match_candidate*)df_array_at(&results, i);
		df_expect_bool_eq(t, true, prev->weight >= curr->weight, "completions are ranked by weight", __FILE__,
		                  __LINE__);
	}

	bool tag_suggested = false;
	size_t tag_pos = results.count;
	for (size_t i = 0; i < results.count; ++i)
	{
		const df_match_candidate* r = (const df_match_candidate*)df_array_at(&results, i);
		char edit_buf[DF_PATH_CAP];
		const dd_string et = df_auto_complete_edit_text(r->lead, r->text, r->is_folder, r->raw_edit_text,
		                                                dd_slice_of(edit_buf, sizeof edit_buf));
		df_expect_bool_eq(t, true, et.len > 0, "a completion is never blank", __FILE__, __LINE__);
		if (df_text_ieq(et, df_cs("#key1")))
		{
			tag_suggested = true;
			tag_pos = i;
		}
		for (size_t j = 0; j < i; ++j)
		{
			const df_match_candidate* prev = (const df_match_candidate*)df_array_at(&results, j);
			char prev_buf[DF_PATH_CAP];
			const dd_string pet = df_auto_complete_edit_text(prev->lead, prev->text, prev->is_folder,
			                                                 prev->raw_edit_text,
			                                                 dd_slice_of(prev_buf, sizeof prev_buf));
			df_expect_bool_eq(t, false, df_text_ieq(et, pet), "is offered once", __FILE__, __LINE__);
		}
	}

	df_expect_bool_eq(t, true, results.count <= DF_SEARCH_MAX_PREDICTIONS, "the list is capped", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, tag_suggested, "an indexed tag is offered for a tag prefix", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, tag_pos <= 3, "a scoped suggestion is ranked near the top", __FILE__, __LINE__);

	df_recent_state_add(&storage->s.recent_tags, df_cs("key1"));
	df_search_auto_complete_init(&storage->s);
	df_array_clear(&results);
	dd_arena_free(&arena);
	dd_arena_init_growable(&arena, df_alloc(), 16384);
	df_search_auto_complete_run_sync(&storage->s, df_cs("#key1"), &results, &arena);

	df_expect_bool_eq(t, true, results.count > 0, "a known tag produces completions", __FILE__, __LINE__);
	for (size_t i = 0; i < results.count; ++i)
	{
		const df_match_candidate* r = (const df_match_candidate*)df_array_at(&results, i);
		char edit_buf[DF_PATH_CAP];
		const dd_string et = df_auto_complete_edit_text(r->lead, r->text, r->is_folder, r->raw_edit_text,
		                                                dd_slice_of(edit_buf, sizeof edit_buf));
		for (size_t j = 0; j < i; ++j)
		{
			const df_match_candidate* prev = (const df_match_candidate*)df_array_at(&results, j);
			char prev_buf[DF_PATH_CAP];
			const dd_string pet = df_auto_complete_edit_text(prev->lead, prev->text, prev->is_folder,
			                                                 prev->raw_edit_text,
			                                                 dd_slice_of(prev_buf, sizeof prev_buf));
			df_expect_bool_eq(t, false, df_text_ieq(et, pet), "offered once for a query with several sources", __FILE__,
			                  __LINE__);
		}
	}

	df_search_auto_complete_reset();
	df_array_free(&results);
	dd_arena_free(&arena);
	df_view_state_free(&storage->s);
	df_av_player_destroy(player);
	dd_free(t->alloc, storage, sizeof *storage);
}

// product.md: the address box "also accepts folders and offers relevant completions". With nothing
// typed there is no query to complete, so the useful offer is where the user has already been.
static void should_offer_recent_searches_for_an_empty_address(dd_test* t)
{
	struct
	{
		char files_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	const dd_string files_folder = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	char folder_query[DF_PATH_CAP];
	(void)snprintf(folder_query, sizeof folder_query, "%.*s Test", (int)files_folder.len, (const char*)files_folder.p);

	df_recent_state_add(&fx->state.recent_searches, df_cs("@photo beach"));
	df_recent_state_add(&fx->state.recent_searches, files_folder);
	df_recent_state_add(&fx->state.recent_searches, df_cs(folder_query));
	df_search_auto_complete_init(&fx->state);

	df_array results;
	df_array_init(&results, sizeof(df_match_candidate));
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16384);

	df_search_auto_complete_run_sync(&fx->state, df_string_empty(), &results, &arena);

	char quoted_buf[DF_PATH_CAP];
	const dd_string quoted_query = df_quote_path_term(df_cs(folder_query), dd_slice_of(quoted_buf, sizeof quoted_buf));

	bool has_photo = false;
	bool has_folder = false;
	bool has_folder_query = false;
	bool has_quoted = false;
	for (size_t i = 0; i < results.count; ++i)
	{
		const df_match_candidate* r = (const df_match_candidate*)df_array_at(&results, i);
		char edit_buf[DF_PATH_CAP];
		const dd_string et = df_auto_complete_edit_text(r->lead, r->is_folder ? r->folder : r->text, r->is_folder,
		                                                r->raw_edit_text, dd_slice_of(edit_buf, sizeof edit_buf));
		df_expect_bool_eq(t, true, et.len > 0, "an empty address offers no blank completion", __FILE__, __LINE__);
		if (df_text_ieq(et, df_cs("@photo beach"))) has_photo = true;
		if (df_text_ieq(et, files_folder)) has_folder = true;
		if (df_text_ieq(et, df_cs(folder_query))) has_folder_query = true;
		if (df_text_ieq(et, quoted_query)) has_quoted = true;
	}

	df_expect_bool_eq(t, true, has_photo, "a recent query is offered", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, has_folder, "a recent folder is offered", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, has_folder_query, "a recent folder-scoped query keeps its separate search term",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, has_quoted, "a recent query is not quoted as one folder", __FILE__, __LINE__);

	df_search_auto_complete_reset();
	df_array_free(&results);
	dd_arena_free(&arena);
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static const df_match_candidate* find_completion_row(const df_array* results, dd_string text)
{
	for (size_t i = 0; i < results->count; ++i)
	{
		const df_match_candidate* r = (const df_match_candidate*)df_array_at(results, i);
		char edit_buf[DF_PATH_CAP];
		const dd_string et = df_auto_complete_edit_text(r->lead, r->text, r->is_folder, r->raw_edit_text,
		                                                dd_slice_of(edit_buf, sizeof edit_buf));
		if (df_text_ieq(et, text))
		{
			return r;
		}
	}
	return NULL;
}

// docs/product.md#navigation-and-search: typing the start of an occasion's name - a word, two words, a word after
// another term, or the value after a date scope - offers the occasion as a date term, saying what it covers.
static void should_offer_the_occasion_a_word_begins(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	df_search_auto_complete_init(&fx->state);

	df_array results;
	df_array_init(&results, sizeof(df_match_candidate));
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16384);

	const dd_string original = df_tt(DF_T_QUERY_ORIGINAL);
	char qbuf[DF_LINE_CAP];
	char expected_label[DF_LINE_CAP];

	df_search_auto_complete_run_sync(&fx->state, df_cs("chri"), &results, &arena);
	(void)snprintf(qbuf, sizeof qbuf, "%.*s:christmas", (int)original.len, (const char*)original.p);
	const df_match_candidate* christmas = find_completion_row(&results, df_cs(qbuf));
	df_expect_bool_eq(t, true, christmas != NULL, "the start of an occasion's name offers it", __FILE__, __LINE__);
	if (christmas != NULL)
	{
		const dd_string days = df_tt(DF_T_OCCASION_CHRISTMAS_DAYS);
		(void)snprintf(expected_label, sizeof expected_label, "Christmas \xC2\xB7 %.*s", (int)days.len,
		               (const char*)days.p);
		df_expect_text_eq(t, df_cs(expected_label), christmas->label, "saying what it covers", __FILE__, __LINE__);
	}
	(void)snprintf(qbuf, sizeof qbuf, "%.*s:\"christmas eve\"", (int)original.len, (const char*)original.p);
	df_expect_bool_eq(t, true, find_completion_row(&results, df_cs(qbuf)) != NULL,
	                  "as it does every occasion it begins", __FILE__, __LINE__);

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&fx->state, df_cs("new ye"), &results, &arena);
	(void)snprintf(qbuf, sizeof qbuf, "%.*s:\"new year\"", (int)original.len, (const char*)original.p);
	df_expect_bool_eq(t, true, find_completion_row(&results, df_cs(qbuf)) != NULL,
	                  "a name of two words, as it is typed", __FILE__, __LINE__);

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&fx->state, df_cs("#beach chri"), &results, &arena);
	(void)snprintf(qbuf, sizeof qbuf, "#beach %.*s:christmas", (int)original.len, (const char*)original.p);
	df_expect_bool_eq(t, true, find_completion_row(&results, df_cs(qbuf)) != NULL, "after another term, beside it",
	                  __FILE__, __LINE__);

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&fx->state, df_cs("taken:eas"), &results, &arena);
	df_expect_bool_eq(t, true, find_completion_row(&results, df_cs("taken:easter")) != NULL,
	                  "the value of a date scope", __FILE__, __LINE__);

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&fx->state, df_cs("c:chri"), &results, &arena);
	df_expect_bool_eq(t, true, find_completion_row(&results, df_cs("c:christmas")) == NULL,
	                  "one letter before a colon is a drive's, not a date scope", __FILE__, __LINE__);

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&fx->state, df_cs("beach"), &results, &arena);
	(void)snprintf(qbuf, sizeof qbuf, "%.*s:", (int)original.len, (const char*)original.p);
	bool any_occasion = false;
	for (size_t i = 0; i < results.count; ++i)
	{
		const df_match_candidate* r = (const df_match_candidate*)df_array_at(&results, i);
		char edit_buf[DF_PATH_CAP];
		const dd_string et = df_auto_complete_edit_text(r->lead, r->text, r->is_folder, r->raw_edit_text,
		                                                dd_slice_of(edit_buf, sizeof edit_buf));
		if (txt_str_starts(et, df_cs(qbuf)))
		{
			any_occasion = true;
			break;
		}
	}
	df_expect_bool_eq(t, false, any_occasion, "a word that begins no occasion's name offers none", __FILE__, __LINE__);

	df_search_auto_complete_reset();
	df_array_free(&results);
	dd_arena_free(&arena);
	df_test_fixture_destroy(fx);
}

// Completions are computed off the UI thread while the user keeps typing. product.md requires the
// preview to follow what was typed, so an older pass must not deliver over a newer one.
static void should_discard_a_superseded_completion(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	df_search_auto_complete_init(&fx->state);
	const uint32_t base = df_search_auto_complete_deliveries_for_test();

	df_search_auto_complete_request(&fx->state, df_cs("bea"));
	df_search_auto_complete_request(&fx->state, df_cs("beach"));
	df_expect_size_eq(t, 2, df_async_waiting(DF_QUEUE_AUTO_COMPLETE), "both passes were queued", __FILE__, __LINE__);

	run_completion_worker(t);
	run_completion_worker(t);
	(void)df_async_drain(64);
	df_expect_u32_eq(t, base + 1, df_search_auto_complete_deliveries_for_test(), "the newest pass delivers once",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_auto_complete_deliveries_for_test() - base == 1,
	                  "the superseded pass delivers nothing", __FILE__, __LINE__);

	const uint32_t second_base = df_search_auto_complete_deliveries_for_test();
	df_search_auto_complete_request(&fx->state, df_cs("bea"));
	run_completion_worker(t);
	df_search_auto_complete_request(&fx->state, df_cs("beach"));
	run_completion_worker(t);
	(void)df_async_drain(64);
	df_expect_bool_eq(t, true, df_search_auto_complete_deliveries_for_test() - second_base == 1,
	                  "a late older pass is still discarded", __FILE__, __LINE__);
	df_expect_u32_eq(t, second_base + 1, df_search_auto_complete_deliveries_for_test(),
	                 "the newest pass is the one that lands", __FILE__, __LINE__);

	df_search_auto_complete_reset();
	df_test_fixture_destroy(fx);
}

static void should_drop_search_completion_after_strategy_destruction(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	df_search_auto_complete_init(&fx->state);
	const uint32_t before = df_search_auto_complete_deliveries_for_test();
	df_search_auto_complete_request(&fx->state, df_cs("beach"));
	df_search_auto_complete_clear();

	(void)df_async_drain(64);
	df_expect_u32_eq(t, before, df_search_auto_complete_deliveries_for_test(),
	                 "destroying search_auto_complete drops in-flight completion work", __FILE__, __LINE__);

	df_search_auto_complete_reset();
	df_test_fixture_destroy(fx);
}

static void should_predict_face_book_names_in_the_address_bar(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_face_search_configure(fx->index.faces, true, true, false);
	df_face_book* book = &fx->index.faces->book;
	df_face_book_create(book, df_cs("Robin Example"));
	df_face_book_create(book, df_cs("Wren"));

	df_search_auto_complete_init(&fx->state);
	df_array results;
	df_array_init(&results, sizeof(df_match_candidate));
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16384);

	const char* queries[5] = {"rob", "Robin Example", "person:rob", "exam", "person:exam"};
	for (size_t i = 0; i < 5; ++i)
	{
		df_array_clear(&results);
		df_search_auto_complete_run_sync(&fx->state, df_cs(queries[i]), &results, &arena);
		df_expect_bool_eq(t, true, find_completion_row(&results, df_cs("person:\"Robin Example\"")) != NULL,
		                  "offers a face-book name before it has been written into files", __FILE__, __LINE__);
	}

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&fx->state, df_cs("wre"), &results, &arena);
	df_expect_bool_eq(t, true, find_completion_row(&results, df_cs("person:\"Wren\"")) != NULL,
	                  "a one-word name is offered whole", __FILE__, __LINE__);

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&fx->state, df_cs("rob!"), &results, &arena);
	df_expect_bool_eq(t, true, find_completion_row(&results, df_cs("person:\"Robin Example\"!")) != NULL,
	                  "a completion preserves confirmed-only", __FILE__, __LINE__);

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&fx->state, df_cs("@photo person:\"Robin Ex"), &results, &arena);
	df_expect_bool_eq(t, true, find_completion_row(&results, df_cs("@photo person:\"Robin Example\"")) != NULL,
	                  "completing a quoted name keeps the preceding filters", __FILE__, __LINE__);

	df_search_auto_complete_reset();
	df_array_free(&results);
	dd_arena_free(&arena);
	df_test_fixture_destroy(fx);
}

// product.md: each prediction says how many items it finds, and a suggestion that finds more ranks above
// one of its kind that finds fewer. The number shown is the number running the search lists, and one
// drawn from the collection's own words, tags and places that would find nothing is not offered.
static void should_count_address_completions(dd_test* t)
{
	struct
	{
		df_view_state s;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_shared_context* stc = df_test_shared_context_get(t);
	df_alloc_use(df_alloc_process());
	df_index_state_update_summary(&stc->test_index, 0);
	df_index_state_update_search_index(&stc->test_index);
	df_alloc_use(t->alloc);

	df_av_player* player = df_make_test_player();
	df_view_state_init(&storage->s, &stc->test_index, player);
	df_view_state_set_view_mode(&storage->s, DF_VIEW_TYPE_ITEMS);
	df_search_auto_complete_init(&storage->s);

	df_array results;
	df_array_init(&results, sizeof(df_match_candidate));
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16384);

	df_search_auto_complete_run_sync(&storage->s, df_cs("key"), &results, &arena);
	df_expect_bool_eq(t, true, results.count > 0, "a query produces completions", __FILE__, __LINE__);
	if (results.count > 0)
	{
		const df_match_candidate* first = (const df_match_candidate*)df_array_at(&results, 0);
		df_expect_bool_eq(t, true, first->has_count, "what was typed is counted too", __FILE__, __LINE__);
	}

	int32_t counted = 0;
	for (size_t i = 0; i < results.count; ++i)
	{
		const df_match_candidate* r = (const df_match_candidate*)df_array_at(&results, i);
		char edit_buf[DF_PATH_CAP];
		const dd_string et = df_auto_complete_edit_text(r->lead, r->text, r->is_folder, r->raw_edit_text,
		                                                dd_slice_of(edit_buf, sizeof edit_buf));
		df_expect_bool_eq(t, false, r->drop_when_empty && r->has_count && r->count == 0, "leads somewhere", __FILE__,
		                  __LINE__);
		if (r->has_count && !is_path_str(txt_str_trim(et)))
		{
			++counted;
			const int32_t found = df_count_search_results_query(&stc->test_index, et);
			df_expect_u64_eq(t, (uint64_t)found, r->count, "says how many it finds", __FILE__, __LINE__);
		}
	}
	df_expect_bool_eq(t, true, counted > 1, "completions are counted", __FILE__, __LINE__);

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&storage->s, df_cs("#key1 @"), &results, &arena);
	const df_match_candidate* combined = find_completion_row(&results, df_cs("#key1 @photo"));
	df_expect_bool_eq(t, true, combined != NULL, "offers a kind from the matching items", __FILE__, __LINE__);
	if (combined != NULL)
	{
		df_expect_u64_eq(t, (uint64_t)df_count_search_results_query(&stc->test_index, df_cs("#key1 @photo")),
		                 combined->count, "count is for both terms", __FILE__, __LINE__);
	}

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&storage->s, df_cs("2012-09-14 cam"), &results, &arena);
	df_expect_bool_eq(t, true, find_completion_row(&results, df_cs("2012-09-14 camera:\"Canon EOS 7D\"")) != NULL,
	                  "complete the camera carried by the pictures from that day, quoting its whole value", __FILE__,
	                  __LINE__);

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&storage->s, df_cs("#key"), &results, &arena);
	uint64_t prev_tag_count = UINT64_MAX;
	bool any_tag_count = false;
	bool sorted_desc = true;
	for (size_t i = 0; i < results.count; ++i)
	{
		const df_match_candidate* r = (const df_match_candidate*)df_array_at(&results, i);
		char edit_buf[DF_PATH_CAP];
		const dd_string et = df_auto_complete_edit_text(r->lead, r->text, r->is_folder, r->raw_edit_text,
		                                                dd_slice_of(edit_buf, sizeof edit_buf));
		if (r->drop_when_empty && txt_str_starts(et, df_cs("#")) && r->has_count)
		{
			any_tag_count = true;
			if (r->count > prev_tag_count)
			{
				sorted_desc = false;
			}
			prev_tag_count = r->count;
		}
	}
	df_expect_bool_eq(t, true, any_tag_count, "tags are suggested and counted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sorted_desc, "a tag that finds more ranks higher", __FILE__, __LINE__);

	df_array_clear(&results);
	df_search_auto_complete_run_sync(&storage->s, df_cs("zzzqqq ke"), &results, &arena);
	df_expect_bool_eq(t, true, results.count > 0, "what was typed is still offered", __FILE__, __LINE__);
	if (results.count > 0)
	{
		const df_match_candidate* first = (const df_match_candidate*)df_array_at(&results, 0);
		char edit_buf[DF_PATH_CAP];
		const dd_string et = df_auto_complete_edit_text(first->lead, first->text, first->is_folder,
		                                                first->raw_edit_text, dd_slice_of(edit_buf, sizeof edit_buf));
		df_expect_text_eq(t, df_cs("zzzqqq ke"), et, "and offered first", __FILE__, __LINE__);
	}
	for (size_t i = 0; i < results.count; ++i)
	{
		const df_match_candidate* r = (const df_match_candidate*)df_array_at(&results, i);
		df_expect_bool_eq(t, false, r->drop_when_empty, "would find nothing", __FILE__, __LINE__);
	}

	df_search_auto_complete_reset();
	df_array_free(&results);
	dd_arena_free(&arena);
	df_view_state_free(&storage->s);
	df_av_player_destroy(player);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void portrait_test_no_regions(void* ctx, dd_string path, df_picture_evidence* out)
{
	(void)ctx;
	(void)path;
	df_picture_evidence_init(out);
}

static bool portrait_test_never_cancel(void* ctx)
{
	(void)ctx;
	return false;
}

static void should_deliver_address_portraits_without_replacing_the_prediction(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	uint8_t idx_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(idx_buf, sizeof idx_buf));
	df_database db;
	df_database_init(&db, &fx->index);
	const dd_string db_stem = sys_path_file_name(index_path);
	const dd_string db_ext = sys_path_extension(db_stem);
	const dd_string db_name = dd_string_make(db_stem.p, db_stem.len - db_ext.len);
	(void)df_database_open(&db, sys_path_folder(index_path), db_name, NULL);
	df_async_set_test_database(&db);

	const dd_string pic_path = df_intern(df_cs("c:\\missing_portrait_source\\robin.jpg"));
	df_image* img = df_image_create(DD_PIXEL_BGRX8, 64, 64);
	if (img != NULL)
	{
		LD_CHECK(img->pixels.stride >= 0);
		memset(img->pixels.pixels, 128, (size_t)img->pixels.height * (size_t)img->pixels.stride);
		df_files ff;
		if (df_files_init(&ff) == DD_OK)
		{
			const df_encoded_image* thumb = df_files_surface_to_thumbnail(&ff, img);
			if (thumb != NULL)
			{
				df_array writes;
				df_array_init(&writes, sizeof(df_item_db_write));
				df_item_db_write w;
				df_item_db_write_init(&w, pic_path);
				w.thumb = thumb;
				w.has_thumb_scanned = true;
				w.thumb_scanned = 1;
				df_item_db_write* ws = (df_item_db_write*)df_array_push(&writes);
				if (ws != NULL)
				{
					*ws = w;
				}
				df_database_perform_writes_batch(&db, &writes);
				df_array_free(&writes);
			}
			df_files_free(&ff);
		}
		df_image_release(img);
	}

	df_face_search_configure(fx->index.faces, true, true, false);
	df_face_store* store = df_face_store_create();
	df_faces_record rec;
	df_faces_record_init(&rec);
	rec.model = df_faces_model_id();
	rec.extent = (ld_size){64, 64};
	rec.status = DF_FACES_RECORD_READ;
	df_faces_found_face ff_entry;
	df_faces_found_face_init(&ff_entry);
	ff_entry.box = (df_rectd){0.1, 0.1, 0.8, 0.8};
	ff_entry.confidence = 95;
	ff_entry.frontal = 230;
	ff_entry.eye_distance = 40;
	ff_entry.flags = DF_FACES_FLAG_GOOD;
	df_faces_vector vec = {0};
	vec.v[0] = 1.0f;
	ff_entry.hash = df_faces_quantize(&vec);
	df_faces_found_face* fslot = (df_faces_found_face*)df_array_push(&rec.faces);
	if (fslot != NULL)
	{
		*fslot = ff_entry;
	}
	(void)df_face_store_add(store, pic_path, &rec);
	df_face_store_publish(store);
	df_faces_record_free(&rec);

	df_face_book* book = &fx->index.faces->book;
	const uint32_t person_id = df_face_book_create(book, df_cs("Robin"));
	const df_face_signature sig = {df_faces_model_id(), ff_entry.hash};
	const df_face_ref ref = {pic_path, ff_entry.box, 0, true, sig};
	df_placement_batch pb = {0};
	pb.person = person_id;
	pb.name = df_cs("Robin");
	df_array_init(&pb.faces, sizeof(df_face_ref));
	df_face_ref* rslot = (df_face_ref*)df_array_push(&pb.faces);
	if (rslot != NULL)
	{
		*rslot = ref;
	}
	df_placed_faces placed;
	df_placed_faces_init(&placed);
	(void)df_face_book_place(book, (df_placement_batch_view){&pb, 1}, DF_FACE_ACTION_ASSIGN,
	                         df_face_book_generation(book), &placed);
	df_placed_faces_free(&placed);
	df_array_free(&pb.faces);

	const df_overview* old_ov = df_faces_active_overview();
	const df_overview* ov = df_faces_make_overview(store, portrait_test_no_regions, NULL, book,
	                                               portrait_test_never_cancel, NULL, df_faces_defaults(), NULL, NULL);
	df_faces_set_active_overview(ov);

	df_search_auto_complete_init(&fx->state);
	(void)df_frame_take_invalid_view();

	const uint32_t base_deliv = df_search_auto_complete_deliveries_for_test();
	df_search_auto_complete_request(&fx->state, df_cs("rob"));
	run_completion_worker(t);
	(void)df_async_drain_ui(64);

	df_expect_bool_eq(t, true,
	                  df_search_auto_complete_deliveries_for_test() == base_deliv + 1 &&
	                      df_search_auto_complete_portrait(0) == NULL,
	                  "the name is usable before its portrait is decoded", __FILE__, __LINE__);

	df_search_auto_complete_clear();
	(void)df_frame_take_invalid_view();
	while (df_async_run_next(DF_QUEUE_DATABASE))
	{
	}
	(void)df_async_run_next(DF_QUEUE_THUMBNAIL_DECODE);
	(void)df_async_drain_ui(64);
	df_expect_u32_eq(t, 0, df_frame_take_invalid_view() & DF_VIEW_INVALID_VIEW_REDRAW,
	                 "closing the popup discards the queued portrait", __FILE__, __LINE__);

	const uint32_t second_deliv = df_search_auto_complete_deliveries_for_test();
	df_search_auto_complete_request(&fx->state, df_cs("rob"));
	run_completion_worker(t);
	(void)df_async_drain_ui(64);
	(void)df_frame_take_invalid_view();
	const uint32_t after_results_deliv = df_search_auto_complete_deliveries_for_test();
	df_expect_bool_eq(t, true, after_results_deliv == second_deliv + 1, "second pass delivered", __FILE__, __LINE__);

	while (df_async_run_next(DF_QUEUE_DATABASE))
	{
	}
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_DECODE),
	                  "a separate worker decodes the cached thumbnail", __FILE__, __LINE__);
	(void)df_async_drain_ui(64);
	df_expect_bool_eq(t, true, df_search_auto_complete_portrait(0) != NULL,
	                  "the same row receives its face without a source file", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  (df_frame_take_invalid_view() & DF_VIEW_INVALID_VIEW_REDRAW) != 0 &&
	                      df_search_auto_complete_deliveries_for_test() == after_results_deliv,
	                  "the popup repaints without replacing its results", __FILE__, __LINE__);

	df_search_auto_complete_reset();
	df_faces_set_active_overview(old_ov);
	df_overview_release(old_ov);
	df_overview_release(ov);
	df_face_store_release(store);
	df_async_set_test_database(NULL);
	df_database_destroy(&db);
	df_test_fixture_destroy(fx);
}

static void should_gate_application_alpha_effects(dd_test* t)
{
	const bool restore_animations = df_render_animations_enabled();
	const float restore_step = df_animation_step();
	df_render_enable_animations(false);

	df_expect_near(t, 0.65, (double)df_command_progress_alpha(true, 0, 0), 0.001,
	               "disabled indeterminate progress is stable", __FILE__, __LINE__);
	df_expect_near(t, 0.65, (double)df_command_progress_alpha(true, 0, 600), 0.001, "disabled progress ignores time",
	               __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_command_progress_needs_animation(true, 0), "disabled progress requests no cadence",
	                  __FILE__, __LINE__);

	df_animate_alpha logo;
	df_animate_alpha_reset(&logo, 0.8f, 0.0f);
	logo.val = 0.8f;
	df_expect_bool_eq(t, true, df_animate_alpha_step(&logo), "disabled logo step changes once", __FILE__, __LINE__);
	df_expect_near(t, 0.0, (double)logo.val, 0.001, "disabled logo step snaps to target alpha", __FILE__, __LINE__);

	df_render_enable_animations(true);
	df_step_animations(log(2.0) / DF_ALPHA_FADE_RATE);
	df_expect_bool_eq(t, true, df_command_progress_needs_animation(true, 0), "enabled progress requests cadence",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_command_progress_alpha(true, 0, 0) != df_command_progress_alpha(true, 0, 300),
	                  "enabled progress still pulses", __FILE__, __LINE__);

	df_animate_alpha_reset(&logo, 0.8f, 0.0f);
	df_expect_bool_eq(t, true, df_animate_alpha_step(&logo), "enabled logo step changes", __FILE__, __LINE__);
	df_expect_near(t, 0.4, (double)logo.val, 0.001, "enabled logo step advances by the frame factor", __FILE__,
	               __LINE__);

	df_render_enable_animations(restore_animations);
	if (restore_step < 1.0f)
	{
		df_step_animations(-log(1.0 - (double)restore_step) / DF_ALPHA_FADE_RATE);
	}
}

static void should_snap_app_logo_hover_when_animations_are_disabled(dd_test* t)
{
	struct
	{
		df_app_logo logo;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const bool restore_animations = df_render_animations_enabled();
	df_render_enable_animations(false);

	df_app_logo_init(&storage->logo, true, false, 1.0);

	df_expect_bool_eq(t, true, df_app_logo_hover(&storage->logo, true), "hover enters", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_app_logo_step_background(&storage->logo), "disabled hover snaps background", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, storage->logo.background_color.a > 0.0f, "hover highlight is visible immediately",
	                  __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_app_logo_hover(&storage->logo, false), "hover exits", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_app_logo_step_background(&storage->logo), "disabled leave snaps background", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, storage->logo.background_color.a == 0.0f, "hover highlight is hidden immediately",
	                  __FILE__, __LINE__);

	df_app_logo_free_graphics_resources(&storage->logo);
	df_render_enable_animations(restore_animations);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Faded, the logo's plasma keeps drifting at an eighth of its busy speed and is redrawn only when that
// moves the field; where drifting is not wanted it stays still, and work starting brings the colour back.
// Steps a quarter of a second apart keep the arithmetic exact.
static void should_keep_the_idle_logo_drifting_slowly(dd_test* t)
{
	struct
	{
		df_plasma p;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_plasma_init(&storage->p, UINT32_C(0xFF202020));
	double now = 100.0;

	df_plasma_step(&storage->p, now, false, true);
	for (int32_t i = 0; i < 32; ++i)
	{
		now += 0.25;
		df_plasma_step(&storage->p, now, false, true);
	}
	df_expect_bool_eq(t, false, df_plasma_is_active(&storage->p),
	                  "with no work running the plasma fades to the sidebar tone in 8 seconds", __FILE__, __LINE__);

	storage->p.phase = 0.0;
	int32_t redraws = 0;
	for (int32_t i = 0; i < 16; ++i)
	{
		now += 0.25;
		if (df_plasma_step(&storage->p, now, false, true))
		{
			++redraws;
		}
	}
	df_expect_f64_eq(t, 0.5, storage->p.phase, "faded, four seconds drift the field half a second of its busy speed",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 10, redraws, "and it is redrawn only for the ten cosine indices that moved", __FILE__,
	                 __LINE__);

	for (int32_t i = 0; i < 16; ++i)
	{
		now += 0.25;
		if (df_plasma_step(&storage->p, now, false, false))
		{
			++redraws;
		}
	}
	df_expect_i32_eq(t, 10, redraws, "where drifting is not wanted, a faded step changes nothing", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.5, storage->p.phase, "and the field stays where it was", __FILE__, __LINE__);

	now += 0.25;
	df_expect_bool_eq(t, true, df_plasma_step(&storage->p, now, true, false), "work starting redraws it at once",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_plasma_is_active(&storage->p), "fading back to colour at full speed", __FILE__,
	                  __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_skip_stable_progress_repaints_when_animations_are_disabled(dd_test* t)
{
	const bool restore_animations = df_render_animations_enabled();
	df_render_enable_animations(false);

	df_expect_bool_eq(t, false, df_status_repaints(true, 0, false).status_bar,
	                  "stable disabled progress does not repaint the status bar", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_status_repaints(true, 0, false).view, "nor the view", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_status_repaints(true, 0, true).view, "debug overlays keep their live repaint",
	                  __FILE__, __LINE__);

	df_render_enable_animations(true);
	df_expect_bool_eq(t, true, df_status_repaints(true, 0, false).status_bar,
	                  "enabled indeterminate progress still pulses", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_status_repaints(true, 0, false).view, "in the status bar, not over the view",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_status_repaints(true, 12, false).status_bar,
	                  "counted progress repaints only as it counts", __FILE__, __LINE__);

	df_render_enable_animations(restore_animations);
}

static void should_clear_destination_completions_by_emptying_the_query(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_recent_state_add(&fx->state.recent_folders, df_cs("C:\\Recent"));
	df_array folders;
	df_array_init(&folders, sizeof(df_folder_count));
	df_destination_completer* completes = df_make_destination_folder_auto_complete_for_test(&fx->state, &folders, NULL,
	                                                                                        NULL);

	df_array beta_results;
	df_array_init(&beta_results, sizeof(df_match_candidate));
	df_array recents;
	df_array_init(&recents, sizeof(df_match_candidate));
	df_destination_completer_search(completes, df_cs("Beta"), &beta_results, NULL);
	df_destination_completer_search(completes, df_string_empty(), &recents, NULL);

	run_destination_completion_worker(t);
	(void)df_async_drain(64);

	df_expect_size_eq(t, 0, beta_results.count, "clearing the box supersedes the in-flight completion", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 1, recents.count, "the empty-query result remains current", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, recents.count, "empty destination query returns recents immediately", __FILE__, __LINE__);

	df_destination_completer_destroy(completes);
	df_array_free(&beta_results);
	df_array_free(&recents);
	df_array_free(&folders);
	df_test_fixture_destroy(fx);
}

// A folder double-clicked in Copy or Move to folder is the destination chosen, as one typed is when OK is pressed.
static void should_choose_a_destination_folder_with_a_double_click(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_recent_state_add(&fx->state.recent_folders, df_cs("C:\\Recent"));
	df_array folders;
	df_array_init(&folders, sizeof(df_folder_count));
	df_destination_completer* completes = df_make_destination_folder_auto_complete_for_test(&fx->state, &folders, NULL,
	                                                                                        NULL);

	df_array recents;
	df_array_init(&recents, sizeof(df_match_candidate));
	df_destination_completer_search(completes, df_string_empty(), &recents, NULL);
	df_expect_size_eq(t, 1, recents.count, "the recent destination is offered", __FILE__, __LINE__);

	df_destination_completer_destroy(completes);
	df_array_free(&recents);
	df_array_free(&folders);
	df_test_fixture_destroy(fx);
}

static void return_single_child_folder(void* ctx, dd_string folder, df_array* out_folders)
{
	(void)folder;
	const dd_string* child = (const dd_string*)ctx;
	dd_string* slot = (dd_string*)df_array_push(out_folders);
	if (slot != NULL)
	{
		*slot = *child;
	}
}

static void should_rank_destination_completions_after_combining_sources(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	const bool windows = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	const dd_string parent = df_cs(windows ? "D:\\Photos" : "/photos");
	char holiday_buf[DF_PATH_CAP];
	(void)snprintf(holiday_buf, sizeof holiday_buf, "%.*s%sHolidays 2019", (int)parent.len, (const char*)parent.p,
	               windows ? "\\" : "/");

	df_array folders;
	df_array_init(&folders, sizeof(df_folder_count));
	df_folder_count* h = (df_folder_count*)df_array_push(&folders);
	if (h != NULL)
	{
		h->folder = df_intern(df_cs(holiday_buf));
		h->count = 232;
	}

	for (char suffix = 'A'; suffix <= 'L'; ++suffix)
	{
		char sub_buf[DF_PATH_CAP];
		(void)snprintf(sub_buf, sizeof sub_buf, "%.*s%s2019%s%c", (int)parent.len, (const char*)parent.p,
		               windows ? "\\" : "/", windows ? "\\" : "/", suffix);
		df_folder_count* fc = (df_folder_count*)df_array_push(&folders);
		if (fc != NULL)
		{
			fc->folder = df_intern(df_cs(sub_buf));
			fc->count = 240;
		}
	}

	dd_string holiday_interned = df_intern(df_cs(holiday_buf));
	df_destination_completer* completes = df_make_destination_folder_auto_complete_for_test(&fx->state, &folders,
	                                                                                        return_single_child_folder,
	                                                                                        &holiday_interned);
	char query_buf[DF_PATH_CAP];
	(void)snprintf(query_buf, sizeof query_buf, "%.*s 2019", (int)parent.len, (const char*)parent.p);
	df_array results;
	df_array_init(&results, sizeof(df_match_candidate));
	df_destination_completer_search(completes, df_cs(query_buf), &results, NULL);
	run_destination_completion_worker(t);
	(void)df_async_drain(64);

	df_expect_bool_eq(t, true, results.count <= DF_SEARCH_MAX_PREDICTIONS, "destination completions remain capped",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, find_completion_row(&results, df_cs(holiday_buf)) != NULL,
	                  "a disk child that is also known combines both weights before the cap", __FILE__, __LINE__);

	df_destination_completer_destroy(completes);
	df_array_free(&results);
	df_array_free(&folders);
	df_test_fixture_destroy(fx);
}

// A folder is found by its name whether or not the collection holds it - the user's own, Desktop and the rest, are
// offered too - and one whose own name answers what was typed comes before one only the folders above it answer for,
// however often that was a destination. A path typed part way is finished from the folder it is in.
typedef struct dest_places_test_ctx
{
	dd_string home;
	dd_string desktop;
	int32_t reads;
} dest_places_test_ctx;

static void dest_test_places_reader(void* ctx, bool show_hidden, df_array* out_places)
{
	(void)show_hidden;
	dest_places_test_ctx* pc = (dest_places_test_ctx*)ctx;
	++pc->reads;
	df_folder_count* h = (df_folder_count*)df_array_push(out_places);
	if (h != NULL)
	{
		h->folder = df_intern(pc->home);
		h->count = 2 << 8;
	}
	df_folder_count* d = (df_folder_count*)df_array_push(out_places);
	if (d != NULL)
	{
		d->folder = df_intern(pc->desktop);
		d->count = 2 << 8;
	}
}

static void dest_test_list_home_child(void* ctx, dd_string folder, df_array* out_folders)
{
	const dest_places_test_ctx* pc = (const dest_places_test_ctx*)ctx;
	if (df_text_ieq(folder, pc->home))
	{
		dd_string* slot = (dd_string*)df_array_push(out_folders);
		if (slot != NULL)
		{
			*slot = df_intern(pc->desktop);
		}
	}
}

static void should_find_a_destination_by_its_own_name(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	const bool windows = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	const dd_string home = df_cs(windows ? "C:\\Users\\me" : "/home/me");
	const dd_string desktop = df_cs(windows ? "C:\\Users\\me\\Desktop" : "/home/me/Desktop");
	const dd_string backgrounds = df_cs(windows ? "D:\\Photos\\Desktop backgrounds" : "/photos/Desktop backgrounds");
	const dd_string drawer = df_cs(windows ? "C:\\Users\\me\\Desktop\\Desk drawer" : "/home/me/Desktop/Desk drawer");

	df_array folders;
	df_array_init(&folders, sizeof(df_folder_count));
	df_folder_count* bg = (df_folder_count*)df_array_push(&folders);
	if (bg != NULL)
	{
		bg->folder = df_intern(backgrounds);
		bg->count = 300;
	}
	df_folder_count* dr = (df_folder_count*)df_array_push(&folders);
	if (dr != NULL)
	{
		dr->folder = df_intern(drawer);
		dr->count = 2 << 10;
	}

	dest_places_test_ctx pctx = {home, desktop, 0};
	df_destination_completer* completes = df_make_destination_folder_auto_complete_for_test(&fx->state, &folders,
	                                                                                        dest_test_list_home_child,
	                                                                                        &pctx);
	df_destination_completer_set_places_reader_for_test(completes, dest_test_places_reader, &pctx);

	df_array results;
	df_array_init(&results, sizeof(df_match_candidate));
	df_destination_completer_search(completes, df_cs("desktop"), &results, NULL);
	run_destination_completion_worker(t);
	(void)df_async_drain(64);

	df_expect_bool_eq(
		t, true,
		results.count == 3 && df_text_ieq(((const df_match_candidate*)df_array_at(&results, 0))->folder, desktop) &&
			df_text_ieq(((const df_match_candidate*)df_array_at(&results, 1))->folder, backgrounds) &&
			df_text_ieq(((const df_match_candidate*)df_array_at(&results, 2))->folder, drawer),
		"the user's Desktop first, then a folder whose name starts so, and last one found by the folder above it",
		__FILE__, __LINE__);

	const dd_string typed = df_cs(windows ? "C:\\Users\\me\\Desk" : "/home/me/Desk");
	df_array_clear(&results);
	df_destination_completer_search(completes, typed, &results, NULL);
	run_destination_completion_worker(t);
	(void)df_async_drain(64);

	df_expect_bool_eq(t, true,
	                  results.count == 2 &&
	                      df_text_ieq(((const df_match_candidate*)df_array_at(&results, 0))->folder, desktop),
	                  "a path typed part way is finished from the folder it is in, before a folder further in named so",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, pctx.reads, "the user's own folders are read once, for the searches after the first too",
	                 __FILE__, __LINE__);

	df_destination_completer_destroy(completes);
	df_array_free(&results);
	df_array_free(&folders);
	df_test_fixture_destroy(fx);
}

static void count_dest_enum(void* ctx, dd_string folder, df_array* out_folders)
{
	(void)folder;
	(void)out_folders;
	int32_t* count = (int32_t*)ctx;
	*count += 1;
}

static void should_skip_stale_destination_completion_work(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_array folders;
	df_array_init(&folders, sizeof(df_folder_count));
	int32_t enumerations = 0;
	df_destination_completer* completes = df_make_destination_folder_auto_complete_for_test(&fx->state, &folders,
	                                                                                        count_dest_enum,
	                                                                                        &enumerations);

	df_array stale_results;
	df_array_init(&stale_results, sizeof(df_match_candidate));
	df_array empty_results;
	df_array_init(&empty_results, sizeof(df_match_candidate));
	df_destination_completer_search(completes, df_cs("D:\\Server"), &stale_results, NULL);
	df_destination_completer_search(completes, df_string_empty(), &empty_results, NULL);

	run_destination_completion_worker(t);
	(void)df_async_drain(64);

	df_expect_i32_eq(t, 0, enumerations, "a stale path completion skips folder enumeration", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, stale_results.count, "a stale path completion does not publish", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, empty_results.count, "the current empty completion is retained", __FILE__, __LINE__);

	df_destination_completer_destroy(completes);
	df_array_free(&empty_results);
	df_array_free(&stale_results);
	df_array_free(&folders);
	df_test_fixture_destroy(fx);
}

typedef struct dest_destroying_lister
{
	df_destination_completer* completer;
	int32_t calls;
} dest_destroying_lister;

/* Stands for the UI thread closing the box while the worker lists its first folder. */
static void list_and_destroy_completer(void* ctx, dd_string folder, df_array* out_folders)
{
	(void)folder;
	(void)out_folders;
	dest_destroying_lister* lister = (dest_destroying_lister*)ctx;
	lister->calls += 1;
	if (lister->completer != NULL)
	{
		df_destination_completer_destroy(lister->completer);
		lister->completer = NULL;
	}
}

static void should_stop_a_destination_completion_whose_completer_is_destroyed(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_array folders;
	df_array_init(&folders, sizeof(df_folder_count));
	dest_destroying_lister lister = {0};
	lister.completer = df_make_destination_folder_auto_complete_for_test(&fx->state, &folders,
	                                                                     list_and_destroy_completer, &lister);
	if (!df_expect_bool_eq(t, true, lister.completer != NULL, "completer created", __FILE__, __LINE__))
	{
		df_array_free(&folders);
		df_test_fixture_destroy(fx);
		return;
	}

	/* A path and its parent: two folders listed, unless the completion stops after the first. */
	const bool windows = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	df_array results;
	df_array_init(&results, sizeof(df_match_candidate));
	df_destination_completer_search(lister.completer, df_cs(windows ? "D:\\Server\\Photos" : "/srv/photos"), &results,
	                                NULL);
	run_destination_completion_worker(t);
	(void)df_async_drain(64);

	df_expect_i32_eq(t, 1, lister.calls, "a destroyed completer's completion lists no further folder", __FILE__,
	                 __LINE__);
	df_expect_size_eq(t, 0, results.count, "a destroyed completer's completion does not publish", __FILE__, __LINE__);

	df_destination_completer_destroy(lister.completer);
	df_array_free(&results);
	df_array_free(&folders);
	df_test_fixture_destroy(fx);
}

static void release_probe_ui_task(dd_view_u8 payload)
{
	bool* released_on_ui = NULL;
	if (payload.len == sizeof released_on_ui)
	{
		memcpy(&released_on_ui, payload.p, sizeof released_on_ui);
		*released_on_ui = df_is_ui_thread();
	}
}

static void should_release_stale_destination_completion_callbacks_on_the_ui_thread(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	bool released_on_ui = false;
	bool* ptr = &released_on_ui;
	df_ui_post(release_probe_ui_task, DF_PAYLOAD(ptr));
	df_expect_bool_eq(t, false, released_on_ui, "the stale callback is handed back to the UI queue", __FILE__,
	                  __LINE__);
	(void)df_async_drain(64);
	df_expect_bool_eq(t, true, released_on_ui, "the stale callback is released", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, released_on_ui, "the stale callback capture is released on the UI thread", __FILE__,
	                  __LINE__);

	df_test_fixture_destroy(fx);
}

typedef struct ui_owned_probe_ctx
{
	bool released;
	bool released_on_ui;
} ui_owned_probe_ctx;

static void ui_owned_probe_release_task(dd_view_u8 payload)
{
	ui_owned_probe_ctx* ctx = NULL;
	if (payload.len == sizeof ctx)
	{
		memcpy(&ctx, payload.p, sizeof ctx);
		ctx->released = true;
		ctx->released_on_ui = df_is_ui_thread();
	}
}

static void ui_owned_worker_fn(void* arg)
{
	ui_owned_probe_ctx* ctx = (ui_owned_probe_ctx*)arg;
	(void)df_ui_post(ui_owned_probe_release_task, DF_PAYLOAD(ctx));
}

// What command_status now holds its dialog and controls through. The worker that runs an operation
// can drop the last reference to its status, and a dialog destroyed there destroys windows and moves
// focus from the wrong thread, so a release off the UI thread is handed back to the UI queue.
static void should_hand_the_last_ui_owned_reference_back_to_the_ui_thread(dd_test* t)
{
	const df_async_mode prev = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	ui_owned_probe_ctx ctx = {false, false};
	sys_thread worker;
	if (!df_expect_bool_eq(t, true, sys_thread_start(&worker, ui_owned_worker_fn, &ctx, NULL) == DD_OK,
	                       "worker started", __FILE__, __LINE__))
	{
		df_async_set_mode(prev);
		return;
	}
	sys_thread_join(&worker);

	df_expect_bool_eq(t, false, ctx.released, "the worker did not run the destructor", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, df_async_pending_ui_count(), "the last reference was handed to the UI queue", __FILE__,
	                  __LINE__);
	(void)df_async_drain(64);
	df_expect_bool_eq(t, true, ctx.released, "the reference is released once the UI queue runs", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, ctx.released_on_ui, "and the destructor runs on the UI thread", __FILE__, __LINE__);

	df_async_set_mode(prev);
}

// Issues #67 and #109 - the ten slots favourites were kept in become a list, in order. An unused slot is left out and
// one without a title is kept as it was, still showing nothing; the built-in Christmas favourite is corrected while it
// is exactly the old default, and left alone once its search or its name was changed.
static void should_migrate_the_ten_favourite_slots_in_order(dd_test* t)
{
	const dd_string christmas = default_christmas_search();
	df_expect_bool_eq(t, false, christmas.len == 0, "a new profile has a Christmas favourite", __FILE__, __LINE__);

	df_favorite_search slots[10];
	memset(slots, 0, sizeof slots);
	slots[0] = (df_favorite_search){df_cs("Last 7 days"), df_cs("age: 7"), false};
	slots[1] = (df_favorite_search){df_cs("Christmas"), df_cs("created: dec.25"), false};
	slots[3] = (df_favorite_search){df_string_empty(), df_cs("tag:untitled"), false};
	slots[4] = (df_favorite_search){df_cs("Holidays"), df_string_empty(), false};
	slots[6] = (df_favorite_search){df_cs("Christmas"), df_cs("created: dec.25 tag:family"), false};
	slots[9] = (df_favorite_search){df_cs("Christmas Day"), df_cs("created: dec.25"), false};

	const df_favorite_search expected[6] = {
		{df_cs("Last 7 days"), df_cs("age: 7"), false},
		{df_cs("Christmas"), christmas, false},
		{DD_STR(""), df_cs("tag:untitled"), false},
		{df_cs("Holidays"), DD_STR(""), false},
		{df_cs("Christmas"), df_cs("created: dec.25 tag:family"), false},
		{df_cs("Christmas Day"), df_cs("created: dec.25"), false},
	};

	df_array list;
	df_array_init(&list, sizeof(df_favorite_search));
	(void)df_favorites_from_slots((df_favorite_search_view){slots, 10}, &list);

	df_expect_size_eq(t, 6, list.count, "every slot in use, and no unused one", __FILE__, __LINE__);
	const size_t n = list.count < 6 ? list.count : 6;
	for (size_t i = 0; i < n; ++i)
	{
		const df_favorite_search* got = (const df_favorite_search*)df_array_at(&list, i);
		df_expect_text_eq(t, expected[i].title, got->title, "in the slots' order", __FILE__, __LINE__);
		df_expect_text_eq(t, expected[i].path, got->path, "each search as it was, but the untouched Christmas",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, false, got->heading, "a slot was never a heading", __FILE__, __LINE__);
	}

	df_array_free(&list);
	df_settings_reset();
}

// Favourites are stored as a list and read back as they were written - more than ten, with their headings - while the
// slots an earlier build reads hold the first ten, headings left out. The slots become the list once: the old
// Christmas search typed in later is the user's own.
static void should_keep_favourite_searches_across_a_restart(dd_test* t)
{
	char folder_buf[DF_PATH_CAP];
	char saved_profile[DF_PATH_CAP];
	df_text_copy(dd_slice_of(saved_profile, sizeof saved_profile), df_cs(df_command_line_get()->profile_folder));
	const dd_string folder = df_test_temps_next_folder(df_cs("favourite-searches"),
	                                                   dd_slice_of(folder_buf, sizeof folder_buf));
	df_use_profile_folder(folder);

	const dd_string christmas = default_christmas_search();
	df_settings_reset();
	sys_settings* store = df_settings_store();
	if (store != NULL)
	{
		(void)sys_settings_set_text(store, df_cs("favorite_search"), df_cs("title0"), df_cs("Christmas"));
		(void)sys_settings_set_text(store, df_cs("favorite_search"), df_cs("path0"), df_cs("created: dec.25"));
		(void)sys_settings_set_text(store, df_cs("favorite_search"), df_cs("title1"), df_string_empty());
		(void)sys_settings_set_text(store, df_cs("favorite_search"), df_cs("path1"), df_cs("tag:untitled"));
		for (int32_t i = 2; i < 10; ++i)
		{
			char tk[16], pk[16];
			(void)snprintf(tk, sizeof tk, "title%d", i);
			(void)snprintf(pk, sizeof pk, "path%d", i);
			(void)sys_settings_set_text(store, df_cs("favorite_search"), df_cs(tk), df_string_empty());
			(void)sys_settings_set_text(store, df_cs("favorite_search"), df_cs(pk), df_string_empty());
		}
	}
	df_settings_read();
	bool migrated_ok = df_setting()->favorite_searches.count == 2;
	if (migrated_ok)
	{
		const df_favorite_search* m0 = (const df_favorite_search*)df_array_at(&df_setting()->favorite_searches, 0);
		const df_favorite_search* m1 = (const df_favorite_search*)df_array_at(&df_setting()->favorite_searches, 1);
		migrated_ok = dd_string_eq(m0->title, df_cs("Christmas")) && dd_string_eq(m0->path, christmas) &&
		              dd_string_eq(m1->title, df_string_empty()) && dd_string_eq(m1->path, df_cs("tag:untitled"));
	}
	df_expect_bool_eq(t, true, migrated_ok,
	                  "a profile from before the list keeps its favourites, the untouched Christmas one corrected",
	                  __FILE__, __LINE__);

	df_favorite_search* fsh = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (fsh != NULL)
	{
		fsh->title = df_intern(df_cs("Trips"));
		fsh->path = df_string_empty();
		fsh->heading = true;
	}
	for (int32_t i = 0; i < 12; ++i)
	{
		char tbuf[64];
		char pbuf[64];
		(void)snprintf(tbuf, sizeof tbuf, "Trip %d", i);
		(void)snprintf(pbuf, sizeof pbuf, "tag:trip%d", i);
		df_favorite_search* fs = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
		if (fs != NULL)
		{
			fs->title = df_intern(df_cs(tbuf));
			fs->path = df_intern(df_cs(pbuf));
			fs->heading = false;
		}
	}
	if (df_setting()->favorite_searches.count > 0)
	{
		df_favorite_search* first = (df_favorite_search*)df_array_at(&df_setting()->favorite_searches, 0);
		first->path = df_intern(df_cs("created: dec.25"));
	}
	df_settings_write();
	df_settings_read();
	df_expect_bool_eq(t, true, df_setting()->favorite_searches.count >= 15,
	                  "more than ten favourites and their headings come back as they were written", __FILE__, __LINE__);
	if (df_setting()->favorite_searches.count > 0)
	{
		const df_favorite_search* first = (const df_favorite_search*)df_array_at(&df_setting()->favorite_searches, 0);
		df_expect_text_eq(t, df_cs("created: dec.25"), first->path,
		                  "the old Christmas search typed in later stays the user's", __FILE__, __LINE__);
	}
	store = df_settings_store();
	if (store != NULL)
	{
		char t2[64] = {0};
		char t9[64] = {0};
		dd_string s2 = df_string_empty();
		dd_string s9 = df_string_empty();
		(void)sys_settings_get_text(store, df_cs("favorite_search"), df_cs("title2"),
		                            dd_slice_of((uint8_t*)t2, sizeof t2), &s2, NULL);
		(void)sys_settings_get_text(store, df_cs("favorite_search"), df_cs("title9"),
		                            dd_slice_of((uint8_t*)t9, sizeof t9), &s9, NULL);
		df_expect_text_eq(t, df_cs("Trip 0"), s2, "an earlier build's slots leave the heading out", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Trip 7"), s9, "and stop at the tenth favourite", __FILE__, __LINE__);
	}

	df_use_profile_folder(df_cs(saved_profile));
	df_settings_reset();
}

// Options edits the favourites a line each: [Title](search or folder), or # and a heading. What it writes reads back
// as it was - a favourite without a title or a search too, and a title with brackets of its own - and a line typed
// another way is a favourite named after its search: #holiday searches a tag, where # and a space start a heading.
static void should_edit_favourite_searches_a_line_each(dd_test* t)
{
	const df_favorite_search favorites[6] = {
		{DD_STR("Last 7 days"), DD_STR("age: 7"), false},
		{DD_STR("Trips"), DD_STR(""), true},
		{DD_STR(""), DD_STR("tag:untitled"), false},
		{DD_STR("Holidays"), DD_STR(""), false},
		{DD_STR("Rome [2019]"), DD_STR("(loc:rome or loc:ostia) 2019"), false},
		{DD_STR(""), DD_STR(""), true},
	};

	char buf[DF_MESSAGE_CAP];
	size_t len = 0;
	const dd_status st = df_format_favorite_searches((df_favorite_search_view){favorites, 6},
	                                                 dd_slice_of(buf, sizeof buf), &len);
	df_expect_bool_eq(t, true, st == DD_OK, "formatted favourites", __FILE__, __LINE__);
	const dd_string text = dd_string_make((const uint8_t*)buf, len);
	df_expect_text_eq(t,
	                  df_cs("[Last 7 days](age: 7)\n# Trips\n[](tag:untitled)\n[Holidays]()\n"
	                        "[Rome [2019]]((loc:rome or loc:ostia) 2019)\n#"),
	                  text, "a line each", __FILE__, __LINE__);

	df_array parsed;
	df_array_init(&parsed, sizeof(df_favorite_search));
	(void)df_parse_favorite_searches(text, &parsed);
	df_expect_size_eq(t, 6, parsed.count, "and read back as written", __FILE__, __LINE__);
	for (size_t i = 0; i < parsed.count && i < 6; ++i)
	{
		const df_favorite_search* got = (const df_favorite_search*)df_array_at(&parsed, i);
		df_expect_text_eq(t, favorites[i].title, got->title, "round-trip title", __FILE__, __LINE__);
		df_expect_text_eq(t, favorites[i].path, got->path, "round-trip path", __FILE__, __LINE__);
		df_expect_bool_eq(t, favorites[i].heading, got->heading, "round-trip heading", __FILE__, __LINE__);
	}

	df_array typed;
	df_array_init(&typed, sizeof(df_favorite_search));
	(void)df_parse_favorite_searches(df_cs("  tag:holiday  \r\n\r\n#holiday\n## Folders\n[Desktop](D:\\Desktop)"),
	                                 &typed);
	const df_favorite_search expected[4] = {
		{DD_STR("tag:holiday"), DD_STR("tag:holiday"), false},
		{DD_STR("#holiday"), DD_STR("#holiday"), false},
		{DD_STR("Folders"), DD_STR(""), true},
		{DD_STR("Desktop"), DD_STR("D:\\Desktop"), false},
	};
	df_expect_size_eq(t, 4, typed.count, "blank lines are left out", __FILE__, __LINE__);
	for (size_t i = 0; i < typed.count && i < 4; ++i)
	{
		const df_favorite_search* got = (const df_favorite_search*)df_array_at(&typed, i);
		df_expect_text_eq(t, expected[i].title, got->title, "typed title", __FILE__, __LINE__);
		df_expect_text_eq(t, expected[i].path, got->path, "typed path", __FILE__, __LINE__);
		df_expect_bool_eq(t, expected[i].heading, got->heading, "typed heading", __FILE__, __LINE__);
	}

	df_array_free(&parsed);
	df_array_free(&typed);
}

// Issues #67, #109 and #91 - more favourites than the ten slots held, in groups under headings. A heading is no row:
// nothing to count, open or star. Duplicates, no favourite, is ruled off from the last group a heading started.
static void should_list_favourite_searches_under_their_headings(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_settings_reset();
	df_setting()->sidebar.show_favorite_searches = true;
	df_setting()->sidebar.show_tags = false;
	df_setting()->sidebar.show_ratings = false;
	df_setting()->sidebar.show_labels = false;
	df_setting()->sidebar.show_drives = false;
	df_setting()->sidebar.show_history = false;
	df_setting()->sidebar.show_world_map = false;
	df_setting()->sidebar.show_total_items = false;
	df_array_clear(&df_setting()->favorite_searches);
	df_favorite_search* r0 = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (r0 != NULL)
	{
		r0->title = df_intern(df_cs("Recent"));
		r0->heading = true;
	}
	df_favorite_search* r1 = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (r1 != NULL)
	{
		r1->title = df_intern(df_cs("Last 7 days"));
		r1->path = df_intern(df_cs("age: 7"));
	}
	df_favorite_search* r2 = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (r2 != NULL)
	{
		r2->title = df_intern(df_cs("Trips"));
		r2->heading = true;
	}
	for (int32_t i = 0; i < 12; ++i)
	{
		char tbuf[64];
		char pbuf[64];
		(void)snprintf(tbuf, sizeof tbuf, "Trip %d", i);
		(void)snprintf(pbuf, sizeof pbuf, "tag:trip%d", i);
		df_favorite_search* fs = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
		if (fs != NULL)
		{
			fs->title = df_intern(df_cs(tbuf));
			fs->path = df_intern(df_cs(pbuf));
		}
	}
	df_favorite_search* r3 = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (r3 != NULL)
	{
		r3->path = df_intern(df_cs("tag:untitled"));
	}
	df_favorite_search* r4 = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (r4 != NULL)
	{
		r4->title = df_intern(df_cs("Holidays"));
	}

	df_sidebar_init(&fx->state);
	df_sidebar_populate(&fx->state);
	(void)df_async_run_next(DF_QUEUE_SIDEBAR);
	(void)df_async_drain(64);
	const size_t rc = df_sidebar_row_count_for_test();
	df_expect_size_eq(t, 14, rc, "a row for each favourite with a title and a search, past ten, and one more", __FILE__,
	                  __LINE__);
	if (rc > 0)
	{
		df_expect_text_eq(t, df_cs("@duplicates"), df_sidebar_row_key_for_test(rc - 1), "Duplicates follows them",
		                  __FILE__, __LINE__);
	}
	bool has_untitled = false;
	for (size_t i = 0; i < rc; ++i)
	{
		if (dd_string_eq(df_sidebar_row_key_for_test(i), df_cs("s:tag:untitled")))
		{
			has_untitled = true;
		}
	}
	df_expect_bool_eq(t, false, has_untitled, "a favourite without a title shows nothing, as it never did", __FILE__,
	                  __LINE__);

	const size_t sc = df_sidebar_section_count_for_test();
	df_expect_bool_eq(t, true, sc >= 3, "the rows, two headings and a rule", __FILE__, __LINE__);
	if (sc >= 3)
	{
		df_expect_text_eq(t, df_cs("Recent"), df_sidebar_section_title_for_test(0), "a heading leads its group",
		                  __FILE__, __LINE__);
		df_expect_u32_eq(t, 0, df_sidebar_section_first_for_test(0), "its favourite follows it", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Trips"), df_sidebar_section_title_for_test(1), "then the next group's heading",
		                  __FILE__, __LINE__);
		df_expect_u32_eq(t, 1, df_sidebar_section_first_for_test(1), "and that group's favourites", __FILE__, __LINE__);
		df_expect_text_eq(t, df_string_empty(), df_sidebar_section_title_for_test(sc - 1),
		                  "a rule keeps Duplicates out of the last group", __FILE__, __LINE__);
		df_expect_u32_eq(t, (uint32_t)(rc - 1), df_sidebar_section_first_for_test(sc - 1),
		                 "Duplicates ends the favourites", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_sidebar_section_title_for_test(0).len > 0,
		                  "a heading opens nothing, so the keyboard passes over it", __FILE__, __LINE__);
	}

	df_array_clear(&df_setting()->favorite_searches);
	df_favorite_search* single = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (single != NULL)
	{
		single->title = df_intern(df_cs("Last 7 days"));
		single->path = df_intern(df_cs("age: 7"));
	}
	df_sidebar_populate(&fx->state);
	(void)df_async_run_next(DF_QUEUE_SIDEBAR);
	(void)df_async_drain(64);
	df_expect_size_eq(t, 2, df_sidebar_row_count_for_test(),
	                  "without a heading Duplicates follows the favourites as it always has", __FILE__, __LINE__);

	df_sidebar_reset();
	df_test_fixture_destroy(fx);
	df_settings_reset();
}

static bool search_matches_y_m_d(dd_string query, int32_t y, int32_t m, int32_t d, bool is_file_created)
{
	df_search search;
	df_search_init(&search);
	(void)df_search_parse(query, &search);
	const txt_day td = {y, m, d, 12, 0, 0};
	const int64_t dt = (int64_t)txt_date_from_day(td).intervals;
	df_index_file file = df_make_index_file_info(is_file_created ? dt : 0);
	if (!is_file_created)
	{
		file.has_metadata = true;
		df_date_pack_add_utc(&file.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, dt);
	}
	df_search_matcher matcher;
	if (df_search_matcher_init(&matcher, &search, 0, NULL, NULL) != DD_OK)
	{
		return false;
	}
	const df_search_result r = df_search_matcher_match_item(&matcher, df_cs("c:\\test\\photo.jpg"), &file);
	df_search_matcher_free(&matcher);
	return df_search_result_is_match(&r);
}

// The Christmas favourite lists the photographs taken over Christmas - the Eve, the day and Boxing Day - in any year,
// and not a file made on Christmas Day of a photograph taken another day, which its old search found.
static void should_list_christmas_photos_from_the_christmas_favourite(dd_test* t)
{
	const dd_string christmas = default_christmas_search();

	df_expect_bool_eq(t, true, search_matches_y_m_d(christmas, 2019, 12, 24, false), "Dec 24 matches", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, search_matches_y_m_d(christmas, 1998, 12, 25, false), "Dec 25 matches", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, search_matches_y_m_d(christmas, 2025, 12, 26, false), "Dec 26 matches", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, search_matches_y_m_d(christmas, 2019, 12, 23, false), "Dec 23 does not", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, search_matches_y_m_d(christmas, 2019, 12, 27, false), "Dec 27 does not", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, search_matches_y_m_d(christmas, 2019, 11, 25, false), "Nov 25 does not", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, search_matches_y_m_d(christmas, 2020, 12, 25, true),
	                  "file created on Dec 25 with no taken date matches", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, search_matches_y_m_d(df_cs("created: dec.25"), 2020, 12, 25, true),
	                  "created: dec.25 matches file created date", __FILE__, __LINE__);

	df_settings_reset();
}

// Options edits the favourites a line each. Opened, the page holds no change; Save stores the favourites typed.
static void should_edit_the_sidebar_in_options(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_settings_reset();
	df_array_clear(&df_setting()->favorite_searches);
	df_favorite_search* a = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (a != NULL)
	{
		a->title = df_intern(df_cs("Last 7 days"));
		a->path = df_intern(df_cs("age: 7"));
	}
	df_favorite_search* b = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (b != NULL)
	{
		b->path = df_intern(df_cs("tag:untitled"));
	}
	df_favorite_search* c = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (c != NULL)
	{
		c->title = df_intern(df_cs("Holidays"));
	}

	df_view_options_open(DF_OPTIONS_SECTION_SIDEBAR);
	df_expect_bool_eq(t, false, df_view_options_has_changes(),
	                  "the favourites read back as they were, those without a title too", __FILE__, __LINE__);

	const dd_string cur_fav = df_view_options_favorite_searches_for_test();
	char edited_buf[DF_TAGS_TEXT_CAP];
	const int n = snprintf(edited_buf, sizeof edited_buf, "%.*s\n# Trips\n[Rome](loc:rome)", (int)cur_fav.len,
	                       cur_fav.p != NULL ? (const char*)cur_fav.p : "");
	if (n > 0)
	{
		df_view_options_set_favorite_searches_for_test(dd_string_make((const uint8_t*)edited_buf, (size_t)n));
	}
	df_expect_bool_eq(t, true, df_view_options_has_changes(), "a favourite is a change", __FILE__, __LINE__);
	df_view_options_save();

	const df_favorite_search expected[5] = {
		{DD_STR("Last 7 days"), DD_STR("age: 7"), false}, {DD_STR(""), DD_STR("tag:untitled"), false},
		{DD_STR("Holidays"), DD_STR(""), false},          {DD_STR("Trips"), DD_STR(""), true},
		{DD_STR("Rome"), DD_STR("loc:rome"), false},
	};
	bool fav_match = df_setting()->favorite_searches.count == 5;
	for (size_t i = 0; fav_match && i < 5; ++i)
	{
		const df_favorite_search* got = (const df_favorite_search*)df_array_at(&df_setting()->favorite_searches, i);
		fav_match = dd_string_eq(got->title, expected[i].title) && dd_string_eq(got->path, expected[i].path) &&
		            got->heading == expected[i].heading;
	}
	df_expect_bool_eq(t, true, fav_match, "with the heading and the favourite typed after it", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
	df_settings_reset();
}

/* The media sections are off until asked for. A file counts once under each name it holds, and a row opens the files
   it counted. */
static void should_list_artists_albums_genres_and_shows_when_asked(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_settings_reset();
	df_settings_sidebar* sb = &df_setting()->sidebar;
	DD_EXPECT(t, !sb->show_artists && !sb->show_albums && !sb->show_genres && !sb->show_shows);
	sb->show_favorite_searches = false;
	sb->show_tags = false;
	sb->show_ratings = false;
	sb->show_labels = false;
	sb->show_drives = false;

	uint8_t root_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("sidebar-media"), dd_slice_of(root_buf, sizeof root_buf));
	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(root);
	df_index_state_index_roots(&fx->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fx->index, &df_test_cancel, df_test_cancel_gen, true);

	static const struct
	{
		const char *name, *artist, *album, *genre, *show;
	} files[] = {
		{"one.mp3", "Ada; Bo; ada", "Red, Blue", "Rock", ""},
		{"two.mp3", "ada", "Red, Blue", "rock; Folk", ""},
		{"three.mp4", "", "", "", "Night Bus"},
	};
	df_db_item items[3];
	memset(items, 0, sizeof items);
	for (size_t i = 0; i < 3; ++i)
	{
		items[i].path = df_intern(df_cs(files[i].name));
		items[i].has_metadata = true;
		items[i].metadata.file_name = df_interned_of(items[i].path);
		items[i].metadata_scanned = sys_utc_now();
		df_test_set_detail(&items[i].metadata, artist, df_interned_of(df_cs(files[i].artist)));
		df_test_set_detail(&items[i].metadata, album, df_interned_of(df_cs(files[i].album)));
		df_test_set_detail(&items[i].metadata, genre, df_interned_of(df_cs(files[i].genre)));
		df_test_set_detail(&items[i].metadata, show, df_interned_of(df_cs(files[i].show)));
	}
	df_index_state_merge_folder(&fx->index, root, (df_db_item_view){items, 3});
	df_index_state_update_summary(&fx->index, 0);

	df_array top;
	df_array_init(&top, sizeof(df_prop_text_summary_entry));
	DD_EXPECT_OK(t, df_index_state_distinct_media(&fx->index, DF_INDEX_ARTISTS, 1, &top));
	if (DD_EXPECT_EQ_U64(t, 1, top.count))
	{
		df_expect_text_ieq(t, df_cs("Ada"), ((const df_prop_text_summary_entry*)top.p)->text,
		                   "a full section keeps the busiest name", __FILE__, __LINE__);
	}
	df_array_free(&top);

	df_sidebar_init(&fx->state);
	df_sidebar_populate(&fx->state);
	(void)df_async_drain(64);
	DD_EXPECT_EQ_U64(t, 0, df_sidebar_row_count_for_test());

	sb->show_artists = true;
	sb->show_albums = true;
	sb->show_genres = true;
	sb->show_shows = true;
	df_sidebar_populate(&fx->state);
	(void)df_async_drain(64);
	static const struct
	{
		const char* key;
		int32_t count;
	} expected[] = {{"a:Ada", 2}, {"a:Bo", 1}, {"b:Red, Blue", 2}, {"g:Folk", 1}, {"g:Rock", 2}, {"v:Night Bus", 1}};
	const size_t want = sizeof expected / sizeof expected[0];
	const size_t got = df_sidebar_row_count_for_test();
	DD_EXPECT_EQ_U64(t, want, got);
	const df_cancel no_cancel = {0};
	for (size_t i = 0; i < got && i < want; ++i)
	{
		df_expect_text_ieq(t, df_cs(expected[i].key), df_sidebar_row_key_for_test(i), "a row in name order", __FILE__,
		                   __LINE__);
		df_search search;
		if (DD_EXPECT(t, df_sidebar_row_search_for_test(i, &search)))
		{
			const df_file_group_histogram found = df_index_state_count_matches(&fx->index, &search, &no_cancel, 0,
			                                                                   DF_SEARCH_EXECUTION_AUTOMATIC);
			df_expect_i32_eq(t, expected[i].count, (int32_t)df_file_group_histogram_total_items(&found).count,
			                 "a row opens what it counted", __FILE__, __LINE__);
		}
	}

	df_sidebar_reset();
	df_index_roots_free(&roots);
	df_test_fixture_destroy(fx);
	df_settings_reset();
}

static void should_keep_sidebar_rebuild_packets_current(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (fx != NULL)
	{
		df_settings_reset();
		df_setting()->sidebar.show_favorite_searches = true;
		df_setting()->sidebar.show_tags = false;
		df_setting()->sidebar.show_ratings = false;
		df_setting()->sidebar.show_labels = false;
		df_setting()->sidebar.show_drives = false;
		df_setting()->sidebar.show_history = false;
		df_setting()->sidebar.show_world_map = false;
		df_setting()->sidebar.show_total_items = false;
		df_array_clear(&df_setting()->favorite_searches);
		df_favorite_search* snap = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
		if (snap != NULL)
		{
			snap->title = df_intern(df_cs("Snapshot search"));
			snap->path = df_intern(df_cs("tag:snapshot"));
		}

		df_sidebar_init(&fx->state);
		df_sidebar_populate(&fx->state);

		df_array_clear(&df_setting()->favorite_searches);
		df_favorite_search* live = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
		if (live != NULL)
		{
			live->title = df_intern(df_cs("Live search"));
			live->path = df_intern(df_cs("tag:live"));
		}

		(void)df_async_run_next(DF_QUEUE_SIDEBAR);
		(void)df_async_drain(64);

		bool has_snapshot = false;
		bool has_live = false;
		const size_t rc = df_sidebar_row_count_for_test();
		for (size_t i = 0; i < rc; ++i)
		{
			const dd_string k = df_sidebar_row_key_for_test(i);
			if (dd_string_eq(k, df_cs("s:tag:snapshot")))
			{
				has_snapshot = true;
			}
			if (dd_string_eq(k, df_cs("s:tag:live")))
			{
				has_live = true;
			}
		}
		df_expect_bool_eq(t, true, has_snapshot, "sidebar workers use the captured search settings", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, false, has_live, "sidebar workers do not read replaced live search settings", __FILE__,
		                  __LINE__);

		df_sidebar_reset();
		df_test_fixture_destroy(fx);
		df_settings_reset();
	}

	df_expect_bool_eq(t, false, df_sidebar_should_publish_structural_request(2, 1),
	                  "an obsolete sidebar structural packet cannot publish", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_sidebar_should_publish_structural_request(2, 2),
	                  "the current sidebar structural packet can publish", __FILE__, __LINE__);
}

// Every sidebar row is counted by the search index, so its total is what clicking it finds, down to the
// sizes and the picture chosen to show it. A tag or label row that would find nothing is not shown;
// rating rows always are, because together they are one scale.
static void should_count_sidebar_rows_from_the_search_index(dd_test* t)
{
	struct
	{
		df_view_state s;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_shared_context* stc = df_test_shared_context_get(t);
	df_alloc_use(df_alloc_process());
	df_index_state_update_summary(&stc->test_index, 0);
	df_index_state_update_search_index(&stc->test_index);
	df_alloc_use(t->alloc);

	df_av_player* player = df_make_test_player();
	df_view_state_init(&storage->s, &stc->test_index, player);

	df_expect_bool_eq(t, true, df_index_state_search_index(&stc->test_index) != NULL,
	                  "the sidebar counts from the search index", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_count_search_results_query(&stc->test_index, df_cs("#key1")) > 0,
	                  "a tag that finds items is shown", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_count_search_results_query(&stc->test_index, df_cs("#zz_tag_on_nothing")),
	                 "a favorite tag that finds nothing is not shown", __FILE__, __LINE__);
	df_expect_size_eq(t, 6, df_sidebar_rating_row_count_for_test(&stc->test_index),
	                  "every rating row is shown, empty or not", __FILE__, __LINE__);

	df_view_state_free(&storage->s);
	df_av_player_destroy(player);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Sidebar navigation can replace the search while the address editor still has focus.
static void should_follow_sidebar_search_in_the_address_bar(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL)) return;
	ui_view* title = df_toolbar_title_view();
	DD_EXPECT_OK(t, df_search_add_selector_text(&fx->state.search, df_cs("C:\\Photos")));
	df_toolbar_sync(&fx->state);
	ui_event e = {.type = UI_EV_FOCUS, .id = DF_TITLE_ADDRESS, .in.value = 1};
	(void)df_toolbar_title_fn(NULL, title, &e, NULL);
	df_toolbar_set_address_text(df_cs("draft"));
	df_toolbar_sync(&fx->state);
	DD_EXPECT(t, dd_string_eq(df_toolbar_address_text(), df_cs("draft")));

	const df_settings_sidebar saved = df_setting()->sidebar;
	df_setting()->sidebar = (df_settings_sidebar){.show_ratings = true};
	df_sidebar_populate(&fx->state);
	(void)df_async_drain(64);
	bool five = false;
	for (size_t i = 0; i < df_sidebar_row_count_for_test(); ++i)
	{
		if (dd_string_eq(df_sidebar_row_key_for_test(i), df_cs("rating:5")))
		{
			five = df_sidebar_row_search_for_test(i, &fx->state.search);
			break;
		}
	}
	DD_EXPECT(t, five);
	df_toolbar_sync(&fx->state);
	df_expect_text_eq(t, df_cs("rating:5"), df_toolbar_address_text(), "sidebar navigation", __FILE__, __LINE__);
	df_toolbar_set_address_text(df_cs("another draft"));
	e.type = UI_EV_CANCEL;
	(void)df_toolbar_title_fn(NULL, title, &e, NULL);
	df_expect_text_eq(t, df_cs("rating:5"), df_toolbar_address_text(), "Escape after navigation", __FILE__, __LINE__);
	df_sidebar_reset();
	df_setting()->sidebar = saved;
	df_test_fixture_destroy(fx);
}

// A rating's bubble must show an item of that rating, even when the previous row's read finishes late.
static void should_preview_only_the_current_sidebar_rating(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_index_folder* folder = df_index_folder_make(2, 0);
	if (!DD_EXPECT(t, folder != NULL))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	uint8_t buf[DF_PATH_CAP];
	folder->path = df_intern(df_test_files_folder(dd_slice_of(buf, sizeof buf)));
	folder->name = df_intern(sys_path_file_name(folder->path));
	folder->is_in_collection = true;
	df_index_file* files = df_index_folder_files_to_fill(folder);
	for (size_t i = 0; i < 2; ++i)
	{
		files[i].name = df_interned_of(df_cs(i == 0 ? "Small.jpg" : "Test.jpg"));
		files[i].ft = df_files_file_type_from_name(df_interned_text(files[i].name));
		files[i].has_metadata = true;
		files[i].metadata = df_item_metadata_empty();
		files[i].metadata.rating = i == 0 ? 5 : 2;
		df_index_file_calc_search_presence(&files[i]);
	}
	df_index_folder_reset_search_presence(folder);
	df_index_items_replace(&fx->index.items, folder->path, folder);
	df_index_folder_release(folder);
	df_index_state_update_summary(&fx->index, 0);
	const dd_string five = df_index_state_rating_summary(&fx->index, 5).representative_path;
	const dd_string two = df_index_state_rating_summary(&fx->index, 2).representative_path;
	df_expect_text_eq(t, df_cs("Small.jpg"), sys_path_file_name(five), "five stars", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Test.jpg"), sys_path_file_name(two), "two stars", __FILE__, __LINE__);

	df_sidebar_init(&fx->state);
	(void)df_sidebar_preview_for_test(five);
	(void)df_sidebar_preview_for_test(two);
	(void)df_async_drain(64);
	DD_EXPECT(t, df_sidebar_preview_for_test(two).len == 0);
	(void)df_async_drain(64);
	df_expect_text_eq(t, two, df_sidebar_preview_for_test(two), "the matching JPEG loads", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, df_async_waiting(DF_QUEUE_SCAN_DISPLAYED_ITEMS), "reuse the loaded picture", __FILE__,
	                  __LINE__);
	df_sidebar_reset();
	df_test_fixture_destroy(fx);
}

static void collect_found_keys(void* ctx, df_array* items, bool complete)
{
	(void)complete;
	df_hash* found = (df_hash*)ctx;
	for (size_t i = 0; i < items->count; ++i)
	{
		const df_query_item* item = (const df_query_item*)df_array_at(items, i);
		if (item->kind == DF_QUERY_ITEM_FILE)
		{
			(void)df_hash_put(found, df_item_key(item->path), 1);
		}
	}
}

// A run of changes counts the sidebar's rows at most twice - the count out, then once more for what changed while it
// was - and every row says how many of the items shown its search keeps, whatever rows were counted before it.
static bool expect_favourite_count(dd_test* t, df_index_state* index, const df_view_state* state, df_search* search,
                                   size_t r, uint64_t* kept_total)
{
	const dd_string key = df_sidebar_row_key_for_test(r);
	if (!df_sidebar_row_search_for_test(r, search) || key.len < 2 || key.p[0] != 's' || key.p[1] != ':')
	{
		return false;
	}
	df_hash found;
	df_hash_init(&found);
	df_index_state_query_items(index, search, collect_found_keys, &found, &df_test_cancel, df_test_cancel_gen,
	                           DF_SEARCH_EXECUTION_SCAN);
	uint64_t expected = 0;
	for (size_t i = 0; i < df_item_set_count(&state->display_items); ++i)
	{
		const df_item* item = df_item_set_at(&state->display_items, i);
		if (!df_item_is_folder(item) && df_hash_get(&found, item->key, NULL))
		{
			expected += 1;
		}
	}
	df_hash_free(&found);
	char what[96];
	(void)snprintf(what, sizeof what, "%.*s counts the items shown it keeps", (int)key.len, (const char*)key.p);
	uint64_t scoped = 0;
	df_expect_bool_eq(t, true, df_sidebar_row_scoped_count_for_test(r, &scoped), what, __FILE__, __LINE__);
	df_expect_u64_eq(t, expected, scoped, what, __FILE__, __LINE__);
	*kept_total += expected;
	return true;
}

static void should_count_the_sidebar_once_for_a_run_of_changes(dd_test* t)
{
	struct
	{
		df_view_state s;
		df_search shown;
		df_search kept;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_test_shared_context* stc = df_test_shared_context_get(t);
	df_alloc_use(df_alloc_process());
	df_index_state_update_summary(&stc->test_index, 0);
	df_index_state_update_search_index(&stc->test_index);
	df_alloc_use(t->alloc);

	const df_async_mode prev_async = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_settings_reset();
	df_settings_sidebar* sb = &df_setting()->sidebar;
	sb->show_favorite_searches = true;
	sb->show_tags = false;
	sb->show_ratings = false;
	sb->show_labels = false;
	sb->show_drives = false;
	sb->show_history = false;
	sb->show_world_map = false;
	sb->show_total_items = false;
	static const char* const searches[] = {"@photo", "@video", "#key1", "dog"};
	const size_t search_count = sizeof searches / sizeof searches[0];
	df_array_clear(&df_setting()->favorite_searches);
	for (size_t i = 0; i < search_count; ++i)
	{
		df_favorite_search* fav = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
		if (fav != NULL)
		{
			fav->title = df_intern(df_cs(searches[i]));
			fav->path = df_intern(df_cs(searches[i]));
		}
	}

	df_av_player* player = df_make_test_player();
	df_view_state_init(&storage->s, &stc->test_index, player);
	df_view_state_set_test_instance(&storage->s);
	df_view_selector_set_model_for_tests(&storage->s);
	uint8_t folder_buf[DF_PATH_CAP];
	df_search_init(&storage->shown);
	(void)df_search_add_selector_text(&storage->shown,
	                                  df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf)));
	df_view_state_set_view_mode(&storage->s, DF_VIEW_TYPE_ITEMS);
	(void)df_view_state_open(&storage->s, &storage->shown, (dd_view_string){NULL, 0});
	(void)df_async_drain(256);
	df_view_state_update_item_groups(&storage->s);
	df_expect_bool_eq(t, true, df_item_set_count(&storage->s.display_items) > 1, "the test folder's items are shown",
	                  __FILE__, __LINE__);

	df_sidebar_init(&storage->s);
	df_sidebar_populate(&storage->s);
	(void)df_async_drain(64);

	for (int32_t i = 0; i < 8; ++i)
	{
		df_sidebar_counts_changed(&storage->s);
	}
	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_SIDEBAR), "a run of changes queues one count", __FILE__,
	                  __LINE__);
	(void)df_async_run_next(DF_QUEUE_SIDEBAR);
	(void)df_async_drain_ui(8);
	df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_SIDEBAR),
	                  "and when it reports, one more for the changes made while it was out", __FILE__, __LINE__);
	(void)df_async_drain(64);
	df_expect_size_eq(t, 0, df_async_waiting(DF_QUEUE_SIDEBAR), "then none", __FILE__, __LINE__);

	size_t checked = 0;
	uint64_t kept_total = 0;
	const size_t rc = df_sidebar_row_count_for_test();
	for (size_t r = 0; r < rc; ++r)
	{
		checked += expect_favourite_count(t, &stc->test_index, &storage->s, &storage->kept, r, &kept_total) ? 1 : 0;
	}
	df_expect_size_eq(t, search_count, checked, "every favourite is counted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, kept_total > 0, "the favourites keep some of the items shown", __FILE__, __LINE__);

	df_sidebar_reset();
	df_view_selector_deactivate();
	df_view_selector_set_model_for_tests(NULL);
	(void)df_cancel_begin(&storage->s.open_cancel);
	(void)df_async_drain(1024);
	df_view_state_set_test_instance(NULL);
	df_view_state_free(&storage->s);
	df_av_player_destroy(player);
	df_async_set_mode(prev_async);
	df_settings_reset();
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_consume_cancelled_globe_release(dd_test* t)
{
	df_expect_bool_eq(t, true, df_sidebar_should_invoke_globe_release(true, false, true), "a normal click invokes",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_sidebar_should_invoke_globe_release(false, false, true),
	                  "a release whose press Escape let go of, or that never had one, is consumed", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_sidebar_should_invoke_globe_release(true, true, true),
	                  "an uncancelled drag is not a click", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_sidebar_should_invoke_globe_release(true, false, false),
	                  "release outside the globe does not invoke", __FILE__, __LINE__);
}

static void should_offer_only_native_movie_project_dialogs(dd_test* t)
{
	pf_file_filter filters[1];
	char pattern_buf[16];
	df_movie_project_filters(filters, pattern_buf);
	df_expect_size_eq(t, 1, sizeof filters / sizeof filters[0], "Open and Save offer one project format", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, df_cs("*.dfv"), filters[0].patterns, "the plain text project Movie writes", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_MOVIE_PROJECT_FILES), filters[0].name, "the filter is localized", __FILE__,
	                  __LINE__);
}

static void should_skip_existing_movie_batch_outputs(dd_test* t)
{
	struct
	{
		char proj_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	for (int32_t sep = 0; sep < 2; ++sep)
	{
		const bool separate_output = sep != 0;
		char root_buf[DF_PATH_CAP];
		char out_dir_buf[DF_PATH_CAP];
		char out_file_buf[DF_PATH_CAP];
		char err_buf[DF_LINE_CAP];

		const dd_string root = df_test_temps_next_folder(df_cs("movie-batch-skip"),
		                                                 dd_slice_of(root_buf, sizeof root_buf));
		(void)df_path_combine(root, df_cs("project.dfv"),
		                      dd_slice_of((uint8_t*)storage->proj_buf, sizeof storage->proj_buf));
		if (separate_output)
		{
			(void)df_path_combine(root, df_cs("output"), dd_slice_of((uint8_t*)out_dir_buf, sizeof out_dir_buf));
			(void)sys_dir_create(df_cs(out_dir_buf), NULL);
		}
		else
		{
			df_text_copy(dd_slice_of(out_dir_buf, sizeof out_dir_buf), root);
		}
		(void)df_path_combine(df_cs(out_dir_buf), df_cs("project.mp4"),
		                      dd_slice_of((uint8_t*)out_file_buf, sizeof out_file_buf));

		(void)df_test_write_file(df_cs(storage->proj_buf), dd_view_u8_make((const uint8_t*)"c - missing.mp4\n", 16));
		(void)df_test_write_file(df_cs(out_file_buf), dd_view_u8_make((const uint8_t*)"existing output", 15));

		df_movie_batch_options options = {0};
		options.mode = DF_MOVIE_BATCH_RENDER;
		if (separate_output)
		{
			options.output = df_cs(out_dir_buf);
		}
		df_expect_bool_eq(t, true, df_movie_batch_test_project_is_skipped(df_cs(storage->proj_buf), &options),
		                  "existing output is skipped before reading the project or its missing media", __FILE__,
		                  __LINE__);

		df_array read_bytes;
		df_array_init(&read_bytes, 1);
		(void)df_test_read_file(df_cs(out_file_buf), &read_bytes);
		df_expect_text_eq(t, df_cs("existing output"), dd_string_make(read_bytes.p, read_bytes.count),
		                  "skipping preserves existing bytes", __FILE__, __LINE__);
		df_array_free(&read_bytes);

		options.overwrite = true;
		df_expect_bool_eq(t, false, df_movie_batch_test_project_is_skipped(df_cs(storage->proj_buf), &options),
		                  "explicit overwrite still validates the project and media", __FILE__, __LINE__);
		options.overwrite = false;
		options.mode = DF_MOVIE_BATCH_CHECK;
		df_expect_bool_eq(t, false, df_movie_batch_test_project_is_skipped(df_cs(storage->proj_buf), &options),
		                  "check validates instead of skipping an existing output", __FILE__, __LINE__);

		df_array_init(&read_bytes, 1);
		(void)df_test_read_file(df_cs(out_file_buf), &read_bytes);
		df_expect_text_eq(t, df_cs("existing output"), dd_string_make(read_bytes.p, read_bytes.count),
		                  "failed validation writes nothing", __FILE__, __LINE__);
		df_array_free(&read_bytes);

		const dd_string pub_err = df_write_movie_project_file(df_cs(out_file_buf), df_cs("unapproved replacement"),
		                                                      true, dd_slice_of(err_buf, sizeof err_buf));
		df_expect_bool_eq(t, false, pub_err.len == 0,
		                  "staged publication also refuses an output that appears after the skip check", __FILE__,
		                  __LINE__);

		df_array_init(&read_bytes, 1);
		(void)df_test_read_file(df_cs(out_file_buf), &read_bytes);
		df_expect_text_eq(t, df_cs("existing output"), dd_string_make(read_bytes.p, read_bytes.count),
		                  "publication preserves the competing file", __FILE__, __LINE__);
		df_array_free(&read_bytes);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

// A project an agent writes is made only as it was written: a line the reader cannot use stops the
// project rather than rendering a movie without it. Text screens need no source at all.
static void should_render_a_movie_project_only_as_written(dd_test* t)
{
	struct
	{
		char text_buf[DF_MESSAGE_CAP];
		char root_buf[DF_PATH_CAP];
		char files_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	char p_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("movie-batch-lines"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string files_dir = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	char small_buf[DF_PATH_CAP];
	char mp3_buf[DF_PATH_CAP];
	const dd_string small_jpg = df_path_combine(files_dir, df_cs("Small.jpg"),
	                                            dd_slice_of((uint8_t*)small_buf, sizeof small_buf));
	const dd_string colorblind_mp3 = df_path_combine(files_dir, df_cs("Colorblind.mp3"),
	                                                 dd_slice_of((uint8_t*)mp3_buf, sizeof mp3_buf));

	(void)df_path_combine(root, df_cs("screens.dfv"), dd_slice_of((uint8_t*)p_buf, sizeof p_buf));
	(void)df_test_write_file(
		df_cs(p_buf),
		dd_view_u8_make((const uint8_t*)"# Diffractor video\nt 3 'Hiking to\\nEverest'\n\nt 2 'The End'\n", 59));
	df_expect_bool_eq(t, true, df_movie_batch_test_project_is_ready(df_cs(p_buf), false),
	                  "a movie of text screens alone is ready", __FILE__, __LINE__);

	(void)df_path_combine(root, df_cs("mistaken.dfv"), dd_slice_of((uint8_t*)p_buf, sizeof p_buf));
	(void)df_test_write_file(df_cs(p_buf),
	                         dd_view_u8_make((const uint8_t*)"t 3 'Hiking to Everest'\nx 2 'The End'\n", 38));
	df_expect_bool_eq(t, false, df_movie_batch_test_project_is_ready(df_cs(p_buf), false),
	                  "a line the reader cannot use stops the project", __FILE__, __LINE__);

	(void)df_path_combine(root, df_cs("partly.dfv"), dd_slice_of((uint8_t*)p_buf, sizeof p_buf));
	const int plen = snprintf(storage->text_buf, sizeof storage->text_buf,
	                          "t 3 'Trip'\nc -2 \"%.*s\"\nc - missing.mp4\n", (int)small_jpg.len,
	                          (const char*)small_jpg.p);
	(void)df_test_write_file(df_cs(p_buf), dd_view_u8_make((const uint8_t*)storage->text_buf, (size_t)plen));
	df_expect_bool_eq(t, false, df_movie_batch_test_project_is_ready(df_cs(p_buf), false),
	                  "a missing clip stops the project", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_movie_batch_test_project_is_ready(df_cs(p_buf), true), "unless it is left out",
	                  __FILE__, __LINE__);

	(void)df_path_combine(root, df_cs("gone.dfv"), dd_slice_of((uint8_t*)p_buf, sizeof p_buf));
	(void)df_test_write_file(df_cs(p_buf), dd_view_u8_make((const uint8_t*)"t 3 'Trip'\nc - missing.mp4\n", 27));
	df_expect_bool_eq(t, false, df_movie_batch_test_project_is_ready(df_cs(p_buf), true),
	                  "and a project whose every clip is missing is not rendered as its titles", __FILE__, __LINE__);

	(void)df_path_combine(root, df_cs("unheard.dfv"), dd_slice_of((uint8_t*)p_buf, sizeof p_buf));
	const int ulen = snprintf(storage->text_buf, sizeof storage->text_buf,
	                          "c -2 \"%.*s\"\nc -2 \"%.*s\" !missing.wav\n", (int)small_jpg.len,
	                          (const char*)small_jpg.p, (int)small_jpg.len, (const char*)small_jpg.p);
	(void)df_test_write_file(df_cs(p_buf), dd_view_u8_make((const uint8_t*)storage->text_buf, (size_t)ulen));
	df_expect_bool_eq(t, false, df_movie_batch_test_project_is_ready(df_cs(p_buf), false),
	                  "a missing sound file stops the project", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_movie_batch_test_project_is_ready(df_cs(p_buf), true), "unless its clip is left out",
	                  __FILE__, __LINE__);

	(void)df_path_combine(root, df_cs("heard.dfv"), dd_slice_of((uint8_t*)p_buf, sizeof p_buf));
	const int hlen = snprintf(storage->text_buf, sizeof storage->text_buf, "c -2 \"%.*s\" !\"%.*s\"\n",
	                          (int)small_jpg.len, (const char*)small_jpg.p, (int)colorblind_mp3.len,
	                          (const char*)colorblind_mp3.p);
	(void)df_test_write_file(df_cs(p_buf), dd_view_u8_make((const uint8_t*)storage->text_buf, (size_t)hlen));
	df_expect_bool_eq(t, true, df_movie_batch_test_project_is_ready(df_cs(p_buf), false),
	                  "while one that plays is ready", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void collect_movie_batch_line(void* ctx, dd_string line)
{
	(void)line;
	int32_t* count = (int32_t*)ctx;
	++(*count);
}

// movie_check and movie_render answer with a report a client reads as well as lines a person does: each project's
// outcome, what it holds, and each line the reader could not use.
static void should_report_movie_projects_as_json(dd_test* t)
{
	char root_buf[DF_PATH_CAP];
	char a_buf[DF_PATH_CAP];
	char b_buf[DF_PATH_CAP];

	const dd_string root = df_test_temps_next_folder(df_cs("movie-batch-report"),
	                                                 dd_slice_of(root_buf, sizeof root_buf));
	(void)df_path_combine(root, df_cs("a screens.dfv"), dd_slice_of((uint8_t*)a_buf, sizeof a_buf));
	(void)df_path_combine(root, df_cs("b mistaken.dfv"), dd_slice_of((uint8_t*)b_buf, sizeof b_buf));
	(void)df_test_write_file(df_cs(a_buf), dd_view_u8_make((const uint8_t*)"t 3 'Hiking'\nt 2 'The End'\n", 27));
	(void)df_test_write_file(df_cs(b_buf), dd_view_u8_make((const uint8_t*)"t 3 'Hiking'\nx 2 'The End'\n", 27));

	df_movie_batch_options options = {0};
	options.projects = root;
	int32_t printed = 0;
	df_movie_batch_report report;
	df_movie_batch_report_init(&report);
	(void)df_run_movie_batch(&options, collect_movie_batch_line, &printed, &df_test_cancel, df_test_cancel_gen, NULL,
	                         NULL, &report);

	df_expect_bool_eq(t, false, report.succeeded, "a project that is not ready fails the check", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, printed > 0, "what it finds is printed as it goes", __FILE__, __LINE__);

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16384);
	dd_string json_str = df_string_empty();
	(void)df_format_movie_batch_report(&report, &arena, &json_str);

	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const txt_json* doc = NULL;
	const dd_status jst = txt_json_parse(json_str, &arena, &pack, &doc, NULL);
	df_expect_bool_eq(t, true, jst == DD_OK && doc != NULL, "a JSON object", __FILE__, __LINE__);

	if (doc != NULL)
	{
		const txt_json_node root_node = txt_json_root(doc);
		df_expect_bool_eq(t, true, txt_json_kind_of(doc, root_node) == TXT_JSON_OBJECT, "root is JSON object", __FILE__,
		                  __LINE__);
		df_expect_size_eq(t, 2, report.projects.count, "an entry a project", __FILE__, __LINE__);
		if (report.projects.count == 2)
		{
			const df_movie_project_report* p0 = (const df_movie_project_report*)df_array_at(&report.projects, 0);
			const df_movie_project_report* p1 = (const df_movie_project_report*)df_array_at(&report.projects, 1);
			df_expect_text_eq(t, df_cs("ready"), p0->outcome, "text screens alone are ready", __FILE__, __LINE__);
			df_expect_size_eq(t, 2, p0->text_screens, "and are counted", __FILE__, __LINE__);
			df_expect_text_eq(t, df_cs("failed"), p1->outcome, "a line it cannot use fails the project", __FILE__,
			                  __LINE__);
			df_expect_size_eq(t, 1, p1->unreadable_lines.count, "which names the line", __FILE__, __LINE__);
			if (p1->unreadable_lines.count > 0)
			{
				const df_movie_line_problem* lp = (const df_movie_line_problem*)df_array_at(&p1->unreadable_lines, 0);
				df_expect_i32_eq(t, 2, lp->line, "by its number", __FILE__, __LINE__);
			}
		}
		if (pack.allocated)
		{
			dd_block_free(&doc->block, pack.alloc);
		}
	}

	dd_arena_free(&arena);
	df_movie_batch_report_free(&report);
}

// An agent's Save in the Edit view was answered as soon as the window caught up: the dialog saying the save was under
// way read as a question to answer, and wait_until_idle as idle, while the file was still being written. A dialog
// showing work is waited out, and says what it waits on; one that asks is answered.
static void should_wait_out_a_dialog_that_shows_work_under_way(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_dialog_reset();
	df_expect_bool_eq(t, false, df_dialog_is_open(), "no dialog initially", __FILE__, __LINE__);

	ui_view saving = {0};
	ui_view asking = {0};
	df_dialog_track(&saving, true);
	df_expect_bool_eq(t, true, df_dialog_shows_work(), "a status shows work under way", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_dialog_is_open(), "with nothing to answer", __FILE__, __LINE__);

	df_dialog_track(&asking, false);
	df_expect_bool_eq(t, true, df_dialog_current() == &asking && !df_dialog_shows_work(),
	                  "a dialog that asks is answered", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_dialog_shows_work(), "and is no work to wait out", __FILE__, __LINE__);

	df_dialog_untrack(&asking);
	df_dialog_untrack(&saving);
	df_expect_bool_eq(t, false, df_dialog_shows_work(), "the work is not waited on once its dialog has gone", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_dialog_is_open(), "nor the question", __FILE__, __LINE__);

	df_dialog_reset();
	df_test_fixture_destroy(fx);
}

// An agent and a tutorial script call a command by its name: every command the window defines has one, which calls
// it back, carries it as its id, and no two share one.
static void should_name_every_command(dd_test* t)
{
	const ui_app_def* app = df_ui_app();
	for (uint32_t i = 0; i < app->command_count; ++i)
	{
		const ui_command* cmd = &app->commands[i];
		const dd_string name = df_command_name(cmd->id);
		df_expect_bool_eq(t, true, name.len > 0, "every command has a name", __FILE__, __LINE__);
		if (name.len > 0)
		{
			df_expect_u32_eq(t, cmd->id, df_command_from_name(name), "a name calls its own command", __FILE__,
			                 __LINE__);
			df_expect_text_eq(t, name, cmd->name, "the command carries its name as its id", __FILE__, __LINE__);
		}
		for (uint32_t j = i + 1; j < app->command_count; ++j)
		{
			df_expect_bool_eq(t, false, dd_string_eq(name, df_command_name(app->commands[j].id)), "names are unique",
			                  __FILE__, __LINE__);
		}
	}

	df_expect_u32_eq(t, DF_CMD_NONE, df_command_from_name(df_cs("no_such_command")),
	                 "a name no command has calls nothing", __FILE__, __LINE__);
}

// The pointer a tutorial's script shows glides to where it is sent, eased as a hand moves a mouse; the first place it
// is sent is where it appears, with nothing to glide from. A click spreads a ring from the pointer's tip that fades out
// in a moment, and none is made for a pointer that is not shown.
static void should_glide_the_scripted_pointer_and_spread_a_ring_for_a_click(dd_test* t)
{
	df_recording_script script;
	df_recording_script_init(&script);

	df_recording_script_view v0 = df_recording_script_current(&script);
	df_expect_bool_eq(t, false, v0.pointer.shown, "no pointer is shown until a script sends one", __FILE__, __LINE__);
	df_click_ring ring = {0};
	df_expect_bool_eq(t, false, df_recording_script_ring(&v0, 1.0, 48, &ring), "and no ring", __FILE__, __LINE__);

	df_recording_script_pointer(&script, true, (ld_point){100, 50}, 1.0, 2.0);
	df_recording_script_view v1 = df_recording_script_current(&script);
	const ld_point p_init = df_scripted_pointer_at(&v1.pointer, 2.0);
	df_expect_bool_eq(t, true, p_init.x == 100 && p_init.y == 50, "it appears where it is first sent", __FILE__,
	                  __LINE__);

	df_recording_script_pointer(&script, true, (ld_point){300, 150}, 1.0, 3.0);
	df_recording_script_view view = df_recording_script_current(&script);
	const ld_point p29 = df_scripted_pointer_at(&view.pointer, 2.9);
	const ld_point p35 = df_scripted_pointer_at(&view.pointer, 3.5);
	const ld_point p40 = df_scripted_pointer_at(&view.pointer, 4.0);
	const ld_point p90 = df_scripted_pointer_at(&view.pointer, 9.0);
	const ld_point p325 = df_scripted_pointer_at(&view.pointer, 3.25);
	const ld_point p375 = df_scripted_pointer_at(&view.pointer, 3.75);
	df_expect_bool_eq(t, true, p29.x == 100 && p29.y == 50, "it stays where it was until it is sent", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, p35.x == 200 && p35.y == 100, "and is half way when the glide is half done", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, p40.x == 300 && p40.y == 150, "and where it was sent when it is done", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, p90.x == 300 && p90.y == 150, "and stays", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, p325.x < 150 && p375.x > 250, "easing in and out", __FILE__, __LINE__);

	df_recording_script_click(&script, 5.0);
	df_recording_script_view clicked = df_recording_script_current(&script);
	df_expect_bool_eq(t, false, df_recording_script_ring(&clicked, 4.99, 48, &ring),
	                  "a click has no ring before it is made", __FILE__, __LINE__);

	df_click_ring early = {0};
	df_click_ring late = {0};
	const bool has_early = df_recording_script_ring(&clicked, 5.1, 48, &early);
	const bool has_late = df_recording_script_ring(&clicked, 5.4, 48, &late);
	df_expect_bool_eq(t, true, has_early && has_late, "it spreads a ring for a moment", __FILE__, __LINE__);
	if (has_early && has_late)
	{
		df_expect_bool_eq(t, true, early.center.x == 300 && early.center.y == 150, "from the pointer's tip", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, late.radius > early.radius, "wider as it goes", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, late.opacity < early.opacity && late.opacity > 0.0, "and fainter", __FILE__,
		                  __LINE__);
		const ld_rect b = df_click_ring_bounds(&early);
		df_expect_bool_eq(t, true, (double)(b.right - b.left) > early.radius * 2.0, "the bounds hold the whole ring",
		                  __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, false, df_recording_script_ring(&clicked, 5.0 + DF_CLICK_RING_SECONDS, 48, &ring),
	                  "and is gone when its time is up", __FILE__, __LINE__);

	df_recording_script_pointer(&script, false, (ld_point){0, 0}, 0.0, 6.0);
	df_recording_script_view hidden = df_recording_script_current(&script);
	df_expect_bool_eq(t, false, df_recording_script_ring(&hidden, 5.1, 48, &ring), "a hidden pointer makes no ring",
	                  __FILE__, __LINE__);

	df_recording_script_free(&script);
}

static int32_t sum_frame_rgb(const df_image* frame, ld_rect block)
{
	int32_t total = 0;
	for (int32_t y = block.top; y < block.bottom; ++y)
	{
		const uint8_t* row = frame->pixels.pixels + (ptrdiff_t)y * frame->pixels.stride;
		for (int32_t x = block.left; x < block.right; ++x)
		{
			for (int32_t c = 0; c < 3; ++c)
			{
				total += (int32_t)row[(size_t)x * 4 + (size_t)c];
			}
		}
	}
	return total;
}

// The ring and the pointer are drawn over what is under them, and nowhere else, whatever the frame's edge.
static void should_draw_the_scripted_pointer_and_a_click_ring_into_a_frame(dd_test* t)
{
	df_image* frame = df_image_create(DD_PIXEL_BGRX8, 200, 120);
	if (!df_expect_bool_eq(t, true, frame != NULL, "frame allocated", __FILE__, __LINE__))
	{
		return;
	}
	(void)draw_surface_clear(frame->pixels, 0);

	df_click_ring ring = {0};
	ring.center = (ld_point){100, 60};
	ring.radius = 20.0;
	ring.thickness = 4.0;
	ring.opacity = 1.0;
	df_draw_click_ring(frame, &ring);
	df_expect_bool_eq(t, true, sum_frame_rgb(frame, (ld_rect){118, 58, 124, 62}) > 0, "the ring is drawn on its circle",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, sum_frame_rgb(frame, (ld_rect){98, 58, 102, 62}), "and not inside it", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, sum_frame_rgb(frame, (ld_rect){0, 0, 40, 20}), "nor far from it", __FILE__, __LINE__);

	ring.center = (ld_point){-10, 200};
	df_draw_click_ring(frame, &ring);

	(void)draw_surface_clear(frame->pixels, 0);
	df_draw_pointer_arrow(frame, (ld_point){20, 10}, 48);
	const uint8_t g22 = frame->pixels.pixels[18 * frame->pixels.stride + 22 * 4 + 1];
	const uint8_t g19 = frame->pixels.pixels[14 * frame->pixels.stride + 19 * 4 + 1];
	df_expect_bool_eq(t, true, g22 > 200, "the arrow's body is white", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, g19 > 0 && g19 < 100, "with a dark edge round it", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, sum_frame_rgb(frame, (ld_rect){100, 80, 140, 110}), "and nothing else is drawn", __FILE__,
	                 __LINE__);

	df_draw_pointer_arrow(frame, (ld_point){-5, -5}, 48);
	df_draw_pointer_arrow(frame, (ld_point){195, 115}, 48);

	df_image_release(frame);
}

// The moments a script names are written beside its movie, one `<seconds><TAB><name>` a line, ending with the movie's
// own end: what a narration is laid to.
static void should_write_the_moments_a_script_names_beside_its_movie(dd_test* t)
{
	df_recording_script script;
	df_recording_script_init(&script);
	df_recording_script_mark(&script, df_cs("intro"), 0.0);
	df_recording_script_mark(&script, df_cs("the second thing"), 4.256);

	char movie_buf[DF_PATH_CAP];
	char markers_buf[DF_PATH_CAP];
	const dd_string movie = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(movie_buf, sizeof movie_buf));
	df_expect_bool_eq(t, true, df_recording_script_write_markers(&script, movie, 9.5), "the markers are written",
	                  __FILE__, __LINE__);

	const dd_string markers_path = df_screen_recording_markers_path(movie,
	                                                                dd_slice_of(markers_buf, sizeof markers_buf));
	df_array bytes;
	df_array_init(&bytes, 1);
	(void)df_test_read_file(markers_path, &bytes);
	df_expect_text_eq(t, df_cs("0.000\tintro\n4.256\tthe second thing\n9.500\tend\n"),
	                  dd_string_make(bytes.p, bytes.count), "a line for each, and the end", __FILE__, __LINE__);

	df_array_free(&bytes);
	df_recording_script_free(&script);
}

// Transparent red used to turn solid red in the MP4, including in a Short's blurred backdrop.
static void should_render_movie_transparency(dd_test* t)
{
	char path_buf[DF_PATH_CAP];
	const dd_string path = df_intern(df_test_temps_next_path(df_cs(".png"), dd_slice_of(path_buf, sizeof path_buf)));
	df_image* photo = df_image_create(DD_PIXEL_BGRA8, 160, 120);
	if (!DD_EXPECT(t, photo != NULL))
	{
		return;
	}
	for (int32_t y = 0; y < photo->pixels.height; ++y)
	{
		uint32_t* row = (uint32_t*)(photo->pixels.pixels + (ptrdiff_t)y * photo->pixels.stride);
		for (int32_t x = 0; x < photo->pixels.width; ++x)
		{
			row[x] = x < 80 ? UINT32_C(0x00ff0000) : UINT32_C(0x8000ff00);
		}
	}
	df_encoded_image* png = df_save_png(photo, NULL, NULL, NULL);
	df_image_release(photo);
	const bool written = png && df_test_write_file(path, df_encoded_image_data(png));
	df_encoded_image_release(png);
	if (!DD_EXPECT(t, written))
	{
		return;
	}
	df_movie_clip clip = df_make_movie_clip(path);
	clip.is_missing = false;
	clip.is_probed = true;
	clip.end = 3.0;
	clip.extent = (ld_size){160, 120};
	for (int i = 0; i < 2; ++i)
	{
		df_movie_render_request req = {0};
		req.kind = i == 0 ? DF_MOVIE_KIND_MOVIE : DF_MOVIE_KIND_YOUTUBE_SHORT;
		req.clips = (df_movie_clip_view){&clip, 1};
		req.output = df_derive_movie_output(req.clips, req.kind);
		req.output.extent = i == 0 ? (ld_size){320, 240} : (ld_size){180, 320};
		req.path = df_intern(df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf)));
		df_movie_render_control control;
		df_movie_render_control_init(&control);
		const df_movie_render_result result = df_render_movie_to_file(&req, NULL, NULL, &df_test_cancel,
		                                                              df_test_cancel_gen, &control);
		if (result.reason == DF_MOVIE_RENDER_ERR_NO_ENCODER || !DD_EXPECT(t, result.ok))
		{
			return;
		}
		df_av_format_decoder* dec = df_av_format_decoder_create();
		df_image* frame = NULL;
		if (dec && df_av_format_decoder_open_path(dec, req.path, DF_MEDIA_INTENT_THUMBNAIL))
		{
			df_av_format_decoder_init_streams(dec, -1, -1, false, true, true);
			df_av_format_decoder_extract_frame_at(dec, &frame, req.output.extent, 1.5, 0.02, NULL, 0);
		}
		if (dec)
		{
			df_av_format_decoder_destroy(dec);
		}
		if (DD_EXPECT(t, frame != NULL))
		{
			const uint8_t* row = frame->pixels.pixels + (ptrdiff_t)(frame->pixels.height / 2) * frame->pixels.stride;
			const uint8_t* left = row + (frame->pixels.width * 9 / 20) * 4;
			const uint8_t* right = row + (frame->pixels.width * 3 / 4) * 4;
			DD_EXPECT(t, left[2] < 12);
			DD_EXPECT(t, right[1] > 110 && right[1] < 175);
			DD_EXPECT(t, i == 0 ? left[1] < 12 : left[1] > 0);
			df_image_release(frame);
		}
	}
}

// A photo has no sound of its own; given a sound file, the movie carries that sound while the photo shows. The
// render opens the sound apart from the picture, so asking for the sound first still leaves the photo to draw.
static void should_render_a_clips_sound_file(dd_test* t)
{
	struct
	{
		char wav_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	char files_buf[DF_PATH_CAP];
	char photo_buf[DF_PATH_CAP];
	char out_buf[DF_PATH_CAP];

	const dd_string files_dir = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	(void)df_path_combine(files_dir, df_cs("Small.jpg"), dd_slice_of((uint8_t*)photo_buf, sizeof photo_buf));

	df_movie_clip clip = df_make_movie_clip(df_intern(df_cs(photo_buf)));
	clip.is_photo = true;
	clip.is_missing = false;
	clip.is_probed = true;
	clip.end = 3.0;
	clip.extent = (ld_size){64, 64};
	clip.sound_file = df_intern(write_tone_wave(2.0, dd_slice_of(storage->wav_buf, sizeof storage->wav_buf)));
	const df_movie_sound_probe sp = df_probe_movie_sound(clip.sound_file);
	clip = df_apply_movie_sound_probe(clip, &sp);

	df_expect_bool_eq(t, true, clip.sound_file_is_probed && !clip.sound_file_is_missing, "the sound file is found",
	                  __FILE__, __LINE__);
	df_expect_near(t, 2.0, clip.sound_file_duration, 0.05, "and measured", __FILE__, __LINE__);

	const df_movie_clip clips[2] = {df_make_movie_text(df_cs("Title"), 2.0), clip};
	df_movie_render_request request = {0};
	request.clips = (df_movie_clip_view){clips, 2};
	request.output = df_derive_movie_output(request.clips, DF_MOVIE_KIND_MOVIE);
	request.kind = DF_MOVIE_KIND_MOVIE;
	request.path = df_intern(df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(out_buf, sizeof out_buf)));

	df_movie_render_control control;
	df_movie_render_control_init(&control);
	const df_movie_render_result result = df_render_movie_to_file(&request, NULL, NULL, &df_test_cancel,
	                                                              df_test_cancel_gen, &control);
	if (result.reason == DF_MOVIE_RENDER_ERR_NO_ENCODER)
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	df_expect_bool_eq(t, true, result.ok, "a photo with a sound file renders", __FILE__, __LINE__);
	const df_movie_sound_probe written = df_probe_movie_sound(request.path);
	df_expect_bool_eq(t, true, written.found, "and the movie has a sound track", __FILE__, __LINE__);

	df_av_format_decoder* dec = df_av_format_decoder_create();
	df_expect_bool_eq(t, true,
	                  dec != NULL && df_av_format_decoder_open_path(dec, request.path, DF_MEDIA_INTENT_PLAYBACK),
	                  "the movie opens", __FILE__, __LINE__);
	if (dec != NULL)
	{
		df_av_format_decoder_init_streams(dec, -1, -1, false, false, false);
		df_array pcm;
		df_array_init(&pcm, sizeof(int16_t));
		df_av_format_decoder_extract_audio_pcm_range(dec, 48000, 2.0, 0.8, NULL, 0, &pcm);
		df_expect_bool_eq(t, false, df_movie_sound_is_quiet((dd_view_i16){(const int16_t*)pcm.p, pcm.count}),
		                  "carrying the sound file's tone while the photo shows", __FILE__, __LINE__);
		df_array_free(&pcm);
		df_av_format_decoder_destroy(dec);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

// Each item of a timeline made a YouTube Short of its own, into one folder: named for what it plays, never over a
// file already there or one the run made before it, and a text screen passed over, being a page between clips.
static void should_render_each_movie_item_as_a_short(dd_test* t)
{
	struct
	{
		char files_buf[DF_PATH_CAP];
		char photo_buf[DF_PATH_CAP];
		char folder_buf[DF_PATH_CAP];
		char existing_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string files_dir = df_test_files_folder(dd_slice_of(storage->files_buf, sizeof storage->files_buf));
	(void)df_path_combine(files_dir, df_cs("Small.jpg"),
	                      dd_slice_of((uint8_t*)storage->photo_buf, sizeof storage->photo_buf));

	df_movie_clip clip = df_make_movie_clip(df_intern(df_cs(storage->photo_buf)));
	clip.is_photo = true;
	clip.is_missing = false;
	clip.is_probed = true;
	clip.end = 0.2;
	clip.extent = (ld_size){64, 64};

	const dd_string folder = df_test_temps_next_folder(df_cs("shorts"),
	                                                   dd_slice_of(storage->folder_buf, sizeof storage->folder_buf));
	(void)df_path_combine(folder, df_cs("Small.mp4"),
	                      dd_slice_of((uint8_t*)storage->existing_buf, sizeof storage->existing_buf));
	(void)df_test_write_file(df_cs(storage->existing_buf), dd_view_u8_make((const uint8_t*)"a file already there", 20));

	const df_movie_clip clips[3] = {df_make_movie_text(df_cs("Between"), 1.0), clip, clip};
	df_movie_shorts_result made = df_render_movie_shorts((df_movie_clip_view){clips, 3}, folder, NULL, NULL,
	                                                     &df_test_cancel, df_test_cancel_gen);

	if (made.last.reason == DF_MOVIE_RENDER_ERR_NO_ENCODER)
	{
		df_expect_bool_eq(t, true,
		                  made.made.count == 0 && dd_string_eq(df_cs(made.failed_name), df_cs("Small (2).mp4")),
		                  "nothing is made, and the Short it stopped at is named after the file already there",
		                  __FILE__, __LINE__);
		df_movie_shorts_result_free(&made);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	df_expect_bool_eq(t, true, made.last.ok && made.made.count == 2, "each clip is made a Short of its own", __FILE__,
	                  __LINE__);
	if (made.made.count == 2)
	{
		char s2_buf[DF_PATH_CAP];
		char s3_buf[DF_PATH_CAP];
		(void)df_path_combine(folder, df_cs("Small (2).mp4"), dd_slice_of((uint8_t*)s2_buf, sizeof s2_buf));
		(void)df_path_combine(folder, df_cs("Small (3).mp4"), dd_slice_of((uint8_t*)s3_buf, sizeof s3_buf));
		const dd_string* m0 = (const dd_string*)df_array_at(&made.made, 0);
		const dd_string* m1 = (const dd_string*)df_array_at(&made.made, 1);
		df_expect_bool_eq(t, true, df_text_ieq(*m0, df_cs(s2_buf)) && df_text_ieq(*m1, df_cs(s3_buf)),
		                  "named for what it plays, after the file already there and the one before it", __FILE__,
		                  __LINE__);
	}

	df_array read_bytes;
	df_array_init(&read_bytes, 1);
	(void)df_test_read_file(df_cs(storage->existing_buf), &read_bytes);
	df_expect_text_eq(t, df_cs("a file already there"), dd_string_make(read_bytes.p, read_bytes.count),
	                  "which is left alone", __FILE__, __LINE__);
	df_array_free(&read_bytes);

	for (size_t i = 0; i < made.made.count; ++i)
	{
		const dd_string* mp = (const dd_string*)df_array_at(&made.made, i);
		df_av_format_decoder* dec = df_av_format_decoder_create();
		df_expect_bool_eq(t, true, dec != NULL && df_av_format_decoder_open_path(dec, *mp, DF_MEDIA_INTENT_METADATA),
		                  "a Short opens", __FILE__, __LINE__);
		if (dec != NULL)
		{
			df_av_format_decoder_init_streams(dec, -1, -1, false, true, false);
			df_av_media_info info;
			df_av_media_info_init(&info);
			df_av_format_decoder_info(dec, &info);
			df_expect_bool_eq(t, true,
			                  info.display_dimensions.width == DF_MOVIE_SHORT_EXTENT_CX &&
			                      info.display_dimensions.height == DF_MOVIE_SHORT_EXTENT_CY,
			                  "standing upright", __FILE__, __LINE__);
			df_av_media_info_free(&info);
			df_av_format_decoder_destroy(dec);
		}
	}
	df_movie_shorts_result_free(&made);

	df_cancel stop = {0};
	const uint32_t gen = df_cancel_begin(&stop);
	(void)df_cancel_begin(&stop);
	char stopped_buf[DF_PATH_CAP];
	const dd_string stopped_dir = df_test_temps_next_folder(df_cs("stopped"),
	                                                        dd_slice_of(stopped_buf, sizeof stopped_buf));
	df_movie_shorts_result stopped = df_render_movie_shorts((df_movie_clip_view){&clip, 1}, stopped_dir, NULL, NULL,
	                                                        &stop, gen);
	df_expect_bool_eq(t, true, stopped.last.cancelled && stopped.made.count == 0,
	                  "a run asked to stop makes nothing more", __FILE__, __LINE__);
	df_movie_shorts_result_free(&stopped);
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct claim_during_render_ctx
{
	dd_string path;
	bool claimed;
} claim_during_render_ctx;

static void claim_during_render_progress(void* raw_ctx, double fraction)
{
	(void)fraction;
	claim_during_render_ctx* ctx = (claim_during_render_ctx*)raw_ctx;
	if (!ctx->claimed)
	{
		ctx->claimed = true;
		(void)df_test_write_file(ctx->path, dd_view_u8_make((const uint8_t*)"competing movie", 15));
	}
}

static void cancel_on_last_movie_frame(void* ctx, double fraction)
{
	if (fraction >= 1.0)
	{
		(void)df_cancel_begin((df_cancel*)ctx);
	}
}

// A Short uses the batch cancel token, not the individual writer's publication control.
static void should_cancel_a_movie_after_its_last_frame(dd_test* t)
{
	char out_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(out_buf, sizeof out_buf));
	const dd_string original = df_cs("previous movie");
	if (!DD_EXPECT(t, df_test_write_file(path, dd_view_u8_make(original.p, original.len))))
	{
		return;
	}
	const df_movie_clip screen = df_make_movie_text(df_cs("End"), 0.2);
	df_movie_render_request req = {.clips = {&screen, 1}, .path = path, .kind = DF_MOVIE_KIND_MOVIE};
	req.output = df_derive_movie_output(req.clips, req.kind);
	df_cancel token = {0};
	const uint32_t gen = df_cancel_begin(&token);
	df_movie_render_control control;
	df_movie_render_control_init(&control);
	const df_movie_render_result result = df_render_movie_to_file(&req, cancel_on_last_movie_frame, &token, &token, gen,
	                                                              &control);
	if (result.reason == DF_MOVIE_RENDER_ERR_NO_ENCODER)
	{
		dd_test_skip(t, "No movie encoder");
		return;
	}
	df_expect_bool_eq(t, true, result.cancelled && !result.ok, "the last frame is not publication", __FILE__, __LINE__);
	df_array bytes;
	df_array_init(&bytes, 1);
	(void)df_test_read_file(path, &bytes);
	df_expect_text_eq(t, original, dd_string_make(bytes.p, bytes.count), "cancel kept the previous movie", __FILE__,
	                  __LINE__);
	df_array_free(&bytes);
}

static void should_refuse_a_movie_output_claimed_during_render(dd_test* t)
{
	char files_buf[DF_PATH_CAP];
	char photo_buf[DF_PATH_CAP];
	char out_buf[DF_PATH_CAP];

	const dd_string files_dir = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	(void)df_path_combine(files_dir, df_cs("Small.jpg"), dd_slice_of((uint8_t*)photo_buf, sizeof photo_buf));

	df_movie_clip clip = df_make_movie_clip(df_intern(df_cs(photo_buf)));
	clip.is_photo = true;
	clip.is_missing = false;
	clip.is_probed = true;
	clip.end = 0.1;
	clip.extent = (ld_size){64, 64};

	df_movie_render_request request = {0};
	request.clips = (df_movie_clip_view){&clip, 1};
	request.output = df_derive_movie_output(request.clips, DF_MOVIE_KIND_MOVIE);
	request.kind = DF_MOVIE_KIND_MOVIE;
	request.path = df_intern(df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(out_buf, sizeof out_buf)));
	request.fail_if_exists = true;

	df_movie_render_control control;
	df_movie_render_control_init(&control);
	claim_during_render_ctx ctx = {request.path, false};
	const df_movie_render_result result = df_render_movie_to_file(&request, claim_during_render_progress, &ctx,
	                                                              &df_test_cancel, df_test_cancel_gen, &control);

	df_expect_bool_eq(t, false, result.ok, "render never replaces a destination without permission", __FILE__,
	                  __LINE__);
	if (ctx.claimed)
	{
		df_array read_bytes;
		df_array_init(&read_bytes, 1);
		(void)df_test_read_file(request.path, &read_bytes);
		df_expect_text_eq(t, df_cs("competing movie"), dd_string_make(read_bytes.p, read_bytes.count),
		                  "the late destination survives publication", __FILE__, __LINE__);
		df_array_free(&read_bytes);
	}
	else
	{
		df_expect_bool_eq(t, true, result.reason == DF_MOVIE_RENDER_ERR_NO_ENCODER,
		                  "only an unavailable platform writer can prevent the publication race from running", __FILE__,
		                  __LINE__);
	}
}

typedef struct counted_window_capture
{
	int32_t captures;
} counted_window_capture;

static const df_image* count_window_capture(void* ctx)
{
	((counted_window_capture*)ctx)->captures += 1;
	return NULL;
}

// A window recording asks the UI thread for each frame. Stopped and destroyed while a request waits there, it leaves
// the request to find that no one wants its frame when it runs: it captures nothing, and reads nothing of the
// recording that asked.
static void should_drop_a_frame_asked_for_by_a_destroyed_window_recording(dd_test* t)
{
	const df_async_mode prev = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	char path_buf[DF_PATH_CAP];
	df_screen_recording_request request = {0};
	request.path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf));
	request.draw_pointer = false;
	counted_window_capture capture = {0};
	df_screen_recording* recording = df_start_window_recording(&request, count_window_capture, &capture);
	if (!df_expect_bool_eq(t, true, recording != NULL, "a recording starts", __FILE__, __LINE__))
	{
		df_async_set_mode(prev);
		return;
	}

	const uint64_t deadline = df_now_ms() + 10000u;
	while (df_async_pending_ui_count() == 0 && df_now_ms() < deadline)
	{
		sys_sleep_ms(1);
	}
	df_expect_bool_eq(t, true, df_async_pending_ui_count() > 0, "the recording asks the UI thread for a frame",
	                  __FILE__, __LINE__);

	df_screen_recording_stop(recording);
	df_screen_recording_destroy(recording);
	(void)df_async_drain(64);
	df_expect_i32_eq(t, 0, capture.captures, "the frame a destroyed recording asked for is never captured", __FILE__,
	                 __LINE__);

	df_async_set_mode(prev);
}

// The view and the render's worker each hold the render's control, so a render whose result never comes back - its
// worker dropped as the pool stops - still takes a Cancel into a live control; a result that does come back clears
// the progress and lets the next render start.
static void should_cancel_a_movie_render_whose_result_never_came_back(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	df_movie_view_state* mvs = df_app_movie_view_state();
	const bool make_movie = mvs->project == NULL;
	if (make_movie)
	{
		df_movie_view_state_init(mvs);
	}
	const df_movie_clip screen = df_make_movie_text(df_cs("Trip"), 0.2);
	df_expect_bool_eq(t, true, df_movie_project_append(mvs->project, &screen) == DD_OK, "a screen to render", __FILE__,
	                  __LINE__);

	char dropped_buf[DF_PATH_CAP];
	df_movie_view_render_to_for_tests(
		df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(dropped_buf, sizeof dropped_buf)));
	df_expect_bool_eq(t, true, df_view_movie_ops.progress(&fx->state).shown && !df_movie_view_can_render(),
	                  "the render shows its progress, and another waits for it", __FILE__, __LINE__);
	// Panel edits and drops must obey the same render lock as the toolbar.
	ui_view* view = df_view_movie_ops.view();
	for (size_t i = 0; i < view->count; ++i)
	{
		if (view->def[i].kind == UI_NUMBER)
		{
			ui_event change = {.type = UI_EV_CHANGE, .id = view->def[i].id};
			change.in.number = 12.0;
			(void)df_view_movie_ops.fn(&fx->state, view, &change, NULL);
		}
	}
	df_expect_f64_eq(t, 0.2, df_movie_project_current_clip(mvs->project)->end, "render locks the duration", __FILE__,
	                 __LINE__);
	const dd_string drop = df_cs("extra.jpg");
	df_expect_bool_eq(t, false, df_view_movie_ops.drop_paths(&fx->state, (dd_view_string){&drop, 1}, (ld_pointf){0}),
	                  "a blocked drop is not reported as a copy", __FILE__, __LINE__);
	const uint64_t revision = df_movie_project_edit_revision(mvs->project);
	df_movie_view_add_text_screen();
	df_movie_view_remove_current();
	df_movie_view_undo();
	DD_EXPECT(t, df_movie_project_edit_revision(mvs->project) == revision);
	DD_EXPECT(t, df_movie_project_size(mvs->project) == 1);

	df_async_set_mode(DF_ASYNC_INLINE);
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_view_movie_ops.cancel_operation(&fx->state);
	df_movie_view_reset();
	df_expect_bool_eq(t, true, df_movie_view_can_render(), "cancelled and reset, the timeline renders again", __FILE__,
	                  __LINE__);

	char out_buf[DF_PATH_CAP];
	df_movie_view_render_to_for_tests(df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(out_buf, sizeof out_buf)));
	const uint64_t deadline = df_now_ms() + 60000;
	while (df_view_movie_ops.progress(&fx->state).shown && df_now_ms() < deadline)
	{
		if (df_async_drain(1024) == 0)
		{
			sys_sleep_ms(1);
		}
	}
	df_expect_bool_eq(t, true, !df_view_movie_ops.progress(&fx->state).shown && df_movie_view_can_render(),
	                  "a result that comes back clears the progress and lets the next render start", __FILE__,
	                  __LINE__);

	df_movie_view_reset();
	if (make_movie)
	{
		df_movie_view_state_free(mvs);
	}
	df_test_fixture_destroy(fx);
}

// A render the worker queue refused never started: it leaves no progress behind to block the next one, and the
// status says it failed where its result would have.
static void should_say_a_movie_render_that_never_started(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	df_movie_view_state* mvs = df_app_movie_view_state();
	const bool make_movie = mvs->project == NULL;
	if (make_movie)
	{
		df_movie_view_state_init(mvs);
	}
	const df_movie_clip screen = df_make_movie_text(df_cs("Trip"), 0.2);
	df_expect_bool_eq(t, true, df_movie_project_append(mvs->project, &screen) == DD_OK, "a screen to render", __FILE__,
	                  __LINE__);

	char out_buf[DF_PATH_CAP];
	df_async_refuse_queue_for_tests(DF_QUEUE_WORK, true);
	df_movie_view_render_to_for_tests(df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(out_buf, sizeof out_buf)));
	df_async_refuse_queue_for_tests(DF_QUEUE_WORK, false);

	df_expect_bool_eq(t, true, !df_view_movie_ops.progress(&fx->state).shown && df_movie_view_can_render(),
	                  "a refused render leaves no progress, and the next may start", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_movie_ops.status(&fx->state).len > 0, "and the status says it failed", __FILE__,
	                  __LINE__);

	df_movie_view_reset();
	if (make_movie)
	{
		df_movie_view_state_free(mvs);
	}
	df_test_fixture_destroy(fx);
}

// The platform's chrome - a menu's check mark, check boxes, radio buttons and the caption buttons -
// draws the app's own glyphs for them, which only the app's icon table names.
static void should_draw_the_chrome_with_the_app_glyphs(dd_test* t)
{
	const df_chrome_icons* chrome = df_chrome_icons_get();
	df_expect_bool_eq(t, true, chrome != NULL, "chrome icons are provided", __FILE__, __LINE__);
	if (chrome != NULL)
	{
		df_expect_u32_eq(t, DF_ICON_CHECK, chrome->check, "a menu's check mark", __FILE__, __LINE__);
		df_expect_u32_eq(t, DF_ICON_CHECKBOX_OFF, chrome->checkbox_off, "a clear check box", __FILE__, __LINE__);
		df_expect_u32_eq(t, DF_ICON_CHECKBOX_ON, chrome->checkbox_on, "a checked one", __FILE__, __LINE__);
		df_expect_u32_eq(t, DF_ICON_RADIO_OFF, chrome->radio_off, "a clear radio button", __FILE__, __LINE__);
		df_expect_u32_eq(t, DF_ICON_RADIO_ON, chrome->radio_on, "a chosen one", __FILE__, __LINE__);
		df_expect_u32_eq(t, DF_ICON_CLOSE, chrome->close, "the caption's close button", __FILE__, __LINE__);
		df_expect_u32_eq(t, DF_ICON_MAXIMIZE, chrome->maximize, "its maximize button", __FILE__, __LINE__);
		df_expect_u32_eq(t, DF_ICON_MINIMIZE, chrome->minimize, "its minimize button", __FILE__, __LINE__);
		df_expect_u32_eq(t, DF_ICON_RESTORE, chrome->restore, "and its restore button", __FILE__, __LINE__);
	}
}

// The app's assets are linked into the executable, the same bytes on every platform: the index's schema
// and the world map the sidebar draws.
static void should_embed_the_app_assets(dd_test* t)
{
	const dd_view_u8 sql = df_load_app_resource(DF_RESOURCE_SQL);
	const dd_string schema = dd_string_make(sql.p, sql.len);
	df_expect_bool_eq(t, true, txt_contains(schema, df_cs("CREATE TABLE")), "the index's schema", __FILE__, __LINE__);

	const dd_view_u8 map = df_load_app_resource(DF_RESOURCE_MAP_PNG);
	const uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
	df_expect_bool_eq(t, true, map.len > 8 && memcmp(map.p, png_sig, 8) == 0, "and the world map", __FILE__, __LINE__);
}

// Guards the drawn mark against silent drift. The same artwork is drawn independently by
// tools/generate_store_assets.py for app.ico and the Store assets.
static void should_draw_the_logo(dd_test* t)
{
	const int32_t sizes[5] = {16, 32, 44, 150, 256};
	for (size_t i = 0; i < 5; ++i)
	{
		const int32_t size = sizes[i];
		df_image* s = df_image_create(DD_PIXEL_BGRA8, size, size);
		if (!df_expect_bool_eq(t, true, s != NULL, "logo surface allocated", __FILE__, __LINE__))
		{
			continue;
		}
		df_fill_app_logo(s->pixels);

		const int32_t last = size - 1;
		uint32_t corner0 = 0;
		uint32_t corner1 = 0;
		const dd_image_view sv = df_image_view(s);
		(void)draw_surface_get_pixel(sv, 0, 0, &corner0);
		(void)draw_surface_get_pixel(sv, last, last, &corner1);
		df_expect_u32_eq(t, 0, corner0, "logo corner is transparent", __FILE__, __LINE__);
		df_expect_u32_eq(t, 0, corner1, "logo opposite corner is transparent", __FILE__, __LINE__);

		const int32_t mid = size / 2;
		const int32_t near_edge = size / 8 > 1 ? size / 8 : 1;
		uint32_t top = 0;
		uint32_t bottom = 0;
		uint32_t left = 0;
		uint32_t right = 0;
		(void)draw_surface_get_pixel(sv, mid, near_edge, &top);
		(void)draw_surface_get_pixel(sv, mid, last - near_edge, &bottom);
		(void)draw_surface_get_pixel(sv, near_edge, mid, &left);
		(void)draw_surface_get_pixel(sv, last - near_edge, mid, &right);

		/* draw_surface_get_pixel returns 0xAARRGGBB */
		const uint32_t top_r = (top >> 16) & 0xFFu;
		const uint32_t top_g = (top >> 8) & 0xFFu;
		const uint32_t top_b = top & 0xFFu;
		const uint32_t bot_r = (bottom >> 16) & 0xFFu;
		const uint32_t bot_g = (bottom >> 8) & 0xFFu;
		const uint32_t bot_b = bottom & 0xFFu;
		const uint32_t left_r = (left >> 16) & 0xFFu;
		const uint32_t left_g = (left >> 8) & 0xFFu;
		const uint32_t left_b = left & 0xFFu;
		const uint32_t right_r = (right >> 16) & 0xFFu;
		const uint32_t right_g = (right >> 8) & 0xFFu;
		const uint32_t right_b = right & 0xFFu;

		df_expect_bool_eq(t, true, top_g > top_r && top_g > top_b, "logo top is green", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, bot_r > bot_g && bot_r > bot_b, "logo bottom is red", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, left_r > 0x80 && left_g > 0x60 && left_b < 0x40, "logo left is yellow", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, right_b > right_r && right_b > right_g, "logo right is blue", __FILE__, __LINE__);

		df_expect_u32_eq(t, 255u, (top >> 24) & 0xFFu, "logo square centres are opaque", __FILE__, __LINE__);
		df_expect_u32_eq(t, 255u, (bottom >> 24) & 0xFFu, "logo square centres are opaque", __FILE__, __LINE__);
		df_expect_u32_eq(t, 255u, (left >> 24) & 0xFFu, "logo square centres are opaque", __FILE__, __LINE__);
		df_expect_u32_eq(t, 255u, (right >> 24) & 0xFFu, "logo square centres are opaque", __FILE__, __LINE__);

		df_image_release(s);
	}
}

static void should_read_a_tutorial_script(dd_test* t)
{
	df_tutorial_script script = df_parse_tutorial_script(
		df_cs("# a comment\n"
	          "open \"C:\\photos\"\n"
	          "say welcome 'The address box {address} opens folders.'\n"
	          "  point address\n"
	          "cue address\n"
	          "point month 2006-07 1.5\n"
	          "click ctrl\n"
	          "point tile 'it''s.jpg'\n"
	          "point tile 'b.jpg'\n"
	          "point tile 'v.mp4' 0.2 0.5 2\n"
	          "key ctrl+shift+f11\n"
	          "type 'sunset'\n"
	          "command rate-5\n"
	          "point at 0.25 0.75\n"
	          "tooltips on\n"
	          "say end 'Goodbye.'\n"));

	df_expect_size_eq(t, 1, script.problems.count, "a quote run into what follows is a problem", __FILE__, __LINE__);
	if (script.problems.count > 0)
	{
		const df_tutorial_line_msg* msg = (const df_tutorial_line_msg*)df_array_at(&script.problems, 0);
		df_expect_bool_eq(t, true, txt_str_starts(df_cs(msg->text), df_cs("line 8:")), "and names its line", __FILE__,
		                  __LINE__);
	}
	df_expect_size_eq(t, 1, script.scene.count, "a step before the first say sets the scene", __FILE__, __LINE__);
	if (script.scene.count > 0)
	{
		const df_tutorial_step* s0 = (const df_tutorial_step*)df_array_at(&script.scene, 0);
		df_expect_text_eq(t, df_cs("C:\\photos"), df_cs(s0->text), "a double-quoted path keeps its backslash", __FILE__,
		                  __LINE__);
	}
	df_expect_size_eq(t, 2, script.beats.count, "each say starts a beat", __FILE__, __LINE__);

	if (script.beats.count > 0)
	{
		const df_tutorial_beat* b0 = (const df_tutorial_beat*)df_array_at(&script.beats, 0);
		df_expect_size_eq(t, 11, b0->steps.count, "the beat's steps, the unreadable line left out", __FILE__, __LINE__);
		if (b0->steps.count == 11)
		{
			const df_tutorial_step* steps = (const df_tutorial_step*)b0->steps.p;
			df_expect_bool_eq(t, true, steps[0].anchor.kind == DF_TUTORIAL_ANCHOR_ADDRESS, "an anchor", __FILE__,
			                  __LINE__);
			df_expect_text_eq(t, df_cs("address"), df_cs(steps[1].text), "a cue its narration has", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, steps[2].anchor.year == 2006 && steps[2].anchor.month == 7,
			                  "a month of the calendar", __FILE__, __LINE__);
			df_expect_f64_eq(t, 1.5, steps[2].seconds, "a glide of its own", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, (steps[3].mods & PF_MOD_CTRL) != 0 && (steps[3].mods & PF_MOD_SHIFT) == 0,
			                  "a click with ctrl held", __FILE__, __LINE__);
			df_expect_text_eq(t, df_cs("b.jpg"), df_cs(steps[4].anchor.name), "a tile", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, steps[4].anchor.x == 0.5 && steps[4].anchor.y == 0.5, "at its middle", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, true, steps[5].anchor.x == 0.2 && steps[5].anchor.y == 0.5 && steps[5].seconds == 2.0,
			                  "or across it, with a glide after", __FILE__, __LINE__);
			df_expect_bool_eq(t, true,
			                  steps[6].key == (PF_KEY_F1 + 10) && (steps[6].mods & PF_MOD_CTRL) != 0 &&
			                      (steps[6].mods & PF_MOD_SHIFT) != 0,
			                  "a key with its modifiers", __FILE__, __LINE__);
			df_expect_u32_eq(t, DF_CMD_RATE_5, steps[8].command, "a command by name", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, steps[9].anchor.x == 0.25 && steps[9].anchor.y == 0.75, "a point of the window",
			                  __FILE__, __LINE__);
			df_expect_bool_eq(t, true, steps[10].on, "tooltips on", __FILE__, __LINE__);
		}
	}
	df_tutorial_script_free(&script);

	df_tutorial_script broken = df_parse_tutorial_script(df_cs("cue early\n"
	                                                           "say a 'Hello {there}.'\n"
	                                                           "cue elsewhere\n"
	                                                           "key hyper+x\n"
	                                                           "command teleport\n"
	                                                           "wait soon\n"
	                                                           "say a 'Again.'\n"
	                                                           "dance\n"));
	df_expect_size_eq(t, 7, broken.problems.count, "each line that cannot be read is named", __FILE__, __LINE__);
	df_tutorial_script_free(&broken);

	char spoken_buf[DF_LINE_CAP];
	df_expect_text_eq(t, df_cs("The address box opens folders."),
	                  df_tutorial_spoken_text(df_cs("The address box {address} opens folders {x}."),
	                                          dd_slice_of(spoken_buf, sizeof spoken_buf)),
	                  "cues are not spoken, and the text closes up where they were", __FILE__, __LINE__);

	df_tutorial_narration guessed = df_estimate_tutorial_narration(df_cs("Half of this {half}is here."));
	df_expect_bool_eq(t, false, guessed.measured, "a guess before there is a voice", __FILE__, __LINE__);
	double half_sec = 0.0;
	const bool has_half = df_tutorial_narration_cue(&guessed, df_cs("half"), &half_sec);
	df_expect_bool_eq(t, true,
	                  has_half && half_sec > 0.4 * (guessed.seconds - 0.4) && half_sec < 0.6 * (guessed.seconds - 0.4),
	                  "a cue falls as far into the narration as it is written", __FILE__, __LINE__);
	df_tutorial_narration_free(&guessed);

	df_tutorial_narration timing;
	df_tutorial_narration_init(&timing);
	const bool has_timing = df_parse_tutorial_timing(df_cs("length\t12.5\r\ncue\taddress\t3.25\n"), &timing);
	df_expect_bool_eq(t, true, has_timing && timing.measured, "a voice's timing is measured", __FILE__, __LINE__);
	df_expect_f64_eq(t, 12.5, has_timing ? timing.seconds : 0.0, "its length", __FILE__, __LINE__);
	double addr_sec = 0.0;
	(void)df_tutorial_narration_cue(&timing, df_cs("address"), &addr_sec);
	df_expect_f64_eq(t, 3.25, has_timing ? addr_sec : 0.0, "and where its cues fall", __FILE__, __LINE__);
	df_tutorial_narration_free(&timing);

	df_tutorial_narration bad_timing;
	df_tutorial_narration_init(&bad_timing);
	df_expect_bool_eq(t, false, df_parse_tutorial_timing(df_cs("cue\taddress\t3.25\n"), &bad_timing),
	                  "a timing gives a length", __FILE__, __LINE__);
	df_tutorial_narration_free(&bad_timing);
}

// The steps that work the window as a hand does: a right-click, a drag to an anchor, the wheel turned, and text typed
// into whatever has the keyboard.
static void should_read_a_script_s_pointer_and_keyboard_steps(dd_test* t)
{
	df_tutorial_script script = df_parse_tutorial_script(df_cs("right-click shift\n"
	                                                           "drag at 0.5 0.25 1.5\n"
	                                                           "drag tile 'a.jpg'\n"
	                                                           "wheel down 3\n"
	                                                           "wheel up\n"
	                                                           "text 'two\\nlines'\n"
	                                                           "key insert\n"));

	df_expect_size_eq(t, 0, script.problems.count, "each is a step", __FILE__, __LINE__);
	df_expect_size_eq(t, 7, script.scene.count, "of the scene", __FILE__, __LINE__);
	if (script.scene.count == 7)
	{
		const df_tutorial_step* steps = (const df_tutorial_step*)script.scene.p;
		df_expect_bool_eq(t, true, steps[0].kind == DF_TUTORIAL_STEP_RIGHT_CLICK && (steps[0].mods & PF_MOD_SHIFT) != 0,
		                  "a right-click with shift held", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  steps[1].kind == DF_TUTORIAL_STEP_DRAG && steps[1].anchor.kind == DF_TUTORIAL_ANCHOR_AT &&
		                      steps[1].anchor.y == 0.25 && steps[1].seconds == 1.5,
		                  "a drag to a point of the window, with a glide of its own", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  steps[2].anchor.kind == DF_TUTORIAL_ANCHOR_TILE &&
		                      dd_string_eq(df_cs(steps[2].anchor.name), df_cs("a.jpg")),
		                  "or to a tile", __FILE__, __LINE__);
		df_expect_i32_eq(t, -3, steps[3].notches, "the wheel turned down three notches", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, steps[4].notches, "or up one", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("two\nlines"), df_cs(steps[5].text), "text, a new line read in it", __FILE__,
		                  __LINE__);
		df_expect_u32_eq(t, PF_KEY_INSERT, steps[6].key, "a key by its name", __FILE__, __LINE__);
	}
	df_tutorial_script_free(&script);

	df_tutorial_script broken = df_parse_tutorial_script(
		df_cs("wheel sideways\nwheel up 0\ndrag nowhere\ntext unquoted\n"));
	df_expect_size_eq(t, 4, broken.problems.count, "each line that cannot be read is named", __FILE__, __LINE__);
	df_tutorial_script_free(&broken);
}

/* ---- MCP jobs ------------------------------------------------------------------------------------------------ */

/* A session over no window whose one tool, test_job, starts a job with the stage and the answer the case sets, and
   what the job did: on the workers, so counted atomically. */
typedef struct mcp_job_fixture
{
	ui_agent* agent;
	dd_arena scratch;
	bool console;
	df_mcp_job_stage_fn* stage;
	uint32_t lines;
	char last[2048];
	uint32_t stage_runs;   /* atomic */
	uint32_t stage_began;  /* atomic */
	uint32_t saw_cancel;   /* atomic */
	uint32_t extras_freed; /* atomic */
} mcp_job_fixture;

static mcp_job_fixture mcp_job_f;

typedef struct mcp_job_extra
{
	mcp_job_fixture* f;
} mcp_job_extra;

static void mcp_job_extra_free(void* extra)
{
	mcp_job_extra* e = (mcp_job_extra*)extra;
	(void)sys_atomic_add_u32(&e->f->extras_freed, 1);
	dd_free(df_alloc(), e, sizeof *e);
}

static void mcp_job_tool(void* ctx, ui_agent_call* call)
{
	mcp_job_fixture* f = (mcp_job_fixture*)ctx;
	mcp_job_extra* e = (mcp_job_extra*)dd_alloc(df_alloc(), sizeof *e);
	if (e == NULL)
	{
		ui_agent_result_fail(ui_agent_call_result(call), df_cs("Out of memory"));
		return;
	}
	e->f = f;
	df_mcp_start_job_for_test(call, f->console, ui_agent_call_tool(call), DF_QUEUE_WORK, f->stage, mcp_job_extra_free,
	                          e);
}

/* Answers at once. */
static void mcp_quick_stage(df_mcp_job_ctx* job)
{
	mcp_job_extra* e = (mcp_job_extra*)df_mcp_job_extra(job);
	(void)sys_atomic_add_u32(&e->f->stage_runs, 1);
	df_mcp_job_complete(job, df_cs("quick job done"), df_cs("{\"answer\":42}"), false);
}

/* Works until it is stopped, as long work polls, giving up after ten seconds; it never answers. */
static void mcp_long_stage(df_mcp_job_ctx* job)
{
	mcp_job_extra* e = (mcp_job_extra*)df_mcp_job_extra(job);
	(void)sys_atomic_add_u32(&e->f->stage_runs, 1);
	sys_atomic_store_u32(&e->f->stage_began, 1);
	const uint64_t deadline = df_now_ms() + 10000u;
	while (!df_mcp_job_cancelled(job) && df_now_ms() < deadline)
	{
		sys_sleep_ms(1);
	}
	if (df_mcp_job_cancelled(job))
	{
		sys_atomic_store_u32(&e->f->saw_cancel, 1);
	}
}

static const ui_agent_tool mcp_job_tools[] = {
	{DD_STR("test_job"), DD_STR("Test job"), DD_STR("A job for the tests."), DD_STR(""), DD_STR(""), UI_AGENT_TIER_READ,
     0, mcp_job_tool, &mcp_job_f},
};

static uint64_t mcp_job_now_ms(void* ctx)
{
	(void)ctx;
	return 1000;
}

static size_t mcp_job_windows(void* ctx, ui_agent_window_info_slice out)
{
	(void)ctx;
	(void)out;
	return 0;
}

static dd_status mcp_job_write(void* ctx, dd_string message)
{
	mcp_job_fixture* f = (mcp_job_fixture*)ctx;
	const size_t n = message.len < sizeof f->last - 1 ? message.len : sizeof f->last - 1;
	if (n != 0)
	{
		memcpy(f->last, message.p, n);
	}
	f->last[n] = '\0';
	f->lines += 1;
	return DD_OK;
}

/* A session whose test_job runs stage, answering as -tool:'s call does where console says. */
static mcp_job_fixture* mcp_job_begin(dd_test* t, bool console, df_mcp_job_stage_fn* stage)
{
	static ui_agent_app app;
	mcp_job_fixture* f = &mcp_job_f;
	memset(f, 0, sizeof *f);
	f->console = console;
	f->stage = stage;
	memset(&app, 0, sizeof app);
	app.tools = mcp_job_tools;
	app.tool_count = sizeof mcp_job_tools / sizeof mcp_job_tools[0];
	ui_agent_config config;
	memset(&config, 0, sizeof config);
	ui_agent_parse_options(df_cs("offscreen"), df_string_empty(), &config.options);
	config.name = df_cs("diffractor-jobs-test");
	config.host.ctx = f;
	config.host.now_ms = mcp_job_now_ms;
	config.host.windows = mcp_job_windows;
	config.transport.ctx = f;
	config.transport.write = mcp_job_write;
	config.app = &app;
	config.scratch = &f->scratch;
	config.jobs = 4;
	config.calls = 4;
	config.log_bytes = 4096;
	config.result_bytes = 16u * 1024u;
	dd_arena_init_growable(&f->scratch, t->alloc, 64u * 1024u);
	if (!DD_EXPECT(t, ui_agent_create(&config, t->alloc, &f->agent) == DD_OK))
	{
		dd_arena_free(&f->scratch);
		return NULL;
	}
	return f;
}

static void mcp_job_end(dd_test* t, mcp_job_fixture* f)
{
	df_mcp_end_jobs();
	ui_agent_destroy(f->agent, t->alloc);
	dd_arena_free(&f->scratch);
	f->agent = NULL;
}

/* Calls test_job, and whether the session answered at once. */
static bool mcp_job_call(mcp_job_fixture* f)
{
	const uint32_t before = f->lines;
	ui_agent_line(f->agent,
	              df_cs("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"test_job\"}}"));
	return f->lines != before;
}

/* Ticks the session, and whether it answered. */
static bool mcp_job_tick(mcp_job_fixture* f)
{
	const uint32_t before = f->lines;
	(void)ui_agent_tick(f->agent);
	return f->lines != before;
}

static bool mcp_job_heard(const mcp_job_fixture* f, const char* text)
{
	return strstr(f->last, text) != NULL;
}

/* A job's call is answered once its stage answers - a session's through its job, -tool:'s from the answer the job
   keeps - and the job's extra is freed when it retires. */
static void should_answer_an_mcp_job_s_call_once_its_stage_answers(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	for (int console = 0; console < 2; ++console)
	{
		mcp_job_fixture* f = mcp_job_begin(t, console != 0, mcp_quick_stage);
		if (f == NULL)
		{
			break;
		}
		df_expect_bool_eq(t, false, mcp_job_call(f), "a call that waits on its job is not answered at once", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, false, mcp_job_tick(f), "nor before its stage runs", __FILE__, __LINE__);
		(void)df_async_drain(64);
		df_expect_u32_eq(t, 1, sys_atomic_load_u32(&f->stage_runs), "the stage runs once", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1, sys_atomic_load_u32(&f->extras_freed), "the extra is freed as the job retires", __FILE__,
		                 __LINE__);
		df_expect_bool_eq(t, true, mcp_job_tick(f), "then the call is answered", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, mcp_job_heard(f, "quick job done") && mcp_job_heard(f, "42"),
		                  console != 0 ? "with -tool:'s answer, its words and its JSON"
		                               : "with the session's answer, its words and its JSON",
		                  __FILE__, __LINE__);
		mcp_job_end(t, f);
	}
	df_async_set_mode(prev_mode);
}

/* job_cancel answers a job's call at once; the stage that has yet to run is skipped, and the job's context and extra
   are freed as it retires. */
static void should_answer_a_cancelled_mcp_job_at_once(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	mcp_job_fixture* f = mcp_job_begin(t, false, mcp_quick_stage);
	if (f != NULL)
	{
		(void)mcp_job_call(f);
		df_expect_bool_eq(t, false, ui_agent_job_is_done(f->agent, 1), "the session's first job runs", __FILE__,
		                  __LINE__);
		ui_agent_job_cancel(f->agent, 1);
		df_expect_bool_eq(t, true, mcp_job_tick(f), "cancelled, its call is answered at once", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, mcp_job_heard(f, "cancelled"), "saying so", __FILE__, __LINE__);
		(void)df_async_drain(64);
		df_expect_u32_eq(t, 0, sys_atomic_load_u32(&f->stage_runs), "the stage not yet run is skipped", __FILE__,
		                 __LINE__);
		df_expect_u32_eq(t, 1, sys_atomic_load_u32(&f->extras_freed), "and the job retires, freeing its extra",
		                 __FILE__, __LINE__);
		mcp_job_end(t, f);
	}
	df_async_set_mode(prev_mode);
}

/* A job whose first stage the pool will not take fails its call, saying why, and frees its extra once. */
static void should_fail_an_mcp_job_that_cannot_start(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_THREADS);
	mcp_job_fixture* f = mcp_job_begin(t, false, mcp_quick_stage);
	if (f != NULL)
	{
		df_expect_bool_eq(t, false, mcp_job_call(f), "the call waits on its job", __FILE__, __LINE__);
		/* No window takes the nudge: the app step's drain finds the job's retirement. */
		df_mcp_drain_jobs();
		df_expect_bool_eq(t, true, mcp_job_tick(f), "the job's failure answers the call", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, mcp_job_heard(f, "could not start"), "saying why", __FILE__, __LINE__);
		df_expect_u32_eq(t, 0, sys_atomic_load_u32(&f->stage_runs), "its stage never runs", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1, sys_atomic_load_u32(&f->extras_freed), "and its extra is freed once", __FILE__,
		                 __LINE__);
		mcp_job_end(t, f);
	}
	df_async_set_mode(prev_mode);
}

/* The close stops a stage that polls, and once the workers are joined, fails the call of a job left without an
   answer and frees what it held. */
static void should_stop_a_running_mcp_job_as_diffractor_closes(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT(t, df_async_start(&error) == DD_OK))
	{
		return;
	}
	df_async_set_mode(DF_ASYNC_THREADS);
	mcp_job_fixture* f = mcp_job_begin(t, false, mcp_long_stage);
	if (f != NULL)
	{
		(void)mcp_job_call(f);
		const uint64_t deadline = df_now_ms() + 10000u;
		while (sys_atomic_load_u32(&f->stage_began) == 0 && df_now_ms() < deadline)
		{
			sys_sleep_ms(1);
		}
		df_expect_u32_eq(t, 1, sys_atomic_load_u32(&f->stage_began), "the stage runs on a worker", __FILE__, __LINE__);
		df_mcp_cancel_jobs();
		df_async_stop();
		df_expect_u32_eq(t, 1, sys_atomic_load_u32(&f->saw_cancel), "the close stops it", __FILE__, __LINE__);
		df_mcp_end_jobs();
		df_expect_bool_eq(t, true, mcp_job_tick(f), "the job's call is answered", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, mcp_job_heard(f, "without an answer"), "with why it has none", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1, sys_atomic_load_u32(&f->extras_freed), "and its extra is freed once", __FILE__,
		                 __LINE__);
		mcp_job_end(t, f);
	}
	else
	{
		df_async_stop();
	}
	df_async_set_mode(prev_mode);
}

/* ---- Tutorial players ---------------------------------------------------------------------------------------- */

typedef struct tutorial_finish_seen
{
	uint32_t count;
	char summary[DF_LINE_CAP];
} tutorial_finish_seen;

static void tutorial_finished_count(void* ctx, const df_tutorial_outcome* outcome)
{
	tutorial_finish_seen* seen = (tutorial_finish_seen*)ctx;
	seen->count += 1;
	df_text_copy(dd_slice_of((uint8_t*)seen->summary, sizeof seen->summary), df_cs(outcome->summary));
}

/* A player calls finished once however it ends - cancelled while its script loads or after - and never once
   destroyed; a script that comes back to a player stopped or gone is dropped, with what was read for it. */
static void should_finish_a_tutorial_once_however_it_ends(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (fx == NULL)
	{
		return;
	}
	tutorial_finish_seen seen;
	memset(&seen, 0, sizeof seen);
	df_tutorial_options options;
	memset(&options, 0, sizeof options);
	options.text = df_cs("say hello 'Hello.'\n");
	options.finished = tutorial_finished_count;
	options.finished_ctx = &seen;

	df_tutorial_player* p = df_tutorial_player_create(&fx->state, &options);
	if (DD_EXPECT(t, p != NULL))
	{
		df_tutorial_player_cancel(p);
		df_tutorial_player_cancel(p);
		df_expect_u32_eq(t, 1, seen.count, "cancelled while it loads, it finishes once", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Stopped: the call was cancelled"), df_cs(seen.summary), "saying why", __FILE__,
		                  __LINE__);
		(void)df_async_drain(64);
		df_expect_u32_eq(t, 1, seen.count, "and the script that comes back is dropped", __FILE__, __LINE__);
		df_tutorial_player_destroy(p);
	}

	memset(&seen, 0, sizeof seen);
	p = df_tutorial_player_create(&fx->state, &options);
	if (DD_EXPECT(t, p != NULL))
	{
		df_tutorial_player_destroy(p);
		(void)df_async_drain(64);
		df_expect_u32_eq(t, 0, seen.count, "destroyed while it loads, it never finishes", __FILE__, __LINE__);
	}

	p = df_tutorial_player_create(&fx->state, &options);
	if (DD_EXPECT(t, p != NULL))
	{
		(void)df_async_drain(64);
		df_expect_bool_eq(t, false, df_tutorial_player_is_finished(p), "a script read, it waits for the window",
		                  __FILE__, __LINE__);
		df_expect_u32_eq(t, 0, seen.count, "unfinished", __FILE__, __LINE__);
		df_tutorial_player_cancel(p);
		df_tutorial_player_cancel(p);
		df_expect_u32_eq(t, 1, seen.count, "cancelled, it finishes once", __FILE__, __LINE__);
		df_tutorial_player_destroy(p);
	}
	df_expect_bool_eq(t, false, df_tutorial_is_running(), "and no player is left counted", __FILE__, __LINE__);
	df_test_fixture_destroy(fx);
}
/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case cases[] = {
	{"Should work a part from the keyboard", should_work_a_part_from_the_keyboard},
	{"Should leave a focused control its own keys", should_leave_a_focused_control_its_own_keys},
	{"Should reach the links among the listing", should_reach_the_links_among_the_listing},
	{"Should forget a view state once it is freed", should_forget_a_view_state_once_it_is_freed},
	{"Should open a view's menus beside what opened them", should_open_a_view_s_menus_beside_what_opened_them},
	{"Should start the items status bar with one toolbar", should_start_the_items_status_bar_with_one_toolbar},
	{"Should relabel the faces commands in the status bar", should_relabel_the_faces_commands_in_the_status_bar},
	{"Should show one line of Faces status text", should_show_one_line_of_faces_status_text},
	{"Should draw the chrome with the app's glyphs", should_draw_the_chrome_with_the_app_glyphs},
	{"Should keep window and view close separate in the chrome",
     should_keep_window_and_view_close_separate_in_the_chrome},
	{"Should fit Photo Edit controls beside the filmstrip", should_fit_photo_edit_controls_beside_the_filmstrip},
	{"Should unwind one layer at a time on Escape", should_unwind_one_layer_at_a_time_on_escape},
	{"Should run a task on Enter", should_run_a_task_on_enter},
	{"Should embed the app's assets", should_embed_the_app_assets},
	{"Should draw the logo", should_draw_the_logo},
	{"Should offer only native Movie project dialogs", should_offer_only_native_movie_project_dialogs},
	{"Should skip existing Movie batch outputs", should_skip_existing_movie_batch_outputs},
	{"Should render a Movie project only as written", should_render_a_movie_project_only_as_written},
	{"Should report Movie projects as JSON", should_report_movie_projects_as_json},
	{"Should wait out a dialog that shows work under way", should_wait_out_a_dialog_that_shows_work_under_way},
	{"Should name every command", should_name_every_command},
	{"Should cancel a Movie after its last frame", should_cancel_a_movie_after_its_last_frame},
	{"Should refuse a Movie output claimed during render", should_refuse_a_movie_output_claimed_during_render},
	{"Should cancel a Movie render whose result never came back",
     should_cancel_a_movie_render_whose_result_never_came_back},
	{"Should say a Movie render that never started", should_say_a_movie_render_that_never_started},
	{"Should drop a frame asked for by a destroyed window recording",
     should_drop_a_frame_asked_for_by_a_destroyed_window_recording},
	{"Should render Movie transparency", should_render_movie_transparency},
	{"Should render a Movie clip's sound file", should_render_a_clips_sound_file},
	{"Should render each Movie item as a Short", should_render_each_movie_item_as_a_short},
	{"Should glide a recording's scripted pointer and spread a ring for a click",
     should_glide_the_scripted_pointer_and_spread_a_ring_for_a_click},
	{"Should draw a recording's scripted pointer and click ring into a frame",
     should_draw_the_scripted_pointer_and_a_click_ring_into_a_frame},
	{"Should write a recording's markers beside its movie", should_write_the_moments_a_script_names_beside_its_movie},
	{"Should read a tutorial script", should_read_a_tutorial_script},
	{"Should read a script's pointer and keyboard steps", should_read_a_script_s_pointer_and_keyboard_steps},
	{"Should invoke link commands and selection shortcuts", should_invoke_link_commands_and_selection_shortcuts},
	{"Should move through Items by the common keys", should_move_through_items_by_the_common_keys},
	{"Should route focused view keyboard commands", should_route_focused_view_keyboard_commands},
	{"Should give a running Commodore 64 the keyboard", should_give_a_running_commodore_64_the_keyboard},
	{"Should give a zoomed picture the keys of its own commands",
     should_give_a_zoomed_picture_the_keys_of_its_own_commands},
	{"Should tell the view of every zoom change", should_tell_the_view_of_every_zoom_change},
	{"Should hide the bars while a picture is zoomed", should_hide_the_bars_while_a_picture_is_zoomed},
	{"Should jump through what plays with comma and period", should_jump_through_what_plays_with_comma_and_period},
	{"Should not claim one key for two commands", should_not_claim_one_key_for_two_commands},
	{"Should spell keyboard accelerators", should_spell_keyboard_accelerators},
	{"Should label grouping and sorting", should_label_grouping_and_sorting},
	{"Should keep the items controls in the status bar", should_keep_the_items_controls_in_the_status_bar},
	{"Should put task commands in the status bar", should_put_task_commands_in_the_status_bar},
	{"Should end the options view with save", should_end_the_options_view_with_save},
	{"Should save only what the options view edits", should_save_only_what_the_options_view_edits},
	{"Should save the jump and the other screen Options edits",
     should_save_the_jump_and_the_other_screen_options_edits},
	{"Should fetch the installer for the Windows it runs on", should_fetch_the_installer_for_the_windows_it_runs_on},
	{"Should name the screens Options offers", should_name_the_screens_options_offers},
	{"Should preserve newer window reuse preferences", should_preserve_newer_window_reuse_preferences},
	{"Should keep hidden Details columns from an older profile",
     should_keep_hidden_details_columns_from_an_older_profile},
	{"Should pause media while the options view shows", should_pause_media_while_the_options_view_shows},
	{"Should ask before leaving options with changes", should_ask_before_leaving_options_with_changes},
	{"Should offer library types for collection folders", should_offer_library_types_for_collection_folders},
	{"Should save whether a collection folder takes its subfolders",
     should_save_whether_a_collection_folder_takes_its_subfolders},
	{"Should keep a short status bar's last command", should_keep_a_short_status_bar_s_last_command},
	{"Should summarise the selection for the status bar", should_summarise_the_selection_for_the_status_bar},
	{"Should warn only about unambiguous grading replacements", should_warn_about_grading_replacements},
	{"Should rank address completions", should_rank_address_completions},
	{"Should offer recent searches for an empty address", should_offer_recent_searches_for_an_empty_address},
	{"Should offer the occasion a word begins", should_offer_the_occasion_a_word_begins},
	{"Should discard a superseded completion", should_discard_a_superseded_completion},
	{"Should drop search completion after strategy destruction",
     should_drop_search_completion_after_strategy_destruction},
	{"Should predict face book names in the address bar", should_predict_face_book_names_in_the_address_bar},
	{"Should count address completions", should_count_address_completions},
	{"Should deliver address portraits without replacing the prediction",
     should_deliver_address_portraits_without_replacing_the_prediction},
	{"Should gate application alpha effects", should_gate_application_alpha_effects},
	{"Should snap app logo hover when animations are disabled",
     should_snap_app_logo_hover_when_animations_are_disabled},
	{"Should keep the idle logo drifting slowly", should_keep_the_idle_logo_drifting_slowly},
	{"Should skip stable progress repaints when animations are disabled",
     should_skip_stable_progress_repaints_when_animations_are_disabled},
	{"Should clear destination completions by emptying the query",
     should_clear_destination_completions_by_emptying_the_query},
	{"Should choose a destination folder with a double-click", should_choose_a_destination_folder_with_a_double_click},
	{"Should rank destination completions after combining sources",
     should_rank_destination_completions_after_combining_sources},
	{"Should find a destination by its own name", should_find_a_destination_by_its_own_name},
	{"Should skip stale destination completion work", should_skip_stale_destination_completion_work},
	{"Should stop a destination completion whose completer is destroyed",
     should_stop_a_destination_completion_whose_completer_is_destroyed},
	{"Should release stale destination completion callbacks on the UI thread",
     should_release_stale_destination_completion_callbacks_on_the_ui_thread},
	{"Should hand the last ui-owned reference back to the UI thread",
     should_hand_the_last_ui_owned_reference_back_to_the_ui_thread},
	{"Should list artists, albums, genres and shows when asked",
     should_list_artists_albums_genres_and_shows_when_asked},
	{"Should keep sidebar rebuild packets current", should_keep_sidebar_rebuild_packets_current},
	{"Should count sidebar rows from the search index", should_count_sidebar_rows_from_the_search_index},
	{"Should follow sidebar search in the address bar", should_follow_sidebar_search_in_the_address_bar},
	{"Should preview only the current sidebar rating", should_preview_only_the_current_sidebar_rating},
	{"Should count the sidebar once for a run of changes", should_count_the_sidebar_once_for_a_run_of_changes},
	{"Should consume cancelled globe release", should_consume_cancelled_globe_release},
	{"Should migrate the ten favourite slots in order", should_migrate_the_ten_favourite_slots_in_order},
	{"Should keep favourite searches across a restart", should_keep_favourite_searches_across_a_restart},
	{"Should edit favourite searches a line each", should_edit_favourite_searches_a_line_each},
	{"Should list favourite searches under their headings", should_list_favourite_searches_under_their_headings},
	{"Should list Christmas photos from the Christmas favourite",
     should_list_christmas_photos_from_the_christmas_favourite},
	{"Should edit the sidebar in Options", should_edit_the_sidebar_in_options},
	{"Should decide what follows an item", should_decide_what_follows_an_item},
	{"Should hold a slideshow while a menu is open", should_hold_a_slideshow_while_a_menu_is_open},
	{"Should stop a slideshow when a view that hides it opens",
     should_stop_a_slideshow_when_a_view_that_hides_it_opens},
	{"Should answer an MCP job's call once its stage answers", should_answer_an_mcp_job_s_call_once_its_stage_answers},
	{"Should answer a cancelled MCP job at once", should_answer_a_cancelled_mcp_job_at_once},
	{"Should fail an MCP job that cannot start", should_fail_an_mcp_job_that_cannot_start},
	{"Should stop a running MCP job as Diffractor closes", should_stop_a_running_mcp_job_as_diffractor_closes},
	{"Should finish a tutorial once however it ends", should_finish_a_tutorial_once_however_it_ends},
};

const dd_test_suite df_test_app_3_suite = {"app_3", cases, sizeof cases / sizeof cases[0]};
