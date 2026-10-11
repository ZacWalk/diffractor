// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application frame. Startup and shutdown, settings load and save, the main window's
// slots and views, draining view invalidation in dependency order, keyboard routing, switching views,
// single-instance forwarding, folder watches, update checks, crash reporting, and taskbar progress.

#include "app.h"

#include "app_colors.h"
#include "app_command_line.h"
#include "app_command_status.h"
#include "app_commands.h"
#include "app_crash_report.h"
#include "app_dialogs.h"
#include "app_mcp.h"
#include "app_perf.h"
#include "app_record.h"
#include "app_resources.h"
#include "app_settings.h"
#include "app_search.h"
#include "app_sidebar.h"
#include "app_text.h"
#include "app_toolbar.h"
#include "app_tutorial.h"
#include "app_util.h"
#include "app_version.h"
#include "av_format.h"
#include "av_movie_writer.h"
#include "av_player.h"
#include "crypto_sha.h"
#include "df_async.h"
#include "files.h"
#include "model.h"
#include "model_bulk_change.h"
#include "model_db.h"
#include "model_display.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_items.h"
#include "model_locations.h"
#include "model_search.h"
#include "platform_media_shell.h"
#include "ui_dialog.h"
#include "ui_elements.h"
#include "ui_map_common.h"
#include "ui_view.h"
#include "util_crash_files_db.h"
#include "util_spell.h"
#include "view_batch.h"
#include "view_edit.h"
#include "view_explore.h"
#include "view_faces.h"
#include "view_import.h"
#include "view_items.h"
#include "view_list.h"
#include "view_locate.h"
#include "view_media.h"
#include "view_movie.h"
#include "view_options.h"
#include "view_rename.h"
#include "view_selector.h"
#include "view_sync.h"
#include "view_tag_review.h"
#include "view_tags.h"

#include "libdesktop/draw/list.h"
#include "libdesktop/draw/test_host.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/data.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/platform/post.h"
#include "libdesktop/platform/shell.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/console.h"
#include "libdesktop/sys/cpu.h"
#include "libdesktop/sys/crash.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/instance.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/memory.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/sys/trash.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/sys/watch.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/json.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/ui/agent.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/host.h"
#include "libdesktop/ui/snapshot.h"
#include "libdesktop/ui/window.h"
#include "libdesktop/web/client.h"
#include "libdesktop/web/crash.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	DF_POST_TOKEN_INVALIDATE = 0x4446494E,   /* "DFIN" */
	DF_POST_TOKEN_OPEN_PENDING = 0x44464F50, /* "DFOP" */
	DF_POST_TOKEN_DELETE_CONFIRM = 0x44464443,
	DF_TIMER_TICK = 1,
	DF_TIMER_VIDEO = 2,
	DF_TICK_INTERVAL_MS = 50,
	DF_VIDEO_INTERVAL_MS = 16,
	DF_MAX_REENTRANCY_DEPTH = 8,
	DF_OPTIONS_VERSION = 1,
	DF_MAX_MONITORS = 16
};

typedef enum df_selector_strip_kind
{
	DF_SELECTOR_STRIP_NONE = 0,
	DF_SELECTOR_STRIP_EDIT,
	DF_SELECTOR_STRIP_METADATA
} df_selector_strip_kind;

typedef struct df_app_state
{
	df_location_cache locations;
	df_index_state index;
	df_cancel index_cancel;
	df_database db;
	df_av_player* player;
	df_edit_view_state edit_view_state;
	df_movie_view_state movie_view_state;
	uint64_t language_request;

	uintptr_t mailbox_view; /* atomic ui_view*: the title view, which hears posts and ticks; 0 while no window */
	bool video_timer_running;
	df_view_type active_view;
	bool window_started;
	float sidebar_slot_width;
	bool console_mode;
	bool safe_start;
	bool startup_settled;
	bool is_active;
	bool show_bars;
	bool task_running;
	df_view_type task_running_view;
	bool other_screen_shown;
	bool other_screen_left;
	ld_rect other_screen_bounds;

	uint32_t closing;                   /* atomic */
	uint32_t invalids;                  /* atomic */
	uint32_t view_redraw_whole;         /* atomic */
	uint32_t invalidate_posted;         /* atomic */
	uint32_t completing_pending_events; /* atomic */
	uint32_t pending_events_deferred;   /* atomic */
	df_invalidate_observer_fn* invalidate_observer;
	void* invalidate_observer_ctx;

	bool has_burner;
	bool has_burner_known;
	bool can_write_movies;
	bool can_write_movies_known;

	df_group_by starting_group_order;
	df_sort_by starting_sort_order;
	df_file_group_ref starting_media_filter[DF_FILTER_MAX_GROUPS];
	size_t starting_media_filter_count;
	char saved_current_search[DF_MESSAGE_CAP];

	uint64_t full_screen_auto_selected;
	df_view_type enter_task;         /* the task view whose run Enter asked for, until the pending events are done */
	bool enter_spent;                /* Enter is held since it opened a view or ran a task: its repeats run nothing */
	uint32_t full_screen_toggles;    /* asked for while no window was open: df_frame_full_screen_toggles */
	uint32_t unavailable_reports;    /* asked for while no window was open: df_frame_unavailable_reports */
	const df_overview* faces_listed; /* retained */
	df_work_progress_reports work_reports;

	/* Single instance & profile lock */
	sys_instance_lock profile_lock;
	sys_instance_receiver instance_receiver;
	sys_mutex instance_lock;
	char pending_instance_file[DF_PATH_CAP];
	bool forwarded_launch;
	bool instance_ready;
	uint32_t instance_takes_files;  /* atomic: DF_INSTANCE_*, published by the UI thread for the receiver's thread */
	uint32_t instance_reuse_window; /* atomic: the reuse_existing_window setting, published by the UI thread */
	uint32_t instance_open_queued;  /* atomic: open_pending_instance_file_task is posted and has not yet run */
	bool instance_claim_retry;
	double next_instance_claim;
	double next_face_book_poll;
	double next_face_scan_poll;

	/* Folder watcher */
	sys_watch* folder_watch;
	double folder_change_time;
	df_array folders_changed; /* dd_string (interned) */

	/* Transient status overlay */
	char status_title[DF_LINE_CAP];
	char status_text[DF_MESSAGE_CAP];

	/* Hover command */
	df_command hover_command;
	ld_rect hover_command_bounds;

	/* Thumbnail eviction guard */
	ld_rect last_eviction_bounds;
	bool has_last_eviction_bounds;

	/* Screen recording */
	df_screen_recording* recording;

	/* Test hooks */
	void (*test_delete_hook)(void* ctx, const df_item_set* items);
	void* test_delete_hook_ctx;
	bool (*test_can_open_search)(void* ctx, const df_search* search);
	void* test_can_open_search_ctx;
} df_app_state;

static df_app_state state;
static uint32_t g_p010_textures_disabled; /* atomic: 0 = enabled */

/* The test program's runner, which df_app_config was given; NULL in the application. */
static df_app_test_fn* g_tests;

static const ui_slot main_slots[] = {
	{.slot = DF_SLOT_TITLE, .dock = UI_TOP},
	{.slot = DF_SLOT_STATUS, .dock = UI_BOTTOM},
	{.slot = DF_SLOT_SIDEBAR, .dock = UI_LEFT, .split = {.initial = 260, .min = 64, .max_divisor = 3}},
	{.slot = DF_SLOT_TOOLS, .dock = UI_RIGHT, .split = {.initial = 300, .min = 240, .max_divisor = 2}, .hidden = 1},
	{.slot = DF_SLOT_EDIT_PANEL,
     .dock = UI_RIGHT,
     .split = {.initial = 300, .min = 240, .max_divisor = 2},
     .hidden = 1},
	{.slot = DF_SLOT_STRIP, .dock = UI_BOTTOM, .split = {.initial = 150, .min = 96, .max = 400}, .hidden = 1},
	{.slot = DF_SLOT_CLIENT, .dock = UI_FILL},
};

/* ---- Forward declarations ------------------------------------------------------------------------------------ */

static void load_options(const sys_settings* store);
static bool reuse_running_instance(bool forward_file);
static void open_pending_instance_file(void);
static void on_system_event(void* ctx, pf_system_event ev);
static void check_for_updates_and_location(void);
static void frame_tick(void);
static void tick(void);
static void update_other_screen_with_monitors(const pf_monitor* all, size_t count);
static void update_other_screen_side_with_monitors(const pf_monitor* all, size_t count);

/* ---- Accessors ----------------------------------------------------------------------------------------------- */

df_location_cache* df_app_locations(void)
{
	return &state.locations;
}

df_index_state* df_app_index(void)
{
	return &state.index;
}

df_database* df_app_database(void)
{
	df_database* const test_db = df_async_test_database();
	return test_db != NULL ? test_db : &state.db;
}

df_av_player* df_app_player(void)
{
	return state.player;
}

df_edit_view_state* df_app_edit_view_state(void)
{
	return &state.edit_view_state;
}

df_movie_view_state* df_app_movie_view_state(void)
{
	return &state.movie_view_state;
}

bool df_app_is_closing(void)
{
	return sys_atomic_load_u32(&state.closing) != 0;
}

/* A headless test's window, in place of the platform's. */
static ui_window* s_test_window;

ui_window* df_frame_window(void)
{
	return s_test_window != NULL ? s_test_window : pf_window_ui(DF_WINDOW_MAIN);
}

bool df_frame_is_open(void)
{
	return pf_window_exists(DF_WINDOW_MAIN);
}

bool df_frame_is_full_screen(void)
{
	return df_view_state_instance()->is_full_screen;
}

df_view_type df_frame_active_view(void)
{
	return state.active_view;
}

bool df_frame_other_screen_left(void)
{
	return state.other_screen_left;
}

bool df_frame_other_screen_shown(void)
{
	return state.other_screen_shown;
}

bool df_frame_can_write_movies(void)
{
	return state.can_write_movies_known && state.can_write_movies;
}

bool df_frame_has_burner(void)
{
	if (!state.has_burner_known)
	{
		state.has_burner = df_has_burner();
		state.has_burner_known = true;
	}
	return state.has_burner;
}

void df_frame_reset_has_burner(void)
{
	state.has_burner_known = false;
}

/* ---- View ops table ------------------------------------------------------------------------------------------ */

const df_view_ops* df_frame_view_ops(df_view_type type)
{
	switch (type)
	{
	case DF_VIEW_TYPE_NONE: return NULL;
	case DF_VIEW_TYPE_ITEMS: return &df_view_items_ops;
	case DF_VIEW_TYPE_MEDIA: return &df_view_media_ops;
	case DF_VIEW_TYPE_EDIT: return &df_view_edit_ops;
	case DF_VIEW_TYPE_MOVIE: return &df_view_movie_ops;
	case DF_VIEW_TYPE_RENAME: return &df_view_rename_ops;
	case DF_VIEW_TYPE_BATCH: return &df_view_batch_ops;
	case DF_VIEW_TYPE_IMPORT: return &df_view_import_ops;
	case DF_VIEW_TYPE_SYNC: return &df_view_sync_ops;
	case DF_VIEW_TYPE_LOCATE: return &df_view_locate_ops;
	case DF_VIEW_TYPE_TAGS: return &df_view_tags_ops;
	case DF_VIEW_TYPE_EXPLORE: return &df_view_explore_ops;
	case DF_VIEW_TYPE_FACES: return &df_view_faces_ops;
	case DF_VIEW_TYPE_OPTIONS: return &df_view_options_ops;
	}
	return NULL;
}

/* ---- Progress helpers ---------------------------------------------------------------------------------------- */

float df_command_progress_alpha(bool active, int64_t total, int64_t now_ms)
{
	if (!active || total != 0)
	{
		return 1.0f;
	}
	if (!df_render_animations_enabled())
	{
		return 0.65f;
	}
	const int64_t period_ms = 1200;
	const double pi = 3.14159265358979323846;
	const double phase = (double)(now_ms % period_ms) / (double)period_ms;
	return 0.45f + 0.35f * (float)((sin(phase * pi * 2.0) + 1.0) / 2.0);
}

bool df_command_progress_needs_animation(bool active, int64_t total)
{
	return active && total == 0 && df_render_animations_enabled();
}

df_status_repaint_result df_status_repaints(bool active, int64_t total, bool debug_overlay)
{
	return (df_status_repaint_result){df_command_progress_needs_animation(active, total), debug_overlay};
}

/* ---- Install check & language -------------------------------------------------------------------------------- */

bool df_is_app_installed(void)
{
	char run_buf[DF_PATH_CAP];
	char data_buf[DF_PATH_CAP];
	dd_string run_path = df_string_empty();
	dd_string data_path = df_string_empty();
	if (sys_folder_path(SYS_FOLDER_EXECUTABLE, dd_slice_of(run_buf, sizeof run_buf), &run_path, NULL) != DD_OK)
	{
		return false;
	}
	if (pf_app_data_folder(dd_slice_of(data_buf, sizeof data_buf), &data_path) != DD_OK)
	{
		return false;
	}
	return df_text_ieq(run_path, data_path);
}

void df_load_setting_language(void)
{
	const dd_string lang = df_cs(df_setting()->language);
	if (lang.len == 0 || df_text_ieq(lang, df_cs("en")))
	{
		return;
	}
	const dd_status st = df_text_set_language(lang, NULL);
	if (st != DD_OK)
	{
		df_log(df_cs("Load language"), dd_status_name(st));
		return;
	}
	df_register_file_group_spellings();
}

typedef struct df_language_request
{
	uint64_t generation;
	dd_string code;
	df_po_load_result catalog;
	dd_status status;
} df_language_request;

static void language_error(dd_status st)
{
	df_log(df_cs("Select language"), dd_status_name(st));
	(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_LANGUAGE), dd_status_name(st), NULL, NULL);
}

static void apply_language(dd_string code, df_po_entry_view entries)
{
	const dd_status st = df_text_load_lang(code, entries, NULL);
	if (st != DD_OK)
	{
		language_error(st);
		return;
	}
	df_settings* s = df_setting();
	df_text_copy(dd_slice_of(s->language, sizeof s->language), code);
	df_register_file_group_spellings();
	df_location_cache_set_display_language(&state.locations, code);
	df_view_state* vs = df_view_state_instance();
	df_view_state_display_language_changed(vs);
	df_frame_view_changed(vs->view_mode);
	df_frame_invalidate_view(DF_VIEW_INVALID_VISUAL_OPTIONS | DF_VIEW_INVALID_SIDEBAR);
}

static void release_language(void* block)
{
	df_language_request* request = block;
	if (request->status == DD_OK)
	{
		df_po_load_result_free(&request->catalog);
	}
	dd_free(df_alloc(), request, sizeof *request);
}

static void language_ready(void* block)
{
	df_language_request* request = block;
	if (!df_app_is_closing() && request->generation == state.language_request)
	{
		if (request->status == DD_OK)
		{
			const df_array* entries = &request->catalog.entries;
			apply_language(request->code, (df_po_entry_view){(const df_po_entry*)entries->p, entries->count});
		}
		else
		{
			language_error(request->status);
		}
	}
	release_language(request);
}

static void read_language(void* block)
{
	df_language_request* request = block;
	request->status = df_text_read_catalog(request->code, &request->catalog, NULL);
	const dd_status st = df_ui_post_owned(language_ready, request, release_language);
	if (st != DD_OK && !df_app_is_closing())
	{
		df_log(df_cs("Language result"), dd_status_name(st));
	}
}

void df_frame_select_language(dd_string lang_code)
{
	++state.language_request;
	const dd_string code = lang_code.len != 0 ? lang_code : df_cs("en");
	if (df_text_ieq(code, df_text_language()) && df_text_ieq(code, df_cs(df_setting()->language)))
	{
		return;
	}
	if (df_text_ieq(code, df_cs("en")))
	{
		apply_language(df_cs("en"), (df_po_entry_view){0});
		return;
	}
	df_language_request* request = dd_alloc(df_alloc(), sizeof *request);
	if (request == NULL)
	{
		language_error(DD_NO_MEMORY);
		return;
	}
	*request = (df_language_request){.generation = state.language_request,
	                                 .code = df_intern(code),
	                                 .status = DD_CANCELLED};
	const dd_status st = df_async_post_owned(DF_QUEUE_WORK, read_language, request, release_language);
	if (st != DD_OK && !df_app_is_closing())
	{
		language_error(st);
	}
}

/* ---- Crash guard & safe start -------------------------------------------------------------------------------- */

static void apply_gpu_crash_guard(void)
{
	sys_settings* store = pf_settings();
	if (store == NULL)
	{
		return;
	}
	const bool decode_crashed = sys_guard_read(store, SYS_GUARD_HW_VIDEO_DECODE);
	if (!decode_crashed)
	{
		return;
	}
	if (df_setting()->use_d3d11va)
	{
		df_setting()->use_d3d11va = false;
		df_log(
			df_cs("apply_gpu_crash_guard"),
			df_cs(
				"Previous run crashed during hardware video decode - disabling HW video decode (GPU rendering kept)"));
	}
	df_settings_write();
	sys_guard_set(store, SYS_GUARD_HW_VIDEO_DECODE, false);
	sys_guard_set(store, SYS_GUARD_GPU_RENDER, false);
}

static void mark_startup_settled(void)
{
	if (state.startup_settled || !df_frame_is_open())
	{
		return;
	}
	pf_window_info info;
	memset(&info, 0, sizeof info);
	if (pf_window_get(DF_WINDOW_MAIN, &info) != DD_OK || (!info.visible && (info.flags & PF_WINDOW_OFFSCREEN) == 0))
	{
		return;
	}

	state.startup_settled = true;
	sys_settings* store = pf_settings();
	if (store != NULL)
	{
		sys_settings_set_u32(store, df_cs(""), df_cs("unsettled_starts"), 0);
	}

	if (state.safe_start)
	{
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_SAFE_START_TITLE), df_tt(DF_T_SAFE_START_MESSAGE), NULL,
		                        NULL);
	}
}

/* ---- Run settings -------------------------------------------------------------------------------------------- */

void df_frame_apply_run_settings(void)
{
	df_settings* s = df_setting();
	const df_command_line* cl = df_command_line_get();

	if (!df_store_build() && !df_run_reports_to_diffractor())
	{
		if (!df_package_updates())
		{
			s->check_for_updates = false;
		}
		s->send_crash_dumps = false;
	}

	if (cl->agent.session || cl->agent.tool.len > 0)
	{
		ui_agent_options opts;
		ui_agent_command_line_options(&cl->agent, &opts);
		if (opts.presence != UI_AGENT_PRESENCE_VISIBLE)
		{
			s->media_volume = 0;
		}
	}

	if (cl->collection_folder[0] != '\0')
	{
		memset(&s->collection, 0, sizeof s->collection);
		const dd_string col = df_cs(cl->collection_folder);
		df_path_copy(dd_slice_of(s->collection.more_folders, sizeof s->collection.more_folders), col);

		df_command_line* mutable_cl = df_command_line_get();
		if (mutable_cl->folder_path[0] == '\0')
		{
			df_path_copy(dd_slice_of(mutable_cl->folder_path, sizeof mutable_cl->folder_path), col);
		}

		df_view_state* vs = df_view_state_instance();
		df_recent_state_init(&vs->recent_folders);
		df_recent_state_add(&vs->recent_folders, col);
		df_recent_state_init(&vs->recent_searches);
		df_recent_state_add(&vs->recent_searches, col);
	}
}

/* ---- Window placement & options load/save -------------------------------------------------------------------- */

static void read_window_placement(const sys_settings* store, pf_placement* out)
{
	memset(out, 0, sizeof *out);
	if (store == NULL)
	{
		return;
	}
	int32_t left = 0;
	int32_t top = 0;
	int32_t right = 0;
	int32_t bottom = 0;
	bool maximised = false;
	if (sys_settings_get_i32(store, df_cs(""), df_cs("window_left"), &left) &&
	    sys_settings_get_i32(store, df_cs(""), df_cs("window_top"), &top) &&
	    sys_settings_get_i32(store, df_cs(""), df_cs("window_right"), &right) &&
	    sys_settings_get_i32(store, df_cs(""), df_cs("window_bottom"), &bottom) && right > left && bottom > top)
	{
		(void)sys_settings_get_bool(store, df_cs(""), df_cs("window_maximised"), &maximised);
		out->bounds = (ld_rect){left, top, right, bottom};
		out->maximised = maximised;
		out->valid = true;
	}
}

static void save_window_placement(sys_settings* store)
{
	if (store == NULL || !df_frame_is_open())
	{
		return;
	}
	pf_window_info info;
	memset(&info, 0, sizeof info);
	if (pf_window_get(DF_WINDOW_MAIN, &info) != DD_OK || !info.placement.valid)
	{
		return;
	}
	sys_settings_set_i32(store, df_cs(""), df_cs("window_left"), info.placement.bounds.left);
	sys_settings_set_i32(store, df_cs(""), df_cs("window_top"), info.placement.bounds.top);
	sys_settings_set_i32(store, df_cs(""), df_cs("window_right"), info.placement.bounds.right);
	sys_settings_set_i32(store, df_cs(""), df_cs("window_bottom"), info.placement.bounds.bottom);
	sys_settings_set_bool(store, df_cs(""), df_cs("window_maximised"), info.placement.maximised);
}

static void load_options(const sys_settings* store)
{
	df_view_state* vs = df_view_state_instance();
	if (store == NULL || sys_settings_root_created(store))
	{
		const sys_known_folder defaults[5] = {
			SYS_KNOWN_PICTURES, SYS_KNOWN_VIDEO, SYS_KNOWN_MUSIC, SYS_KNOWN_DESKTOP, SYS_KNOWN_DOWNLOADS,
		};
		char path_buf[DF_PATH_CAP];
		for (size_t i = 0; i < 5; i++)
		{
			dd_string p = df_string_empty();
			if (sys_known_folder_path(defaults[i], dd_slice_of(path_buf, sizeof path_buf), &p, NULL) == DD_OK &&
			    p.len > 0)
			{
				const dd_string interned = df_intern(p);
				df_recent_state_add(&vs->recent_folders, interned);
				df_recent_state_add(&vs->recent_searches, interned);
				if (i == 0)
				{
					df_text_copy(dd_slice_of(state.saved_current_search, sizeof state.saved_current_search), p);
				}
			}
		}
		return;
	}

	df_recent_state_read(&vs->recent_folders, df_cs(""), df_cs("recent_folders"), store);
	df_recent_state_read(&vs->recent_searches, df_cs(""), df_cs("recent_searches"), store);
	df_recent_state_read(&vs->recent_apps, df_cs(""), df_cs("recent_apps"), store);
	df_recent_state_read(&vs->recent_tags, df_cs(""), df_cs("recent_tags"), store);
	df_recent_state_read(&vs->recent_locations, df_cs(""), df_cs("recent_locations"), store);

	uint32_t group_order = (uint32_t)DF_GROUP_BY_FILE_TYPE;
	uint32_t sort_order = (uint32_t)DF_SORT_BY_NAME;
	(void)sys_settings_get_u32(store, df_cs(""), df_cs("group_order"), &group_order);
	(void)sys_settings_get_u32(store, df_cs(""), df_cs("sort_order"), &sort_order);

	uint32_t group_order_ex = group_order;
	uint32_t sort_order_ex = sort_order;
	const bool has_group_ex = sys_settings_get_u32(store, df_cs(""), df_cs("group_order_ex"), &group_order_ex);
	const bool has_sort_ex = sys_settings_get_u32(store, df_cs(""), df_cs("sort_order_ex"), &sort_order_ex);

	state.starting_group_order = df_resolve_stored_group_order(group_order, group_order_ex, has_group_ex);
	state.starting_sort_order = df_resolve_stored_sort_order(sort_order, sort_order_ex, has_sort_ex);

	uint32_t stored_options_version = 0;
	(void)sys_settings_get_u32(store, df_cs(""), df_cs("options_version"), &stored_options_version);
	if (stored_options_version < 1u)
	{
		if (state.starting_group_order == DF_GROUP_BY_DATE_CREATED)
		{
			state.starting_group_order = DF_GROUP_BY_DATE_ORIGINAL;
		}
		if (state.starting_sort_order == DF_SORT_BY_DATE_CREATED)
		{
			state.starting_sort_order = DF_SORT_BY_DATE_ORIGINAL;
		}
	}

	char filter_buf[DF_LINE_CAP];
	dd_string filter_str = df_string_empty();
	if (sys_settings_get_text(store, df_cs(""), df_cs("media_filter"), dd_slice_of(filter_buf, sizeof filter_buf),
	                          &filter_str, NULL) == DD_OK)
	{
		const df_filter parsed = df_media_filter_from_string(filter_str);
		state.starting_media_filter_count = parsed.group_count < DF_FILTER_MAX_GROUPS ? parsed.group_count
		                                                                              : DF_FILTER_MAX_GROUPS;
		for (size_t i = 0; i < state.starting_media_filter_count; i++)
		{
			state.starting_media_filter[i] = parsed.groups[i];
		}
	}

	df_settings_read();

	dd_string search_str = df_string_empty();
	if (sys_settings_get_text(store, df_cs(""), df_cs("search"),
	                          dd_slice_of(state.saved_current_search, sizeof state.saved_current_search), &search_str,
	                          NULL) != DD_OK)
	{
		state.saved_current_search[0] = '\0';
	}
}

static void remember_panel_widths(void)
{
	ui_window* w = df_frame_window();
	if (w != NULL)
	{
		const float edit = ui_window_slot_size(w, DF_SLOT_EDIT_PANEL);
		const float faces = ui_window_slot_size(w, DF_SLOT_TOOLS);
		if (edit > 0.0f)
		{
			df_settings_set_view_splitter(df_setting(), DF_VIEW_TYPE_EDIT, (int32_t)lroundf(edit));
		}
		if (faces > 0.0f)
		{
			df_settings_set_view_splitter(df_setting(), DF_VIEW_TYPE_FACES, (int32_t)lroundf(faces));
		}
	}
	if (w != NULL && state.sidebar_slot_width > 0.0f)
	{
		const float width = ui_window_slot_size(w, DF_SLOT_SIDEBAR);
		if (width > 0.0f && width != state.sidebar_slot_width)
		{
			df_setting()->sidebar.width = (int32_t)lroundf(width);
			state.sidebar_slot_width = width;
		}
	}
}

void df_frame_save_options(bool search_only)
{
	sys_settings* store = df_settings_store();
	if (store == NULL)
	{
		return;
	}
	df_view_state* vs = df_view_state_instance();
	char search_buf[DF_MESSAGE_CAP];
	const dd_string search_text = df_search_text(&vs->search, dd_slice_of(search_buf, sizeof search_buf));
	sys_settings_set_text(store, df_cs(""), df_cs("search"), search_text);
	sys_settings_set_u32(store, df_cs(""), df_cs("group_order"),
	                     (uint32_t)df_group_order_older_builds_understand(vs->group_order));
	sys_settings_set_u32(store, df_cs(""), df_cs("sort_order"),
	                     (uint32_t)df_sort_order_older_builds_understand(vs->sort_order));
	sys_settings_set_u32(store, df_cs(""), df_cs("group_order_ex"), (uint32_t)vs->group_order);
	sys_settings_set_u32(store, df_cs(""), df_cs("sort_order_ex"), (uint32_t)vs->sort_order);
	sys_settings_set_u32(store, df_cs(""), df_cs("options_version"), DF_OPTIONS_VERSION);

	char filter_buf[DF_LINE_CAP];
	const dd_string filter_text = df_media_filter_to_string(&vs->filter, dd_slice_of(filter_buf, sizeof filter_buf));
	sys_settings_set_text(store, df_cs(""), df_cs("media_filter"), filter_text);

	save_window_placement(store);

	if (!search_only)
	{
		remember_panel_widths();
		df_recent_state_write(&vs->recent_folders, df_cs(""), df_cs("recent_folders"), store);
		df_recent_state_write(&vs->recent_searches, df_cs(""), df_cs("recent_searches"), store);
		df_recent_state_write(&vs->recent_apps, df_cs(""), df_cs("recent_apps"), store);
		df_recent_state_write(&vs->recent_tags, df_cs(""), df_cs("recent_tags"), store);
		df_recent_state_write(&vs->recent_locations, df_cs(""), df_cs("recent_locations"), store);
		df_settings_write();

		const df_command_line* cl = df_command_line_get();
		if (state.instance_ready && !cl->agent.session && cl->agent.tool.len == 0)
		{
			if (!df_setting()->reuse_existing_window)
			{
				sys_instance_receiver_stop(&state.instance_receiver);
			}
			else if (!state.instance_receiver.started)
			{
				(void)reuse_running_instance(false);
			}
		}
	}
}

/* ---- Single-instance forwarding ------------------------------------------------------------------------------ */

/* Whether a second launch's file opens here. */
enum
{
	DF_INSTANCE_STARTING = 0, /* kept until the window is up, which then opens it */
	DF_INSTANCE_TAKES_FILES = 1,
	DF_INSTANCE_BUSY = 2, /* a dialog, unsaved change or job in progress declines it, as does closing */
};

static bool view_gives_way(void)
{
	df_view_state* vs = df_view_state_instance();
	const df_view_ops* ops = df_frame_view_ops(state.active_view);
	if (ops != NULL && ops->progress != NULL)
	{
		const df_view_progress p = ops->progress(vs);
		if (p.shown)
		{
			return false;
		}
	}
	if (state.active_view == DF_VIEW_TYPE_EDIT && df_frame_edit_has_changes())
	{
		return false;
	}
	if (state.active_view == DF_VIEW_TYPE_MOVIE &&
	    (df_movie_view_has_unsaved_changes() || df_movie_view_project_io_active()))
	{
		return false;
	}
	if (state.active_view == DF_VIEW_TYPE_OPTIONS && df_view_options_has_changes())
	{
		return false;
	}
	return true;
}

static void open_pending_instance_file_task(dd_view_u8 payload)
{
	(void)payload;
	sys_atomic_store_u32(&state.instance_open_queued, 0u);
	if (!state.instance_ready || df_app_is_closing())
	{
		return;
	}

	char file_buf[DF_PATH_CAP];
	sys_mutex_lock_exclusive(&state.instance_lock);
	const dd_string file = df_path_copy(dd_slice_of(file_buf, sizeof file_buf), df_cs(state.pending_instance_file));
	state.pending_instance_file[0] = '\0';
	sys_mutex_unlock_exclusive(&state.instance_lock);

	if (file.len == 0)
	{
		return;
	}
	if (df_frame_is_open())
	{
		(void)pf_window_command(DF_WINDOW_MAIN, PF_CMD_ACTIVATE);
	}
	if (df_view_state_open_external_file(df_view_state_instance(), file))
	{
		df_frame_focus_view();
	}
}

/* Any thread: the task clears the flag before it reads the file, so a file stored after that read posts again. */
static void open_pending_instance_file(void)
{
	if (sys_atomic_exchange_u32(&state.instance_open_queued, 1u) != 0u)
	{
		return;
	}
	if (df_ui_post(open_pending_instance_file_task, df_bytes_empty()) != DD_OK)
	{
		sys_atomic_store_u32(&state.instance_open_queued, 0u);
	}
}

/* UI thread. The receiver's thread may not read the views, dialogs or settings, so it acts on these answers instead. */
static void publish_instance_state(void)
{
	const bool busy = df_dialog_is_open() || !view_gives_way();
	sys_atomic_store_u32(&state.instance_takes_files, busy ? DF_INSTANCE_BUSY : DF_INSTANCE_TAKES_FILES);
	sys_atomic_store_u32(&state.instance_reuse_window, df_setting()->reuse_existing_window ? 1u : 0u);
}

/* The receiver's thread. */
static bool accept_instance_files(void* ctx, dd_view_string args)
{
	(void)ctx;
	if (sys_atomic_load_u32(&state.instance_reuse_window) == 0u || args.len == 0 || df_app_is_closing())
	{
		return false;
	}
	if (sys_atomic_load_u32(&state.instance_takes_files) == DF_INSTANCE_BUSY)
	{
		return false;
	}

	const dd_string last = args.p[args.len - 1];
	sys_mutex_lock_exclusive(&state.instance_lock);
	df_path_copy(dd_slice_of(state.pending_instance_file, sizeof state.pending_instance_file), last);
	sys_mutex_unlock_exclusive(&state.instance_lock);

	/* Loaded again after the store: the window may have come up since, after it looked for a pending file. */
	if (sys_atomic_load_u32(&state.instance_takes_files) != DF_INSTANCE_STARTING)
	{
		open_pending_instance_file();
	}
	return true;
}

static dd_string instance_name(dd_slice_u8 out)
{
	char cache_buf[DF_PATH_CAP];
	dd_string cache_folder = df_string_empty();
	if (df_app_cache_folder(dd_slice_of(cache_buf, sizeof cache_buf), &cache_folder) != DD_OK)
	{
		return df_string_empty();
	}
	char lower_buf[DF_PATH_CAP];
	size_t lower_len = 0;
	dd_string lower = cache_folder;
	if (txt_lower_string(cache_folder, dd_slice_of(lower_buf, sizeof lower_buf), &lower_len) == DD_OK)
	{
		lower = dd_string_make((const uint8_t*)lower_buf, lower_len);
	}
	char hash_buf[128];
	const dd_string hash = df_to_sha256(lower, dd_slice_of(hash_buf, sizeof hash_buf));
	const char* cfg = df_debug_build() ? "Debug" : "Release";
	const int n = snprintf((char*)out.p, out.len, "Diffractor.%s.%.*s", cfg, (int)hash.len, (const char*)hash.p);
	if (n <= 0 || (size_t)n >= out.len)
	{
		return df_string_empty();
	}
	return dd_string_make(out.p, (size_t)n);
}

static bool reuse_running_instance(bool forward_file)
{
	if (!df_setting()->reuse_existing_window)
	{
		return false;
	}

	char name_buf[SYS_INSTANCE_NAME_MAX + 1];
	const dd_string name = instance_name(dd_slice_of(name_buf, sizeof name_buf));
	if (name.len == 0)
	{
		return false;
	}

	const df_command_line* cl = df_command_line_get();
	const bool forward = forward_file && df_command_line_can_forward_file(cl);
	sys_atomic_store_u32(&state.instance_reuse_window, 1u);

	for (int attempt = 0; attempt < 2; attempt++)
	{
		dd_error err = {0};
		const dd_status st = sys_instance_receive(name, accept_instance_files, NULL, df_alloc_process(),
		                                          &state.instance_receiver, &err);
		state.instance_claim_retry = (st == DD_EXISTS);
		if (st == DD_OK)
		{
			return false;
		}
		if (st != DD_EXISTS)
		{
			df_log(df_cs("reuse_running_instance"), df_cs(err.text));
			return false;
		}
		if (!forward)
		{
			return false;
		}

		const dd_string file_arg = df_cs(cl->selection);
		const dd_view_string files = {&file_arg, 1};
		uint8_t scratch_buf[2048];
		dd_arena scratch;
		dd_arena_init(&scratch, dd_slice_u8_make(scratch_buf, sizeof scratch_buf));
		const sys_instance_reply reply = sys_instance_send(name, files, 5000, &scratch, &err);
		if (reply == SYS_INSTANCE_ACCEPTED)
		{
			df_log(df_cs("reuse_running_instance"), df_cs("File accepted by the running instance"));
			return true;
		}
		char msg[256];
		snprintf(msg, sizeof msg, "Opening a separate window: instance request %d ", (int)reply);
		df_log(df_cs("reuse_running_instance"), df_text_append(dd_slice_of(msg, sizeof msg), df_cs(err.text)));
		if (reply != SYS_INSTANCE_NOT_RUNNING)
		{
			break;
		}
	}
	return false;
}

/* ---- More-folders parsing ------------------------------------------------------------------------------------ */

static bool is_exclude_line(dd_string line)
{
	return line.len > 0 && line.p[0] == '-';
}

static bool is_path_line(dd_string line)
{
	if (line.len >= 2 && line.p[1] == ':')
	{
		return true;
	}
	for (size_t i = 0; i < line.len; i++)
	{
		if (line.p[i] == '/' || line.p[i] == '\\')
		{
			return true;
		}
	}
	return false;
}

static bool is_server_line(dd_string line)
{
	return line.len >= 2 && line.p[0] == '\\' && line.p[1] == '\\';
}

static void add_unique_interned(df_array* arr, dd_string s)
{
	const dd_string interned = df_intern(s);
	for (size_t i = 0; i < arr->count; i++)
	{
		const dd_string* existing = (const dd_string*)df_array_at(arr, i);
		if (df_text_ieq(*existing, interned))
		{
			return;
		}
	}
	dd_string* slot = (dd_string*)df_array_push(arr);
	if (slot != NULL)
	{
		*slot = interned;
	}
}

void df_parse_more_folders_with_drives(df_index_roots* result, dd_string more_folders, const df_array* drives)
{
	dd_string parts[128];
	size_t part_count = 0;
	dd_slice_string slice = {parts, 128};
	(void)df_split_collection_folders(more_folders, slice, &part_count);

	df_array drive_label_includes;
	df_array_init(&drive_label_includes, sizeof(dd_string));

	for (size_t i = 0; i < part_count; i++)
	{
		dd_string line = txt_str_trim(parts[i]);
		if (line.len == 0)
		{
			continue;
		}
		if (is_exclude_line(line))
		{
			while (line.len > 0 && (txt_str_is_white_space(line.p[0]) || line.p[0] == '-'))
			{
				line.p++;
				line.len--;
			}
			const dd_string exclude = txt_str_trim(line);
			if (is_path_line(exclude))
			{
				add_unique_interned(&result->excludes, exclude);
			}
			else
			{
				add_unique_interned(&result->exclude_wildcards, exclude);
			}
		}
		else
		{
			sys_path_state ps = {0};
			if (sys_path_state_get(line, &ps, NULL) == DD_OK && ps.presence == SYS_PRESENCE_FOUND)
			{
				add_unique_interned(&result->folders, line);
			}
			else
			{
				add_unique_interned(&drive_label_includes, line);
			}
		}
	}

	df_array resolved_labels;
	df_array_init(&resolved_labels, sizeof(dd_string));

	if (drives != NULL)
	{
		for (size_t i = 0; i < drives->count; i++)
		{
			const df_drive_label* v = (const df_drive_label*)df_array_at(drives, i);
			const dd_string vol_name = v->label;
			for (size_t j = 0; j < drive_label_includes.count; j++)
			{
				const dd_string* wanted = (const dd_string*)df_array_at(&drive_label_includes, j);
				if (df_text_ieq(vol_name, *wanted))
				{
					add_unique_interned(&result->folders, v->path);
					add_unique_interned(&resolved_labels, vol_name);
				}
			}
		}
	}

	for (size_t i = 0; i < drive_label_includes.count; i++)
	{
		const dd_string* label = (const dd_string*)df_array_at(&drive_label_includes, i);
		bool was_resolved = false;
		for (size_t j = 0; j < resolved_labels.count; j++)
		{
			const dd_string* r = (const dd_string*)df_array_at(&resolved_labels, j);
			if (df_text_ieq(*r, *label))
			{
				was_resolved = true;
				break;
			}
		}
		if (!was_resolved && is_server_line(*label))
		{
			add_unique_interned(&result->folders, *label);
		}
	}

	for (size_t i = 0; i < result->excludes.count; i++)
	{
		const dd_string* ex = (const dd_string*)df_array_at(&result->excludes, i);
		for (size_t j = result->folders.count; j > 0; j--)
		{
			const dd_string* f = (const dd_string*)df_array_at(&result->folders, j - 1);
			if (df_text_ieq(*f, *ex))
			{
				df_array_remove(&result->folders, j - 1);
			}
		}
	}

	df_array_free(&resolved_labels);
	df_array_free(&drive_label_includes);
}

void df_parse_more_folders(df_index_roots* result, dd_string more_folders)
{
	df_array drives;
	df_array_init(&drives, sizeof(df_drive_label));
	(void)df_labelled_drives(&drives);
	df_parse_more_folders_with_drives(result, more_folders, &drives);
	df_array_free(&drives);
}

/* ---- Update check & location --------------------------------------------------------------------------------- */

typedef struct df_update_apply_payload
{
	df_gps gps;
	char version[DF_SHORT_TEXT_CAP];
	char test_version[DF_SHORT_TEXT_CAP];
} df_update_apply_payload;

static void apply_updates_release(void* block)
{
	df_update_apply_payload* p = (df_update_apply_payload*)block;
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, p, sizeof *p);
}

static void apply_updates_task(void* block)
{
	df_update_apply_payload* p = (df_update_apply_payload*)block;

	df_settings* s = df_setting();
	if (df_gps_is_valid(p->gps)) s->default_location = p->gps;
	df_text_copy(dd_slice_of(s->available_version, sizeof s->available_version), df_cs(p->version));
	df_text_copy(dd_slice_of(s->available_test_version, sizeof s->available_test_version), df_cs(p->test_version));
	s->first_run_ever = false;

	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT);
	df_frame_save_options(true);

	apply_updates_release(p);
}

static df_gps parse_coordinates(dd_string text, df_gps def_coords)
{
	dd_string parts[4];
	size_t count = 0;
	dd_slice_string slice = {parts, 4};
	(void)txt_str_split(text, true, txt_str_is_white_space, slice, &count);
	if (count == 2)
	{
		double lat = 0.0;
		double lon = 0.0;
		if (txt_number_parse_double(parts[0], &lat) && txt_number_parse_double(parts[1], &lon))
		{
			return df_gps_make(lat, lon);
		}
	}
	return def_coords;
}

static void send_crash_reports_task(dd_view_u8 payload)
{
	(void)payload;
	(void)df_send_collected_crash_reports();
}

static void update_check_web_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(bool) || !df_network_allowed()) return;
	bool first_run;
	memcpy(&first_run, payload.p, sizeof first_run);
	const dd_string ver = df_app_version_text();
	const dd_string bld = df_app_build_text();
	const dd_string os_desc = pf_system_description();

	char url_buf[1024];
	const int n = snprintf(url_buf, sizeof url_buf, "https://diffractor.com/ver?v=%.*s&b=%.*s&f=%s&os=%.*s",
	                       (int)ver.len, (const char*)ver.p, (int)bld.len, (const char*)bld.p, first_run ? "1" : "0",
	                       (int)os_desc.len, (const char*)os_desc.p);
	if (n <= 0 || (size_t)n >= sizeof url_buf)
	{
		return;
	}

	const dd_allocator* alloc = df_alloc();
	uint8_t scratch_buf[8192];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf), alloc, 8192);
	dd_pack pack = {.alloc = alloc};
	const web_response* resp = NULL;
	const web_request req = {
		.max_response_bytes = 65536,
		.total_timeout_ms = DF_UPDATE_CHECK_TIMEOUT_MS,
		.cancel = df_async_web_cancel(),
	};
	if (web_fetch(df_cs(url_buf), &req, &scratch, &pack, &resp, NULL) != DD_OK || resp == NULL)
	{
		dd_arena_free(&scratch);
		return;
	}

	if (resp->status == 200)
	{
		const dd_view_u8 body_bytes = web_response_body(resp);
		const txt_json* json = NULL;
		dd_pack json_pack = {.alloc = alloc};
		if (txt_json_parse((dd_string){body_bytes.p, body_bytes.len}, &scratch, &json_pack, &json, NULL) == DD_OK &&
		    json != NULL)
		{
			const txt_json_node root = txt_json_root(json);
			const dd_string cur_ver = df_update_version(json);
			df_update_apply_payload* out = cur_ver.len != 0 ? alloc->alloc(alloc->ctx, sizeof *out) : NULL;
			if (out != NULL)
			{
				memset(out, 0, sizeof *out);
				const txt_json_node tst_node = txt_json_find(json, root, df_cs("test_version"));
				const txt_json_node lat_node = txt_json_find(json, root, df_cs("latlon"));
				const dd_string tst_ver = (tst_node != TXT_JSON_NONE &&
				                           txt_json_kind_of(json, tst_node) == TXT_JSON_STRING)
				                              ? txt_json_string(json, tst_node)
				                              : df_string_empty();
				const dd_string latlon = (lat_node != TXT_JSON_NONE &&
				                          txt_json_kind_of(json, lat_node) == TXT_JSON_STRING)
				                             ? txt_json_string(json, lat_node)
				                             : df_string_empty();
				df_text_copy(dd_slice_of(out->version, sizeof out->version), cur_ver);
				df_text_copy(dd_slice_of(out->test_version, sizeof out->test_version), tst_ver);
				out->gps = parse_coordinates(latlon, df_gps_empty());

				/* Refused, the result is released: the next start checks again. */
				(void)df_ui_post_owned(apply_updates_task, out, apply_updates_release);
			}
			if (json_pack.allocated)
			{
				dd_block_free((const dd_block*)json, alloc);
			}
		}
	}

	if (pack.allocated)
	{
		dd_block_free(&resp->block, alloc);
	}
	dd_arena_free(&scratch);
}

static void check_for_updates_and_location(void)
{
	if (!df_store_build())
	{
		const dd_status posted = df_async_post(DF_QUEUE_CRASH_REPORTS, send_crash_reports_task, df_bytes_empty());
		if (posted != DD_OK)
		{
			df_log(df_cs("queue crash reports"), dd_status_name(posted));
		}
	}

	if (df_network_allowed() && !df_package_updates())
	{
		const df_settings* s = df_setting();
		if (s->first_run_today && s->check_for_updates)
		{
			/* Unchecked: refused only while closing; the next start checks. */
			(void)df_async_post(DF_QUEUE_WEB, update_check_web_task, DF_PAYLOAD(s->first_run_ever));
		}
	}
}

/* ---- Startup background work --------------------------------------------------------------------------------- */

typedef struct df_tools_apply_payload
{
	df_file_tools_result tools;
} df_tools_apply_payload;

static void apply_tools_release(void* block)
{
	df_tools_apply_payload* p = (df_tools_apply_payload*)block;
	df_file_tools_result_free(&p->tools);
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, p, sizeof *p);
}

static void apply_tools_task(void* block)
{
	df_tools_apply_payload* p = (df_tools_apply_payload*)block;
	df_apply_tools(&p->tools);
	apply_tools_release(p);
}

static void can_write_movies_task(dd_view_u8 payload)
{
	bool can_write = false;
	if (payload.len == sizeof can_write)
	{
		memcpy(&can_write, payload.p, sizeof can_write);
	}
	state.can_write_movies = can_write;
	state.can_write_movies_known = true;
	if (state.active_view == DF_VIEW_TYPE_MOVIE)
	{
		df_view_movie_ops.refresh(df_view_state_instance());
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
}

/* ---- The database worker ------------------------------------------------------------------------------------- */

/* An index database that cannot be opened ends the session: the user is told why, and the window closes when they
   dismiss it. */
typedef struct df_database_failure
{
	dd_error error;
} df_database_failure;

static void close_after_database_failure(void* ctx, uint32_t button)
{
	(void)ctx;
	(void)button;
	if (pf_window_close(DF_WINDOW_MAIN) != DD_OK)
	{
		df_log(df_cs("database"), df_cs("Could not close the main window"));
	}
}

static void database_failure_release(void* block)
{
	df_database_failure* failure = (df_database_failure*)block;
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, failure, sizeof *failure);
}

static void database_failed_task(void* block)
{
	df_database_failure* failure = (df_database_failure*)block;
	if (!df_app_is_closing())
	{
		const dd_string lead = df_tt(DF_T_ERROR_INDEX_DATABASE_FAILED);
		char text[DF_MESSAGE_CAP];
		snprintf(text, sizeof text, "%.*s\n\n%s", (int)lead.len, (const char*)lead.p, failure->error.text);
		if (df_dialog_message(DF_ICON_ERROR, df_cs("Diffractor"), df_cs(text), close_after_database_failure, NULL) !=
		    DD_OK)
		{
			close_after_database_failure(NULL, DF_DIALOG_OK);
		}
	}
	database_failure_release(failure);
}

static void report_database_failure(const dd_error* err)
{
	df_log(df_cs("database"), df_cs(err->text));

	const dd_allocator* alloc = df_alloc();
	df_database_failure* failure = (df_database_failure*)alloc->alloc(alloc->ctx, sizeof *failure);
	if (failure == NULL)
	{
		return;
	}
	failure->error = *err;
	/* Refused, only while closing, when there is no window left to tell: the failure is released. */
	(void)df_ui_post_owned(database_failed_task, failure, database_failure_release);
}

/* The database worker opens the face book and then the index's cache before it serves its queue, writes what the
   index and face search queued for it after each batch of its tasks, and once it serves no more writes what is
   left and closes both, on the one thread that owns their connections. */
static void database_starting(void)
{
	df_database_serve(&state.db);

	/* The face book first, so the first people and groups made once the index loads are made with it. */
	char data_buf[DF_PATH_CAP];
	dd_string data_folder = df_string_empty();
	if (df_app_data_folder(dd_slice_of(data_buf, sizeof data_buf), &data_folder) == DD_OK && data_folder.len > 0)
	{
		char face_buf[DF_PATH_CAP];
		const dd_string face_path = df_path_combine(data_folder, DF_FACE_DATABASE_FILE_NAME,
		                                            dd_slice_of(face_buf, sizeof face_buf));
		if (face_path.len > 0)
		{
			df_database_open_faces(&state.db, face_path);
		}
	}

	char cache_buf[DF_PATH_CAP];
	dd_string cache_folder = df_string_empty();
	if (df_app_cache_folder(dd_slice_of(cache_buf, sizeof cache_buf), &cache_folder) == DD_OK && cache_folder.len > 0)
	{
		dd_error err = {0};
		if (df_database_open(&state.db, cache_folder, DF_INDEX_DATABASE_NAME, &err) != DD_OK)
		{
			df_database_close(&state.db);
			/* No cached values can arrive, so release the index update that waits for them. */
			df_index_state_cache_load_complete(&state.index);
			report_database_failure(&err);
			return;
		}
	}
	else
	{
		df_index_state_cache_load_complete(&state.index);
	}

	/* The worker serves whether or not the database opened: its tasks carry the continuations that close dialogs,
	   release thumbnail queries and answer web-cache lookups, and it drains the write queue. */
	df_frame_invalidate_view(DF_VIEW_INVALID_REFRESH_ITEMS);
}

/* A pending write wakes the worker with a task of its own, and the writes are made after every batch. */
static void database_after_batch(void)
{
	df_jobs_running_inc();
	df_database_perform_writes(&state.db);
	df_jobs_running_dec();
}

static void database_stopping(void)
{
	df_database_perform_writes(&state.db);
	/* The face book's file too, on the thread that wrote it, before another window may take it over. */
	df_database_destroy(&state.db);
}

static const df_async_database_hooks database_hooks = {
	.starting = database_starting,
	.after_batch = database_after_batch,
	.stopping = database_stopping,
};

static void startup_work_task(dd_view_u8 payload)
{
	(void)payload;
	df_location_cache_set_display_language(&state.locations, df_cs(df_setting()->language));
	/* plain data: the location queue is idle at startup, so this is refused only while closing */
	(void)df_location_cache_post_load_index(&state.locations);
	check_for_updates_and_location();

	const dd_allocator* alloc = df_alloc();
	df_tools_apply_payload* tools_payload = (df_tools_apply_payload*)alloc->alloc(alloc->ctx, sizeof *tools_payload);
	if (tools_payload != NULL)
	{
		df_scan_tools(&tools_payload->tools);
		/* Refused, the scan is released: no tools are applied. */
		(void)df_ui_post_owned(apply_tools_task, tools_payload, apply_tools_release);
	}

	const bool can_write = df_can_write_movies();
	/* plain data: undelivered, movie writing stays unknown and its commands stay off */
	(void)df_ui_post(can_write_movies_task, DF_PAYLOAD(can_write));
}

/* ---- App info ------------------------------------------------------------------------------------------------ */

static uint64_t app_started_ms; /* df_now_ms at the start; 0 before it */

static void add_info(df_array* out, bool brief, const char* key, dd_string value)
{
	df_app_info_pair* p = (df_app_info_pair*)df_array_push(out);
	if (p != NULL)
	{
		p->key = df_cs(key);
		p->brief = brief;
		df_text_copy(dd_slice_of((uint8_t*)p->value, sizeof p->value), value);
	}
}

static void add_info_format(df_array* out, bool brief, const char* key, const char* fmt, const df_fmt_arg* args,
                            size_t count)
{
	char text[256];
	add_info(out, brief, key,
	         df_format(df_cs(fmt), (df_fmt_args){args, count}, dd_slice_of((uint8_t*)text, sizeof text)));
}

static df_fmt_arg info_bytes(int64_t bytes)
{
	return df_arg_size(bytes > 0 ? (uint64_t)bytes : 0);
}

static dd_string info_yes_no(bool value)
{
	return value ? df_cs("Yes") : df_cs("No");
}

dd_status df_frame_calc_app_info(df_index_state* index, bool include_state, df_array* out_pairs)
{
	LD_CHECK(index != NULL && out_pairs != NULL);
	const df_index_statistic* stats = &index->stats;
	char text[256];
	const dd_slice_u8 out = dd_slice_of((uint8_t*)text, sizeof text);

	add_info(out_pairs, true, "Version:", df_format_version(true, out));
	if (out_pairs->count == 0)
	{
		return DD_NO_MEMORY;
	}
	if (app_started_ms != 0)
	{
		add_info(out_pairs, true,
		         "Running for:", df_format_duration((int32_t)((df_now_ms() - app_started_ms) / 1000u), out));
	}

	sys_memory_usage mem;
	memset(&mem, 0, sizeof mem);
	const bool measured = sys_memory_usage_now(&mem);
	if (measured)
	{
		const df_fmt_arg used = info_bytes((int64_t)mem.private_working_set);
		add_info_format(out_pairs, true, "Memory:", "{}", &used, 1);
	}
	const dd_string gpu = pf_gpu_description();
	add_info(out_pairs, true, "Graphics:", gpu.len > 0 ? gpu : df_cs("Software drawing"));
	const df_fmt_arg items[] = {df_arg_count(stats->index_item_count), df_arg_count(stats->index_folder_count)};
	add_info_format(out_pairs, true, "Indexed:", "{} items in {} folders", items, 2);
	if (include_state)
	{
		const df_fmt_arg jobs = df_arg_count(df_jobs_running_read());
		add_info_format(out_pairs, true, "Jobs running:", "{}", &jobs, 1);
	}

	const dd_string system = pf_system_description();
	snprintf(text, sizeof text, "%.*s %s %s", (int)system.len, (const char*)system.p,
	         sizeof(void*) == 8 ? "64-bit" : "32-bit", df_debug_build() ? "debug" : "release");
	add_info(out_pairs, false, "System:", df_cs(text));
	const df_fmt_arg cores = df_arg_count(sys_cpu_count());
	add_info_format(out_pairs, false, "Processor:", "{} cores", &cores, 1);
	if (measured)
	{
		const df_fmt_arg commit = info_bytes((int64_t)mem.commit);
		add_info_format(out_pairs, false, "Memory reserved:", "{}", &commit, 1);
		const df_fmt_arg shared = info_bytes((int64_t)mem.shared_working_set);
		add_info_format(out_pairs, false, "Memory shared:", "{}", &shared, 1);
		const df_fmt_arg peak = info_bytes((int64_t)mem.peak_working_set);
		add_info_format(out_pairs, false, "Peak memory:", "{}", &peak, 1);
	}

	const df_fmt_arg duplicates[] = {df_arg_count(stats->indexed_dup_folder_count),
	                                 df_arg_count(stats->indexed_max_compare_count)};
	add_info_format(out_pairs, false, "Duplicates:", "{} groups, at most {} compared together", duplicates, 2);
	const df_fmt_arg checksums = df_arg_count(stats->indexed_crc_count);
	add_info_format(out_pairs, false, "File checksums:", "{}", &checksums, 1);
	const df_fmt_arg looks[] = {df_arg_count(stats->indexed_phash_count),
	                            df_arg_count(stats->indexed_phash_declined_count),
	                            df_arg_count(stats->indexed_phash_uninvited_count)};
	add_info_format(out_pairs, false, "Picture hashes:", "{} usable, {} declined, {} not needed", looks, 3);

	df_index_database_stats database_stats;
	df_index_state_get_database_stats(index, &database_stats);
	const df_fmt_arg database = df_arg_size(database_stats.size);
	add_info_format(out_pairs, false, "Database:", "{}", &database, 1);
	const df_fmt_arg load = df_arg_count(stats->index_load_ms);
	add_info_format(out_pairs, false, "Index loaded in:", "{} ms", &load, 1);

	if (include_state)
	{
		add_info(out_pairs, false, "Indexing:", info_yes_no(sys_atomic_load_u32(&index->indexing) != 0));
		add_info(out_pairs, false, "Searching:", info_yes_no(sys_atomic_load_u32(&index->searching) != 0));
		add_info(out_pairs, false, "Closing:", info_yes_no(df_app_is_closing()));
	}
	return DD_OK;
}

/* ---- Selector strip & view switching ------------------------------------------------------------------------- */

static df_selector_strip_kind selector_strip_for_view(df_view_type m)
{
	switch (m)
	{
	case DF_VIEW_TYPE_EDIT: return DF_SELECTOR_STRIP_EDIT;
	case DF_VIEW_TYPE_LOCATE:
		return df_locate_view_reviews_nearby() ? DF_SELECTOR_STRIP_NONE : DF_SELECTOR_STRIP_METADATA;
	case DF_VIEW_TYPE_TAGS: return df_tag_review_is_open() ? DF_SELECTOR_STRIP_NONE : DF_SELECTOR_STRIP_METADATA;
	case DF_VIEW_TYPE_BATCH:
		return df_batch_mode() == DF_BATCH_MODE_METADATA ? DF_SELECTOR_STRIP_METADATA : DF_SELECTOR_STRIP_NONE;
	case DF_VIEW_TYPE_NONE:
	case DF_VIEW_TYPE_ITEMS:
	case DF_VIEW_TYPE_MEDIA:
	case DF_VIEW_TYPE_MOVIE:
	case DF_VIEW_TYPE_RENAME:
	case DF_VIEW_TYPE_IMPORT:
	case DF_VIEW_TYPE_SYNC:
	case DF_VIEW_TYPE_EXPLORE:
	case DF_VIEW_TYPE_FACES:
	case DF_VIEW_TYPE_OPTIONS: return DF_SELECTOR_STRIP_NONE;
	}
	return DF_SELECTOR_STRIP_NONE;
}

void df_frame_reset_selector_selection_anchor(void)
{
	df_view_selector_reset_selection_anchor();
}

void df_frame_select_from_selector(uint64_t item_key, uint16_t mods)
{
	if (item_key == 0)
	{
		return;
	}
	df_view_state* vs = df_view_state_instance();
	const df_item* item = df_listing_find(&vs->listing, item_key);
	if (item == NULL)
	{
		return;
	}

	const bool shift = (mods & UI_MOD_SHIFT) != 0;
	const bool primary = (mods & UI_MOD_CTRL) != 0;

	switch (selector_strip_for_view(vs->view_mode))
	{
	case DF_SELECTOR_STRIP_EDIT:
		if (df_can_edit_in_edit_view(item))
		{
			df_edit_view_select_item(item);
		}
		break;
	case DF_SELECTOR_STRIP_METADATA:
		if (!df_can_edit_metadata_of(item))
		{
			break;
		}
		if (shift)
		{
			df_item_set range;
			df_item_set_init(&range);
			if (df_view_selector_selection_range(item_key, &range) == DD_OK)
			{
				df_view_state_select_items(vs, &range, primary ? DF_SELECT_ADD : DF_SELECT_REPLACE);
			}
			df_item_set_free(&range);
		}
		else
		{
			df_view_selector_set_selection_anchor(item_key);
			if (primary && (item->ui_state & UI_ITEM_SELECTED) != 0)
			{
				df_view_state_unselect_item(vs, item_key);
			}
			else
			{
				df_view_state_select_item(vs, item_key, primary, false, false);
			}
		}
		break;
	case DF_SELECTOR_STRIP_NONE: break;
	}
}

static bool selector_filter_edit(void* ctx, const df_item* item)
{
	(void)ctx;
	return df_can_edit_in_edit_view(item);
}

static bool selector_filter_locate(void* ctx, const df_item* item)
{
	(void)ctx;
	return df_locate_offers(item);
}

static bool selector_filter_metadata(void* ctx, const df_item* item)
{
	(void)ctx;
	return df_can_edit_metadata_of(item);
}

static void frame_update_task_running(const df_view_ops* ops, bool task_running);

/* Shows the bars the frame's view leaves: the title, status bar and Items' sidebar but in full screen or around a
   zoomed picture, which fills the window as it did in the C++ app, and the faces' tools with Faces. */
static void frame_show_bars_on(ui_window* w, const df_view_state* vs)
{
	const bool picture_view = state.active_view == DF_VIEW_TYPE_ITEMS || state.active_view == DF_VIEW_TYPE_MEDIA;
	const bool zoomed = picture_view && df_display_state_is_zoom_mode(vs->display);
	const bool comparing = state.active_view == DF_VIEW_TYPE_ITEMS && vs->display != NULL && vs->display->comparing;
	const bool bars = !vs->is_full_screen && !zoomed && !comparing;
	const bool returned = bars && !state.show_bars;
	state.show_bars = bars;
	ui_window_show_slot(w, DF_SLOT_TITLE, bars);
	ui_window_show_slot(w, DF_SLOT_STATUS, bars);
	ui_window_show_slot(w, DF_SLOT_SIDEBAR,
	                    bars && state.active_view == DF_VIEW_TYPE_ITEMS && df_setting()->show_sidebar);
	ui_window_show_slot(w, DF_SLOT_TOOLS, !vs->is_full_screen && state.active_view == DF_VIEW_TYPE_FACES);
	if (returned)
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS);
	}
}

void df_frame_update_bars(void)
{
	ui_window* w = df_frame_window();
	if (w != NULL)
	{
		frame_show_bars_on(w, df_view_state_instance());
	}
}

static dd_status frame_show_edit_panel_on(ui_window* w, df_view_state* vs, bool shown)
{
	const dd_status status = ui_window_set_view(w, DF_SLOT_EDIT_PANEL, shown ? df_edit_panel_view() : NULL,
	                                            shown ? df_view_edit_ops.fn : NULL, vs);
	ui_window_show_slot(w, DF_SLOT_EDIT_PANEL, shown && status == DD_OK);
	return status;
}

void df_frame_view_changed(df_view_type view)
{
	/* Without a window - a test's view state, or before the window opens - the frame shows nothing: the view to show
	   is remembered, and its view is set up when the window opens, as the C++ frame's null strategy did nothing. */
	if (!df_frame_is_open())
	{
		state.active_view = view;
		return;
	}
	state.enter_spent = pf_key_down(UI_KEY_ENTER);

	df_view_state* vs = df_view_state_instance();

	LD_CHECK(view != DF_VIEW_TYPE_MEDIA || vs->is_full_screen);

	if (view == DF_VIEW_TYPE_LOCATE && df_setting()->locate_only_without_location && !df_locate_view_reviews_nearby())
	{
		bool has_gps = false;
		for (size_t i = 0; !has_gps && i < vs->selected.items.count; i++)
		{
			const df_item* sel = (const df_item*)df_array_at(&vs->selected.items, i);
			if (df_item_has_gps(sel))
			{
				has_gps = true;
			}
		}
		if (has_gps)
		{
			df_setting()->locate_only_without_location = false;
			df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE);
		}
	}

	ui_window* w = df_frame_window();
	const df_selector_strip_kind strip_kind = selector_strip_for_view(view);
	if (w != NULL)
	{
		ui_window_show_slot(w, DF_SLOT_STRIP, strip_kind != DF_SELECTOR_STRIP_NONE);
	}

	switch (strip_kind)
	{
	case DF_SELECTOR_STRIP_EDIT:
		df_view_selector_set_filter(selector_filter_edit, NULL);
		df_view_selector_activate((ld_size){0, 0});
		break;
	case DF_SELECTOR_STRIP_METADATA:
		df_view_selector_set_filter(view == DF_VIEW_TYPE_LOCATE ? selector_filter_locate : selector_filter_metadata,
		                            NULL);
		df_view_selector_activate((ld_size){0, 0});
		break;
	case DF_SELECTOR_STRIP_NONE:
		df_view_selector_deactivate();
		df_view_selector_set_filter(NULL, NULL);
		break;
	}

	const df_view_ops* new_ops = df_frame_view_ops(view);
	const df_view_ops* old_ops = df_frame_view_ops(state.active_view);

	if (new_ops != NULL && (w == NULL || ui_window_view(w, DF_SLOT_CLIENT) != new_ops->view()))
	{
		if (old_ops != NULL && old_ops->deactivate != NULL)
		{
			old_ops->deactivate(vs);
		}
		state.active_view = view;
		if (w != NULL)
		{
			if (view == DF_VIEW_TYPE_FACES)
			{
				(void)ui_window_set_view(w, DF_SLOT_TOOLS, df_view_faces_panel_view(), df_view_faces_panel_fn, vs);
			}
			if (view == DF_VIEW_TYPE_EDIT || (old_ops != NULL && old_ops->type == DF_VIEW_TYPE_EDIT))
			{
				const dd_status status = frame_show_edit_panel_on(w, vs, view == DF_VIEW_TYPE_EDIT);
				if (status != DD_OK)
				{
					df_log(df_cs("Edit controls"), dd_status_name(status));
				}
			}
			frame_show_bars_on(w, vs);
			(void)ui_window_set_view(w, DF_SLOT_CLIENT, new_ops->view(), new_ops->fn, vs);
		}
		if (new_ops->activate != NULL)
		{
			ld_size extent = {0, 0};
			if (w != NULL)
			{
				const ld_rectf b = new_ops->view()->bounds;
				extent.width = (int32_t)b.width;
				extent.height = (int32_t)b.height;
			}
			new_ops->activate(vs, extent);
		}
		frame_update_task_running(new_ops, new_ops->progress != NULL && new_ops->progress(vs).shown);
		df_frame_free_graphics_resources(true, true);
		df_frame_focus_view();

		df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT |
		                         DF_VIEW_INVALID_GROUP_LAYOUT | DF_VIEW_INVALID_COMMAND_STATE |
		                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_TOOLTIP | DF_VIEW_INVALID_CONTROLLER |
		                         DF_VIEW_INVALID_ADDRESS);
	}
	else if (new_ops != NULL)
	{
		state.active_view = view;
	}
}

void df_frame_toggle_full_screen(void)
{
	/* Without a window - a test's view state - the frame is the C++ tests' null strategy: it counts the toggle. */
	if (!df_frame_is_open())
	{
		state.full_screen_toggles += 1;
		return;
	}

	df_view_state* vs = df_view_state_instance();
	vs->is_full_screen = !vs->is_full_screen;

	if (vs->is_full_screen)
	{
		if (vs->selected.items.count == 0 && vs->display_items.items.count > 0)
		{
			df_view_state_select_next(vs, true, false, false);
			state.full_screen_auto_selected = vs->focus_key;
		}
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_MEDIA);
	}
	else
	{
		const bool was_media = vs->view_mode == DF_VIEW_TYPE_MEDIA;
		if (state.full_screen_auto_selected != 0)
		{
			if (was_media && vs->selected.items.count == 1)
			{
				const df_item* first = (const df_item*)df_array_at(&vs->selected.items, 0);
				if (first->key == state.full_screen_auto_selected)
				{
					df_view_state_select_nothing(vs);
				}
			}
			state.full_screen_auto_selected = 0;
		}
		if (was_media)
		{
			df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
		}
	}

	ui_window* w = df_frame_window();
	if (w != NULL)
	{
		frame_show_bars_on(w, vs);
		(void)pf_window_command(DF_WINDOW_MAIN, PF_CMD_FULLSCREEN);
	}

	df_frame_focus_view();
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_SCREEN_SAVER |
	                         DF_VIEW_INVALID_COMMAND_STATE);
}

/* ---- Frame operations ---------------------------------------------------------------------------------------- */

void df_frame_focus_view(void)
{
	ui_window* w = df_frame_window();
	if (w == NULL)
	{
		return;
	}
	const df_view_ops* ops = df_frame_view_ops(state.active_view);
	if (ops != NULL && ops->view != NULL)
	{
		/* A view with no control in focus gives the keyboard to its first, which is a button: the list takes it. */
		if (state.active_view == DF_VIEW_TYPE_ITEMS && ops->view()->focus == 0 && df_view_items_focus_list())
		{
			return;
		}
		ui_window_set_focus(w, ops->view());
		if (state.active_view == DF_VIEW_TYPE_MOVIE)
		{
			df_movie_view_focus_timeline();
		}
	}
}

void df_frame_invoke(df_command id)
{
	if (!df_frame_is_open())
	{
		return;
	}
	(void)df_commands_run(id, 0);
}

void df_frame_command_hover(df_command id, ld_rect window_bounds)
{
	if (!df_frame_is_open())
	{
		return;
	}
	if (state.hover_command != id)
	{
		state.hover_command = id;
		state.hover_command_bounds = window_bounds;
		df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP);
	}
}

static void (*g_track_menu_hook)(void* ctx, ui_view* view, ld_pointf at);
static void* g_track_menu_hook_ctx;

void df_frame_set_track_menu_hook_for_test(void (*fn)(void* ctx, ui_view* view, ld_pointf at), void* ctx)
{
	g_track_menu_hook = fn;
	g_track_menu_hook_ctx = ctx;
}

void df_frame_track_menu(ui_view* view, ld_pointf at, df_command_list commands)
{
	if (g_track_menu_hook != NULL)
	{
		g_track_menu_hook(g_track_menu_hook_ctx, view, at);
	}
	if (view == NULL || view->window == NULL)
	{
		return;
	}
	df_frame_complete_pending_events();
	df_commands_set_track_list(commands);
	const dd_status result = ui_menu_show(view, DF_MENU_COMMANDS, 0, 0, at);
	if (result != DD_OK)
	{
		df_log(df_cs("context menu"), dd_status_name(result));
	}
}

void df_frame_set_status(dd_string title, dd_string text)
{
	const bool changed = !dd_string_eq(df_cs(state.status_title), title) ||
	                     !dd_string_eq(df_cs(state.status_text), text);
	if (changed)
	{
		df_text_copy(dd_slice_of(state.status_title, sizeof state.status_title), title);
		df_text_copy(dd_slice_of(state.status_text, sizeof state.status_text), text);
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
	}
}

void df_frame_clear_status(void)
{
	df_frame_set_status(df_string_empty(), df_string_empty());
}

void df_frame_work_progress(const void* source, int64_t done, int64_t total)
{
	df_work_progress_reports_update(&state.work_reports, source, done, total);
	if (!df_frame_is_open())
	{
		return;
	}
	const pf_progress kind = total == 0 ? PF_PROGRESS_INDETERMINATE : PF_PROGRESS_NORMAL;
	const uint64_t d = done > 0 ? (uint64_t)done : 0;
	const uint64_t t = total > 0 ? (uint64_t)total : 0;
	(void)pf_taskbar_progress(DF_WINDOW_MAIN, kind, d, t);
}

void df_frame_work_finished(const void* source)
{
	if (!df_work_progress_reports_finish(&state.work_reports, source))
	{
		return;
	}
	if (!df_frame_is_open())
	{
		return;
	}
	df_work_progress_report latest;
	if (df_work_progress_reports_latest(&state.work_reports, &latest))
	{
		const pf_progress kind = latest.total == 0 ? PF_PROGRESS_INDETERMINATE : PF_PROGRESS_NORMAL;
		const uint64_t d = latest.done > 0 ? (uint64_t)latest.done : 0;
		const uint64_t t = latest.total > 0 ? (uint64_t)latest.total : 0;
		(void)pf_taskbar_progress(DF_WINDOW_MAIN, kind, d, t);
	}
	else
	{
		(void)pf_taskbar_progress(DF_WINDOW_MAIN, PF_PROGRESS_NONE, 0, 0);
	}
}

bool df_frame_can_open_search(const df_search* search)
{
	if (state.test_can_open_search != NULL)
	{
		return state.test_can_open_search(state.test_can_open_search_ctx, search);
	}
	if (!df_frame_is_open())
	{
		return true;
	}
	df_view_state* vs = df_view_state_instance();
	const df_view_ops* ops = df_frame_view_ops(state.active_view);
	if (ops == NULL || ops->can_exit == NULL || ops->can_exit(vs))
	{
		return true;
	}

	const dd_string name = ops->operation_name != NULL ? ops->operation_name(vs) : df_string_empty();
	if (name.len > 0)
	{
		char msg[DF_LINE_CAP];
		const dd_string formatted = df_format1(df_tt(DF_T_SCOPE_BUSY_FMT), name, dd_slice_of(msg, sizeof msg));
		(void)df_dialog_message(DF_ICON_QUESTION, df_tt(DF_T_CANCEL_OPERATION_TITLE), formatted, NULL, NULL);
	}
	return false;
}

typedef struct df_scope_unavail_ctx
{
	df_search path;
	df_search_parent parent;
} df_scope_unavail_ctx;

static void scope_unavail_free(void* block)
{
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, block, sizeof(df_scope_unavail_ctx));
}

static void scope_unavail_dialog_cb(void* ctx_ptr, uint32_t button)
{
	df_scope_unavail_ctx* ctx = (df_scope_unavail_ctx*)ctx_ptr;
	df_view_state* vs = df_view_state_instance();
	if (button == DF_DIALOG_CUSTOM1)
	{
		(void)df_view_state_open(vs, &ctx->path, (dd_view_string){0});
	}
	else if (button == DF_DIALOG_CUSTOM2 && !df_search_is_empty(&ctx->parent.parent))
	{
		const dd_string sel = ctx->parent.selection_file;
		const dd_view_string sels = sel.len > 0 ? (dd_view_string){&sel, 1} : (dd_view_string){0};
		(void)df_view_state_open(vs, &ctx->parent.parent, sels);
	}
	scope_unavail_free(ctx);
}

static dd_string scope_unavail_text(const df_search* search, dd_slice_u8 out)
{
	char path_buf[DF_MESSAGE_CAP];
	const dd_string path_text = df_search_text(search, dd_slice_of(path_buf, sizeof path_buf));
	return df_format1(df_tt(DF_T_SCOPE_UNAVAILABLE_FMT), path_text, out);
}

static void scope_unavail_ui(void* block)
{
	df_scope_unavail_ctx* ctx = (df_scope_unavail_ctx*)block;
	/* On the heap, not in the frame: the dialog copies the text while it is shown, so it is freed after the call. */
	char* msg_buf = (char*)dd_alloc(df_alloc(), DF_MESSAGE_CAP);
	if (msg_buf == NULL)
	{
		scope_unavail_free(ctx);
		return;
	}

	df_dialog_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.title = df_tt(DF_T_SCOPE_UNAVAILABLE_TITLE);
	spec.icon = DF_ICON_ERROR;
	spec.text = scope_unavail_text(&ctx->path, dd_slice_of((uint8_t*)msg_buf, DF_MESSAGE_CAP));
	spec.buttons[0] = DF_DIALOG_CUSTOM1;
	spec.button_text[0] = df_tt(DF_T_SCOPE_UNAVAILABLE_RETRY);
	size_t bi = 1;
	if (!df_search_is_empty(&ctx->parent.parent))
	{
		spec.buttons[bi] = DF_DIALOG_CUSTOM2;
		spec.button_text[bi] = df_tt(DF_T_SCOPE_UNAVAILABLE_PARENT);
		bi++;
	}
	spec.buttons[bi] = DF_DIALOG_CANCEL;
	spec.default_button = DF_DIALOG_CUSTOM1;

	const dd_status shown = df_dialog_show(&spec, scope_unavail_dialog_cb, ctx);
	dd_free(df_alloc(), msg_buf, DF_MESSAGE_CAP);
	if (shown != DD_OK)
	{
		scope_unavail_free(ctx);
	}
}

void df_frame_report_scope_unavailable(const df_search* search)
{
	if (!df_frame_is_open())
	{
		state.unavailable_reports += 1;
		return;
	}
	const dd_allocator* alloc = df_alloc();
	df_scope_unavail_ctx* ctx = (df_scope_unavail_ctx*)alloc->alloc(alloc->ctx, sizeof *ctx);
	if (ctx == NULL)
	{
		return;
	}
	memset(ctx, 0, sizeof *ctx);
	ctx->path = *search;
	ctx->parent = df_find_parent_search(search);

	/* Refused or dropped, the release frees ctx: the report is not shown. */
	(void)df_ui_post_owned(scope_unavail_ui, ctx, scope_unavail_free);
}

static bool is_directory_path(dd_string path)
{
	return df_path_is_folder(path);
}

void df_frame_search_complete(const df_search* search, bool path_changed)
{
	if (!df_frame_is_open())
	{
		return;
	}
	df_view_state* vs = df_view_state_instance();
	if (path_changed)
	{
		df_frame_save_options(true);
		df_frame_invalidate_view(DF_VIEW_INVALID_ADDRESS);

		if (state.folder_watch != NULL)
		{
			sys_watch_close(state.folder_watch, df_alloc());
			state.folder_watch = NULL;
		}

		sys_watch_root roots[16];
		size_t root_count = 0;
		for (size_t i = 0; i < search->selector_count && root_count < 16u; i++)
		{
			const df_item_selector* sel = &search->selectors[i];
			if (is_directory_path(sel->folder))
			{
				roots[root_count].path = sel->folder;
				roots[root_count].subfolders = sel->recursive;
				root_count++;
			}
		}
		if (root_count > 0)
		{
			(void)sys_watch_open((sys_watch_roots){roots, root_count}, df_alloc(), &state.folder_watch, NULL);
		}
	}

	const df_view_ops* ops = df_frame_view_ops(state.active_view);
	if (ops != NULL && ops->items_changed != NULL)
	{
		ops->items_changed(vs, path_changed);
	}
	df_view_selector_items_changed(path_changed);

	df_sidebar_update_current_search(vs);

	df_frame_invalidate_view(DF_VIEW_INVALID_ITEM_SCAN | DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_TOOLTIP |
	                         DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_PRESENCE);

	if (path_changed)
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_FOCUS_ITEM_VISIBLE);
	}
}

void df_frame_item_focus_changed(uint64_t focus_key, uint64_t previous_key)
{
	if (!df_frame_is_open())
	{
		return;
	}
	if (df_view_items_is_visible(previous_key))
	{
		df_view_items_make_visible(focus_key);
	}
	df_view_selector_make_visible(focus_key);
}

void df_frame_make_visible(uint64_t item_key)
{
	if (!df_frame_is_open())
	{
		return;
	}
	df_view_items_make_visible(item_key);
}

void df_frame_forget_view_state(const df_view_state* vs)
{
	df_view_items_forget_model(vs);
	df_view_media_forget_model(vs);
	df_view_faces_forget_model(vs);
	df_sidebar_forget_view_state(vs);
}

void df_frame_display_changed(void)
{
	if (df_app_is_closing() || !df_frame_is_open())
	{
		return;
	}
	df_view_state* vs = df_view_state_instance();
	const df_view_ops* ops = df_frame_view_ops(state.active_view);
	if (ops != NULL && ops->display_changed != NULL)
	{
		ops->display_changed(vs);
	}
	df_view_selector_display_changed();

	if (vs->display != NULL && vs->display->item1_key != 0)
	{
		const df_item* item1 = df_listing_find(&vs->listing, vs->display->item1_key);
		if (item1 != NULL)
		{
			char path_buf[DF_PATH_CAP];
			const dd_string item1_path = df_item_path(item1, dd_slice_of(path_buf, sizeof path_buf));
			df_face_search_prioritize(state.index.faces, item1_path);
		}
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_COMMAND_STATE |
	                         DF_VIEW_INVALID_SCREEN_SAVER | DF_VIEW_INVALID_MEDIA_ELEMENTS |
	                         DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_TOOLTIP);
}

void df_frame_reload(void)
{
	df_view_state* vs = df_view_state_instance();
	const df_view_ops* ops = df_frame_view_ops(state.active_view);
	if (ops != NULL && ops->reload != NULL)
	{
		ops->reload(vs);
	}
	state.has_burner_known = false;
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT | DF_VIEW_INVALID_INDEX |
	                         DF_VIEW_INVALID_REFRESH_ITEMS | DF_VIEW_INVALID_ITEM_SCAN |
	                         DF_VIEW_INVALID_SIDEBAR_DRIVES | DF_VIEW_INVALID_COMMAND_STATE);
}

void df_frame_free_graphics_resources(bool items_only, bool offscreen_only)
{
	if (!df_frame_is_open())
	{
		return;
	}
	df_view_state* vs = df_view_state_instance();
	if (!items_only)
	{
		if (vs->display != NULL)
		{
			if (vs->display->selected_texture1 != NULL)
			{
				df_texture_state_free_graphics_resources(vs->display->selected_texture1, vs->textures);
			}
			if (vs->display->selected_texture2 != NULL)
			{
				df_texture_state_free_graphics_resources(vs->display->selected_texture2, vs->textures);
			}
			/* The collage's textures, which the collage makes again from the pictures when it next paints. */
			df_display_free_collage_textures(vs->display);
		}
		df_common_display_state_clear_retained_textures(&vs->common_display_state);
	}

	/* Offscreen: the store is trimmed to what the tiles show and the display draws. */
	if (offscreen_only)
	{
		df_view_items_trim_offscreen(vs, true);
		return;
	}

	/* The device's textures went with it: every surface is made again where it is next drawn. */
	for (size_t i = 0; i < vs->listing.items.count; i++)
	{
		df_item_clear_cached_surface((df_item*)df_array_at(&vs->listing.items, i), vs->textures);
	}
	if (state.active_view == DF_VIEW_TYPE_ITEMS)
	{
		df_view_items_stage_visible_thumbnails();
	}
}

/* ---- Delete items -------------------------------------------------------------------------------------------- */

typedef struct df_delete_ctx
{
	df_item_set items;
	bool will_recycle;
} df_delete_ctx;

typedef struct df_delete_work_msg
{
	df_delete_ctx* ctx;
	df_array touched;
	df_array all_paths;
	df_detach_file_handles detach;
	uint64_t next_key;
	bool deleted;
	dd_status status;
	dd_error error;
} df_delete_work_msg;

static uint32_t s_delete_pending = 0;

bool df_frame_file_op_pending(void)
{
	return sys_atomic_load_u32(&s_delete_pending) != 0 || df_selection_transfer_pending();
}

static void delete_work_msg_free(df_delete_work_msg* msg)
{
	df_array_free(&msg->all_paths);
	df_array_free(&msg->touched);
	df_item_set_free(&msg->ctx->items);
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, msg->ctx, sizeof *msg->ctx);
	alloc->free(alloc->ctx, msg, sizeof *msg);
}

static void delete_lost_ui(dd_view_u8 payload)
{
	(void)payload;
	df_frame_clear_status();
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT);
}

/* A delete whose finish the UI thread will not run: its files are let go, and the UI thread hears to clear the status
   the delete set. Any thread. */
static void delete_work_release(void* block)
{
	df_delete_work_msg* msg = (df_delete_work_msg*)block;
	df_detach_file_handles_end(&msg->detach);
	(void)df_ui_post(delete_lost_ui, df_bytes_empty());
	delete_work_msg_free(msg);
	(void)sys_atomic_add_u32(&s_delete_pending, UINT32_MAX);
}

static void delete_work_finish_ui(df_delete_work_msg* msg)
{
	df_view_state* vs = df_view_state_instance();
	if (msg->status != DD_OK && msg->status != DD_CANCELLED)
	{
		char err_buf[DF_MESSAGE_CAP];
		snprintf(err_buf, sizeof err_buf, "%.*s\n\n%s", (int)df_tt(DF_T_DELETE_ERROR).len,
		         (const char*)df_tt(DF_T_DELETE_ERROR).p, msg->error.text);
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_DELETE), df_cs(err_buf), NULL, NULL);
	}
	if (msg->deleted && df_view_state_displays_one_of(vs, &msg->ctx->items))
	{
		df_detach_file_handles_keep_display_closed(&msg->detach);
	}
	df_frame_clear_status();
	df_detach_file_handles_end(&msg->detach);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT |
	                         DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT);
	if (msg->deleted)
	{
		df_view_state_remove_items(vs, &msg->ctx->items, msg->next_key);
	}
	df_index_state_queue_validate_changed_folders(vs->item_index, (dd_view_string){(const dd_string*)msg->touched.p,
	                                                                               msg->touched.count});
	delete_work_msg_free(msg);
	(void)sys_atomic_add_u32(&s_delete_pending, UINT32_MAX);
}

static void delete_work_ui(void* block)
{
	delete_work_finish_ui((df_delete_work_msg*)block);
}

static void delete_work_worker(void* block)
{
	df_delete_work_msg* msg = (df_delete_work_msg*)block;
	uint8_t scratch_buf[8192];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make(scratch_buf, sizeof scratch_buf));
	const dd_view_string path_view = {(const dd_string*)msg->all_paths.p, msg->all_paths.count};
	msg->status = pf_shell_delete_items(path_view, msg->ctx->will_recycle, &scratch, &msg->error);
	msg->deleted = (msg->status == DD_OK);
	(void)df_ui_post_owned(delete_work_ui, msg, delete_work_release);
}

static void execute_delete_items(df_delete_ctx* ctx)
{
	const dd_allocator* alloc = df_alloc();
	df_delete_work_msg* msg = (df_delete_work_msg*)alloc->alloc(alloc->ctx, sizeof *msg);
	if (msg == NULL)
	{
		df_item_set_free(&ctx->items);
		alloc->free(alloc->ctx, ctx, sizeof *ctx);
		return;
	}
	memset(msg, 0, sizeof *msg);
	msg->ctx = ctx;

	df_view_state* vs = df_view_state_instance();
	const bool deleting_selection = ctx->items.items.count > 0 && ctx->items.items.count == vs->selected.items.count &&
	                                df_item_set_eq(&ctx->items, &vs->selected);
	if (deleting_selection)
	{
		const df_item* next_item = df_view_state_next_unselected_item(vs);
		msg->next_key = next_item != NULL ? next_item->key : 0;
	}

	df_array_init(&msg->touched, sizeof(dd_string));
	df_array_init(&msg->all_paths, sizeof(dd_string));
	for (size_t i = 0; i < ctx->items.items.count; i++)
	{
		const df_item* item = (const df_item*)df_array_at(&ctx->items.items, i);
		char path_buf[DF_PATH_CAP];
		const dd_string item_path = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));
		dd_string* p = (dd_string*)df_array_push(&msg->all_paths);
		if (p != NULL)
		{
			*p = item_path;
		}
		add_unique_interned(&msg->touched, sys_path_folder(item_path));
	}

	df_detach_file_handles_begin(&msg->detach, vs);
	df_frame_set_status(df_tt(DF_T_PROCESSING_FILES), df_string_empty());
	(void)sys_atomic_add_u32(&s_delete_pending, 1u);

	/* Refused, nothing is deleted: the release lets the files go, and the user hears so. */
	if (df_async_post_owned(DF_QUEUE_WORK, delete_work_worker, msg, delete_work_release) != DD_OK &&
	    !df_app_is_closing())
	{
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_DELETE), df_tt(DF_T_DELETE_ERROR), NULL, NULL);
	}
}

static void delete_dialog_cb(void* ctx_ptr, uint32_t button)
{
	df_delete_ctx* ctx = (df_delete_ctx*)ctx_ptr;
	if (button == DF_DIALOG_OK)
	{
		execute_delete_items(ctx);
		return;
	}
	df_item_set_free(&ctx->items);
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, ctx, sizeof *ctx);
}

void df_frame_delete_items(const df_item_set* items)
{
	if (state.test_delete_hook != NULL)
	{
		state.test_delete_hook(state.test_delete_hook_ctx, items);
		return;
	}
	if (!df_frame_is_open())
	{
		return;
	}
	const dd_string title = df_tt(DF_T_COMMAND_DELETE);
	df_view_state* vs = df_view_state_instance();
	const df_process_result can_process =
		df_view_state_can_process_items_and_mark_errors(vs, items, DF_PROCESS_LOCAL_FILE_OR_FOLDER);

	if (df_process_result_fail(&can_process))
	{
		char err_buf[DF_MESSAGE_CAP];
		const dd_string err_msg = df_process_result_to_string(&can_process, dd_slice_of(err_buf, sizeof err_buf));
		(void)df_dialog_message(DF_ICON_ERROR, title, err_msg, NULL, NULL);
		return;
	}

	df_array paths;
	df_array_init(&paths, sizeof(dd_string));
	for (size_t i = 0; i < items->items.count; i++)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		char path_buf[DF_PATH_CAP];
		const dd_string item_path = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));
		dd_string* p = (dd_string*)df_array_push(&paths);
		if (p != NULL)
		{
			*p = item_path;
		}
	}

	uint8_t scratch_buf[4096];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make(scratch_buf, sizeof scratch_buf));
	const bool will_recycle = sys_trash_can((dd_view_string){(const dd_string*)paths.p, paths.count}, &scratch);
	df_array_free(&paths);

	const df_settings* s = df_setting();
	const bool needs_confirmation = s->confirm_deletions || !will_recycle;

	const dd_allocator* alloc = df_alloc();
	df_delete_ctx* ctx = (df_delete_ctx*)alloc->alloc(alloc->ctx, sizeof *ctx);
	if (ctx == NULL)
	{
		return;
	}
	memset(ctx, 0, sizeof *ctx);
	df_item_set_init(&ctx->items);
	if (df_item_set_copy(&ctx->items, items) != DD_OK)
	{
		df_item_set_free(&ctx->items);
		alloc->free(alloc->ctx, ctx, sizeof *ctx);
		return;
	}
	ctx->will_recycle = will_recycle;

	if (!needs_confirmation)
	{
		execute_delete_items(ctx);
		return;
	}

	const df_file_group_histogram sum = df_item_set_summary(items);
	const df_count_and_size sum_items = df_file_group_histogram_total_items(&sum);
	const df_count_and_size sum_folders = df_file_group_histogram_total_folders(&sum);
	const int64_t item_count = (int64_t)(sum_items.count + sum_folders.count);
	const uint64_t total_size = sum_items.size + sum_folders.size;
	const df_plural_id info_fmt = will_recycle ? df_wastebasket_plural(DF_P_DELETE_INFO_FMT, DF_P_DELETE_INFO_TRASH_FMT)
	                                           : DF_P_DELETE_INFO_PERMANENT_FMT;
	char msg_buf[DF_MESSAGE_CAP];
	const dd_string first_name = items->items.count > 0 ? ((const df_item*)df_array_at(&items->items, 0))->name
	                                                    : df_string_empty();
	df_format_plural_named(info_fmt, first_name, item_count, total_size, 0, dd_slice_of(msg_buf, sizeof msg_buf));

	if (item_count > 50)
	{
		char warn_buf[DF_LINE_CAP];
		const dd_string warn = df_format_plural(DF_P_DELETE_MANY_WARNING_FMT, item_count, 0,
		                                        dd_slice_of(warn_buf, sizeof warn_buf));
		df_text_append(dd_slice_of(msg_buf, sizeof msg_buf), df_cs("\n\n"));
		df_text_append(dd_slice_of(msg_buf, sizeof msg_buf), warn);
	}
	if (!will_recycle)
	{
		const dd_string warn = df_tt(df_wastebasket_text(DF_T_DELETE_NO_RECYCLE_WARNING, DF_T_DELETE_NO_TRASH_WARNING));
		df_text_append(dd_slice_of(msg_buf, sizeof msg_buf), df_cs("\n\n"));
		df_text_append(dd_slice_of(msg_buf, sizeof msg_buf), warn);
	}

	if (df_dialog_confirm(DF_ICON_CANCEL, title, df_cs(msg_buf), df_tt(DF_T_BUTTON_DELETE), delete_dialog_cb, ctx) !=
	    DD_OK)
	{
		delete_dialog_cb(ctx, DF_DIALOG_CANCEL);
	}
}

/* ---- Tag review & bulk change -------------------------------------------------------------------------------- */

void df_frame_open_tag_review(dd_string tag, bool rename)
{
	df_view_state* vs = df_view_state_instance();
	const df_view_ops* ops = df_frame_view_ops(state.active_view);
	if (ops != NULL && ops->progress != NULL && ops->progress(vs).shown)
	{
		return;
	}
	df_tag_review_tag(vs, tag, rename);
	if (vs->view_mode != DF_VIEW_TYPE_TAGS)
	{
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_TAGS);
	}
	else
	{
		df_frame_view_changed(DF_VIEW_TYPE_TAGS);
	}
}

void df_frame_open_bulk_change(void)
{
	df_view_state* vs = df_view_state_instance();
	const df_view_ops* ops = df_frame_view_ops(state.active_view);
	if (ops != NULL && ops->progress != NULL && ops->progress(vs).shown)
	{
		return;
	}
	if (vs->bulk_change == NULL)
	{
		return;
	}
	if (vs->bulk_change->view == DF_VIEW_TYPE_LOCATE)
	{
		df_locate_view_review_nearby_undo();
		if (vs->view_mode != DF_VIEW_TYPE_LOCATE)
		{
			df_view_state_set_view_mode(vs, DF_VIEW_TYPE_LOCATE);
		}
		else
		{
			df_frame_view_changed(DF_VIEW_TYPE_LOCATE);
		}
		return;
	}
	if (vs->bulk_change->view != DF_VIEW_TYPE_TAGS)
	{
		return;
	}
	df_tag_review_undo(vs);
	if (vs->view_mode != DF_VIEW_TYPE_TAGS)
	{
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_TAGS);
	}
	else
	{
		df_frame_view_changed(DF_VIEW_TYPE_TAGS);
	}
}

/* ---- Other screen -------------------------------------------------------------------------------------------- */

static void update_other_screen_side_with_monitors(const pf_monitor* all, size_t count)
{
	if (!df_frame_is_open() || count == 0)
	{
		return;
	}
	pf_window_info info;
	memset(&info, 0, sizeof info);
	if (pf_window_get(DF_WINDOW_MAIN, &info) != DD_OK)
	{
		return;
	}
	const int32_t main_cx = (info.bounds.left + info.bounds.right) / 2;
	const pf_monitor* other = NULL;
	const char* preferred_id = df_setting()->other_screen;

	for (size_t i = 0; i < count; i++)
	{
		const bool contains = main_cx >= all[i].bounds.left && main_cx < all[i].bounds.right;
		if (!contains)
		{
			if (preferred_id[0] != '\0' && strcmp(all[i].id, preferred_id) == 0)
			{
				other = &all[i];
				break;
			}
			if (other == NULL)
			{
				other = &all[i];
			}
		}
	}

	const bool left = other != NULL && ((other->bounds.left + other->bounds.right) / 2) < main_cx;
	if (left != state.other_screen_left)
	{
		state.other_screen_left = left;
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
	}
}

static void update_other_screen_with_monitors(const pf_monitor* all, size_t count)
{
	df_view_state* vs = df_view_state_instance();
	pf_window_info info;
	memset(&info, 0, sizeof info);
	const bool have_main = df_frame_is_open() && pf_window_get(DF_WINDOW_MAIN, &info) == DD_OK;
	const bool wanted = df_setting()->show_other_screen && !vs->is_full_screen && have_main && !info.minimised;

	const pf_monitor* target = NULL;
	if (wanted && count > 1)
	{
		const int32_t main_cx = (info.bounds.left + info.bounds.right) / 2;
		const char* preferred_id = df_setting()->other_screen;
		for (size_t i = 0; i < count; i++)
		{
			const bool contains = main_cx >= all[i].bounds.left && main_cx < all[i].bounds.right;
			if (!contains)
			{
				if (preferred_id[0] != '\0' && strcmp(all[i].id, preferred_id) == 0)
				{
					target = &all[i];
					break;
				}
				if (target == NULL)
				{
					target = &all[i];
				}
			}
		}
	}

	if (target == NULL)
	{
		if (state.other_screen_shown)
		{
			(void)pf_window_close(DF_WINDOW_OTHER_SCREEN);
			state.other_screen_shown = false;
			memset(&state.other_screen_bounds, 0, sizeof state.other_screen_bounds);
			if (vs->display != NULL)
			{
				if (vs->display->selected_texture1 != NULL)
				{
					df_texture_state_end_presentation(vs->display->selected_texture1);
				}
				if (vs->display->selected_texture2 != NULL)
				{
					df_texture_state_end_presentation(vs->display->selected_texture2);
				}
				df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
			}
		}
		return;
	}

	if (!state.other_screen_shown)
	{
		pf_window_desc desc;
		memset(&desc, 0, sizeof desc);
		desc.kind = PF_WINDOW_PRESENTATION;
		desc.owner = DF_WINDOW_MAIN;
		desc.flags = PF_WINDOW_NO_FOCUS | PF_WINDOW_GPU;
		desc.placement.bounds = target->bounds;
		desc.placement.valid = true;
		if (pf_window_open(DF_WINDOW_OTHER_SCREEN, &desc) == DD_OK)
		{
			ui_window* ow = pf_window_ui(DF_WINDOW_OTHER_SCREEN);
			static const ui_slot other_slots[] = {{.slot = DF_SLOT_CLIENT, .dock = UI_FILL}};
			ui_window_set_slots(ow, (ui_slot_list){other_slots, 1});
			(void)ui_window_set_view(ow, DF_SLOT_CLIENT, df_view_presentation_ops.view(), df_view_presentation_ops.fn,
			                         vs);
			if (df_view_presentation_ops.update_media_elements != NULL)
			{
				df_view_presentation_ops.update_media_elements(vs);
			}
			state.other_screen_shown = true;
			state.other_screen_bounds = target->bounds;
		}
	}
}

void df_frame_update_other_screen(void)
{
	pf_monitor monitors[DF_MAX_MONITORS];
	size_t count = 0;
	if (pf_monitors((pf_monitor_slice){monitors, DF_MAX_MONITORS}, &count) == DD_OK || count > 0)
	{
		const size_t n = count < DF_MAX_MONITORS ? count : DF_MAX_MONITORS;
		update_other_screen_with_monitors(monitors, n);
	}
}

/* ---- Index update / rebuild & web cache ---------------------------------------------------------------------- */

/* A walk of the collection. The settings it acts on are copied on the UI thread, which owns them, as the walk is
   asked for: reading them on the index queue while Options assigns them is a race, and the folder set the walk acts
   on should be the one the user just applied. */
typedef struct df_index_job
{
	df_settings_index collection;
	uint32_t cancel_gen;
	bool forget_cached;
	bool startup;
} df_index_job;

static void index_job_release(void* block)
{
	df_index_job* job = (df_index_job*)block;
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, job, sizeof *job);
}

static void index_update_task(void* block)
{
	df_index_job* job = (df_index_job*)block;

	/* A Refresh or a device change early in startup gets here before the cache has loaded: no walk may validate
	   folders before then, as the cache loader and folder validation both replace the same folder nodes. Each walk
	   asked for later cancels this one, and the newest does the work. */
	if (state.index.items.chunks.stride != 0 && df_index_state_wait_cache_loaded(&state.index) &&
	    !df_cancelled(&state.index_cancel, job->cancel_gen))
	{
		/* Forgetting runs on this queue, not the caller's, so it cannot interleave with the scan_uncached it is
		   meant to feed. */
		if (job->forget_cached)
		{
			df_index_state_forget_cached_metadata(&state.index);
		}

		const bool no_indexing = df_command_line_get()->no_indexing;
		df_index_roots roots = df_index_folders(&job->collection);
		df_array without_sub;
		df_array_init(&without_sub, sizeof(dd_string));
		df_array lib_kinds;
		df_array_init(&lib_kinds, sizeof(df_library_type_entry));
		if (df_parse_folders_without_subfolders(df_cs(job->collection.without_subfolders), &without_sub) != DD_OK ||
		    df_parse_library_types(df_cs(job->collection.library_types), &lib_kinds) != DD_OK)
		{
			df_log(df_cs("index update"), df_cs("Some collection settings could not be read"));
		}

		df_index_state_index_roots(&state.index, &roots,
		                           (dd_view_string){(const dd_string*)without_sub.p, without_sub.count});
		(void)df_index_state_library_kinds(&state.index,
		                                   (df_library_type_entry_view){(const df_library_type_entry*)lib_kinds.p,
		                                                                lib_kinds.count});
		df_index_state_index_folders(&state.index, &state.index_cancel, job->cancel_gen,
		                             job->startup ? !no_indexing : true);
		df_frame_invalidate_view(DF_VIEW_INVALID_SIDEBAR | DF_VIEW_INVALID_PRESENCE);

		if (!no_indexing && !df_app_is_closing())
		{
			/* A folder's library kind decides what its videos are: the items already loaded read their names again,
			   on this walk or, when another cuts it short, the next. At startup the kinds were set before the cache
			   loaded, so there is nothing to read again. */
			if (!job->startup)
			{
				(void)df_index_state_rederive_name_values(&state.index, &state.index_cancel, job->cancel_gen);
			}
			df_index_state_scan_uncached(&state.index, &state.index_cancel, job->cancel_gen);
		}

		df_frame_invalidate_view(DF_VIEW_INVALID_SIDEBAR | DF_VIEW_INVALID_ITEM_SCAN | DF_VIEW_INVALID_PRESENCE |
		                         DF_VIEW_INVALID_REFRESH_ITEMS | DF_VIEW_INVALID_COMMAND_STATE |
		                         DF_VIEW_INVALID_INDEX_SUMMARY);

		df_array_free(&lib_kinds);
		df_array_free(&without_sub);
		df_index_roots_free(&roots);
	}

	index_job_release(job);
}

/* Asks for a walk of the collection as the settings now give it. UI thread. */
static void queue_index_walk(bool forget_cached_metadata, bool startup)
{
	const dd_allocator* alloc = df_alloc();
	df_index_job* job = (df_index_job*)alloc->alloc(alloc->ctx, sizeof *job);
	if (job == NULL)
	{
		df_log(df_cs("index update"), dd_status_name(DD_NO_MEMORY));
		return;
	}
	job->collection = df_setting()->collection;
	job->cancel_gen = df_cancel_begin(&state.index_cancel);
	job->forget_cached = forget_cached_metadata;
	job->startup = startup;

	const dd_status st = df_async_post_owned(DF_QUEUE_INDEX, index_update_task, job, index_job_release);
	if (st != DD_OK)
	{
		df_log(df_cs("index update"), dd_status_name(st));
	}
}

void df_frame_queue_index_update(bool forget_cached_metadata)
{
	if (df_command_line_get()->no_indexing)
	{
		return;
	}
	queue_index_walk(forget_cached_metadata, false);
	df_frame_invalidate_view(DF_VIEW_INVALID_ADDRESS);
}

/* The face search and the library kinds take the user's settings before the cache loads, as the faces and the videos
   it holds are read with them; then the database worker opens the cache, and the first walk of the collection waits
   for it. UI thread, once the mailbox can take the workers' answers. */
static void start_database_and_index(const df_settings* s)
{
	if (state.index.faces != NULL)
	{
		df_face_search_configure(state.index.faces, s->faces.photos, s->faces.videos, s->faces.paused);
	}

	df_array kinds;
	df_array_init(&kinds, sizeof(df_library_type_entry));
	if (df_parse_library_types(df_cs(s->collection.library_types), &kinds) != DD_OK)
	{
		df_log(df_cs("startup"), df_cs("Some library types could not be read"));
	}
	(void)df_index_state_library_kinds(&state.index, (df_library_type_entry_view){(const df_library_type_entry*)kinds.p,
	                                                                              kinds.count});
	df_array_free(&kinds);

	const dd_status st = df_async_serve_database(DF_QUEUE_DATABASE, &database_hooks);
	if (st != DD_OK && st != DD_EXISTS)
	{
		/* No worker opens the cache - none runs in the test modes - so nothing will load into it. */
		df_index_state_cache_load_complete(&state.index);
		if (st != DD_CANCELLED)
		{
			df_log(df_cs("database"), dd_status_name(st));
		}
	}

	queue_index_walk(false, true);
}

void df_frame_update_index(void)
{
	df_frame_queue_index_update(false);
}

void df_frame_rebuild_index(void)
{
	df_frame_queue_index_update(true);
}

typedef struct df_web_cache_get_req
{
	char key[DF_LINE_CAP];
	void (*fn)(void* ctx, dd_string val);
	void* ctx;
} df_web_cache_get_req;

typedef struct df_web_cache_get_res
{
	void (*fn)(void* ctx, dd_string val);
	void* ctx;
	df_array value; /* uint8_t */
} df_web_cache_get_res;

static void web_cache_get_res_release(void* block)
{
	df_web_cache_get_res* res = (df_web_cache_get_res*)block;
	df_array_free(&res->value);
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, res, sizeof *res);
}

static void web_cache_cloud_cb(void* block)
{
	df_web_cache_get_res* res = (df_web_cache_get_res*)block;
	const dd_string val = {res->value.p, res->value.count};
	if (res->fn != NULL)
	{
		res->fn(res->ctx, val);
	}
	web_cache_get_res_release(res);
}

static void web_cache_get_req_release(void* block)
{
	df_web_cache_get_req* req = (df_web_cache_get_req*)block;
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, req, sizeof *req);
}

static void web_cache_db_get_task(void* block)
{
	df_web_cache_get_req* req = (df_web_cache_get_req*)block;

	const dd_allocator* alloc = df_alloc();
	df_web_cache_get_res* res = (df_web_cache_get_res*)alloc->alloc(alloc->ctx, sizeof *res);
	if (res != NULL)
	{
		res->fn = req->fn;
		res->ctx = req->ctx;
		df_array_init(&res->value, sizeof(uint8_t));
		(void)df_database_web_service_cache_get(df_app_database(), df_cs(req->key), &res->value);
		/* Refused, the answer is released and fn is not called. */
		(void)df_async_post_owned(DF_QUEUE_CLOUD, web_cache_cloud_cb, res, web_cache_get_res_release);
	}
	web_cache_get_req_release(req);
}

void df_frame_web_service_cache_get(dd_string key, void (*fn)(void* ctx, dd_string val), void* ctx)
{
	const dd_allocator* alloc = df_alloc();
	df_web_cache_get_req* req = (df_web_cache_get_req*)alloc->alloc(alloc->ctx, sizeof *req);
	if (req == NULL)
	{
		return;
	}
	df_text_copy(dd_slice_of(req->key, sizeof req->key), key);
	req->fn = fn;
	req->ctx = ctx;
	/* Refused, the lookup is released and fn is not called. */
	(void)df_async_post_owned(DF_QUEUE_DATABASE, web_cache_db_get_task, req, web_cache_get_req_release);
}

typedef struct df_web_cache_put_req
{
	char key[DF_LINE_CAP];
	char value[DF_MESSAGE_CAP];
} df_web_cache_put_req;

static void web_cache_put_req_release(void* block)
{
	df_web_cache_put_req* req = (df_web_cache_put_req*)block;
	const dd_allocator* alloc = df_alloc();
	alloc->free(alloc->ctx, req, sizeof *req);
}

static void web_cache_db_put_task(void* block)
{
	df_web_cache_put_req* req = (df_web_cache_put_req*)block;
	df_database_web_service_cache_put(df_app_database(), df_cs(req->key), df_cs(req->value));
	web_cache_put_req_release(req);
}

void df_frame_web_service_cache_put(dd_string key, dd_string value)
{
	const dd_allocator* alloc = df_alloc();
	df_web_cache_put_req* req = (df_web_cache_put_req*)alloc->alloc(alloc->ctx, sizeof *req);
	if (req == NULL)
	{
		return;
	}
	df_text_copy(dd_slice_of(req->key, sizeof req->key), key);
	df_text_copy(dd_slice_of(req->value, sizeof req->value), value);
	/* Refused, the write is released: the cache keeps its old value. */
	(void)df_async_post_owned(DF_QUEUE_DATABASE, web_cache_db_put_task, req, web_cache_put_req_release);
}

/* ---- Invalidation & complete_pending_events ------------------------------------------------------------------ */

/* Read by any thread that invalidates, while the UI thread clears it as the window closes: read once, never twice. */
static ui_view* mailbox_view(void)
{
	return (ui_view*)sys_atomic_load_uptr(&state.mailbox_view);
}

static void set_mailbox_view(ui_view* view)
{
	sys_atomic_store_uptr(&state.mailbox_view, (uintptr_t)view);
}

/* One post completes every invalidation made before it runs. A refused post clears the flag, so that the next
   invalidation posts again; until then the tick completes them. */
static void post_invalidate(void)
{
	ui_view* mailbox = mailbox_view();
	if (mailbox != NULL && sys_atomic_exchange_u32(&state.invalidate_posted, 1u) == 0 &&
	    pf_post(mailbox, DF_POST_TOKEN_INVALIDATE, mailbox->generation, df_bytes_empty()) != DD_OK)
	{
		sys_atomic_store_u32(&state.invalidate_posted, 0u);
	}
}

static bool pop_invalid_flag(uint32_t flag)
{
	uint32_t expected = sys_atomic_load_u32(&state.invalids);
	for (;;)
	{
		if ((expected & flag) == 0)
		{
			return false;
		}
		const uint32_t updated = expected & ~flag;
		if (sys_atomic_compare_exchange_u32(&state.invalids, &expected, updated))
		{
			return true;
		}
	}
}

void df_frame_set_invalidate_observer(df_invalidate_observer_fn* fn, void* ctx)
{
	state.invalidate_observer = fn;
	state.invalidate_observer_ctx = ctx;
}

static void invalidate_view(uint32_t invalid, bool thumbnail_only)
{
	if (invalid == 0)
	{
		return;
	}
	df_view_test_record_invalidated(invalid);
	if (state.invalidate_observer != NULL)
	{
		state.invalidate_observer(state.invalidate_observer_ctx, invalid);
	}
	if (!thumbnail_only && (invalid & DF_VIEW_INVALID_VIEW_REDRAW) != 0 && (invalid & DF_VIEW_INVALID_SCRUBBER) == 0)
	{
		sys_atomic_store_u32(&state.view_redraw_whole, 1u);
	}

	uint32_t expected = sys_atomic_load_u32(&state.invalids);
	for (;;)
	{
		const uint32_t updated = expected | invalid;
		if (sys_atomic_compare_exchange_u32(&state.invalids, &expected, updated))
		{
			break;
		}
	}

	post_invalidate();
}

void df_frame_invalidate_view(uint32_t invalid)
{
	invalidate_view(invalid, false);
}

void df_frame_invalidate_thumbnail_stage(uint64_t key, uint32_t invalid)
{
	const bool thumbnail_only = df_view_items_note_thumbnail_stage(key, (invalid & DF_VIEW_INVALID_TOOLTIP) != 0);
	invalidate_view(invalid, thumbnail_only);
}

static uint32_t view_panel_id(const ui_view* v)
{
	if (v == NULL || v->def == NULL)
	{
		return 0;
	}
	for (uint32_t i = 0; i < v->count; ++i)
	{
		if (v->def[i].kind == UI_SCROLL && v->def[i].id != 0 && v->def[i].state != 0)
		{
			return v->def[i].id;
		}
	}
	return (v->count > 0 && v->def[0].state != 0) ? v->def[0].id : 0;
}

/* Says in a task's empty list what its run is reading, or why there is nothing there. */
static void frame_sync_list_message(df_view_state* vs, const df_view_ops* ops)
{
	if (ops != NULL && ops->list != NULL)
	{
		df_view_list_sync_message(ops->list(), ops->status != NULL ? ops->status(vs) : df_string_empty());
	}
}

static void frame_update_task_running(const df_view_ops* ops, bool task_running)
{
	if (state.task_running == task_running && (!task_running || state.task_running_view == state.active_view))
	{
		return;
	}
	if (state.task_running && state.task_running_view != state.active_view)
	{
		const df_view_ops* old_ops = df_frame_view_ops(state.task_running_view);
		if (old_ops != NULL && old_ops->view != NULL)
		{
			ui_view* ov = old_ops->view();
			const uint32_t opid = view_panel_id(ov);
			if (ov != NULL && opid != 0)
			{
				ui_enable(ov, opid, true);
			}
		}
	}
	state.task_running = task_running;
	state.task_running_view = state.active_view;
	if (ops != NULL && ops->view != NULL)
	{
		ui_view* v = ops->view();
		const uint32_t pid = view_panel_id(v);
		if (v != NULL && pid != 0)
		{
			ui_enable(v, pid, !task_running);
		}
	}
	df_view_selector_enable(!task_running);
}

static void (*test_command_probe)(df_command id) = NULL;

/* Enter runs the task: later, once the events and the state they left stale are done. True if the view has a run
   command, enabled or not, so Enter does nothing else there. */
static bool ask_to_run_task(void)
{
	const df_view_state* vs = df_view_state_instance();
	if (df_commands_task_view_run_command(vs) == DF_CMD_NONE)
	{
		return false;
	}
	if (!state.enter_spent)
	{
		state.enter_task = vs->view_mode;
		state.enter_spent = pf_key_down(UI_KEY_ENTER);
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
	}
	return true;
}

static void run_asked_task(void)
{
	const df_view_type asked = state.enter_task;
	state.enter_task = DF_VIEW_TYPE_NONE;
	const df_view_state* vs = df_view_state_instance();
	if (asked == DF_VIEW_TYPE_NONE || asked != vs->view_mode)
	{
		return;
	}
	const df_command run = df_commands_task_view_run_command(vs);
	if (run == DF_CMD_NONE || !df_command_enabled(run))
	{
		return;
	}
	if (test_command_probe != NULL)
	{
		test_command_probe(run);
		return;
	}
	(void)df_commands_run(run, 0);
}

/* Hiding or closing the view with the keyboard leaves it with nothing, or with a bar that has no control in focus, and
   neither Enter nor Escape then reaches the task: the main view takes it. */
static void keep_keyboard_in_view(void)
{
	const ui_window* w = df_frame_window();
	const df_view_ops* ops = df_frame_view_ops(state.active_view);
	const ui_view* focus = w != NULL ? ui_window_focus(w) : NULL;
	const bool astray = focus == NULL || (focus->focus == 0 && (focus == ui_window_view(w, DF_SLOT_TITLE) ||
	                                                            focus == ui_window_view(w, DF_SLOT_STATUS)));
	if (w != NULL && astray && !df_dialog_is_open() && ops != NULL && ops->view != NULL && ops->view()->window == w)
	{
		df_frame_focus_view();
	}
}

void df_frame_complete_pending_events(void)
{
	const uint32_t depth = sys_atomic_add_u32(&state.completing_pending_events, 1u) + 1u;
	if (depth > DF_MAX_REENTRANCY_DEPTH)
	{
		sys_atomic_store_u32(&state.pending_events_deferred, 1u);
		sys_atomic_add_u32(&state.completing_pending_events, 0u - 1u);
		return;
	}

	if (!df_app_is_closing() && df_frame_is_open())
	{
		df_view_state* vs = df_view_state_instance();
		const df_view_ops* ops = df_frame_view_ops(state.active_view);

		if (pop_invalid_flag(DF_VIEW_INVALID_FONT_SIZE))
		{
			df_sidebar_dpi_changed();
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_STATUS))
		{
			df_toolbar_sync_status(vs);
			frame_sync_list_message(vs, ops);
			if (ops != NULL && ops->view != NULL)
			{
				ui_update_view(ops->view());
			}
			bool task_running = false;
			if (ops != NULL && ops->progress != NULL)
			{
				const df_view_progress prog = ops->progress(vs);
				task_running = prog.shown;
				if (prog.shown)
				{
					df_frame_work_progress(&state.active_view, prog.done, prog.total);
				}
				else
				{
					df_frame_work_finished(&state.active_view);
				}
			}
			frame_update_task_running(ops, task_running);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_ANIMATIONS))
		{
			frame_tick();
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_OPTIONS_SAVE))
		{
			ui_view_set_tooltips_enabled(df_sidebar_view(), df_setting()->show_help_tooltips);
			df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
			df_frame_save_options(false);
			df_view_state_update_search_is_favorite_or_collection_root(vs);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_DUPLICATE_COUNTS) && df_search_is_duplicates(&vs->search) &&
		    !df_search_has_selector(&vs->search))
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_REFRESH_ITEMS);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_REFRESH_ITEMS))
		{
			if (df_file_handles_detached_read() == 0)
			{
				if (ops != NULL)
				{
					if (ops->refresh_from_source != NULL)
					{
						ops->refresh_from_source(vs);
					}
					else if (ops->refresh != NULL)
					{
						ops->refresh(vs);
					}
				}
			}
			else
			{
				df_frame_invalidate_view(DF_VIEW_INVALID_REFRESH_ITEMS);
			}
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_SELECTOR_FILTER))
		{
			df_view_selector_refresh();
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_SELECTION_LIST))
		{
			const bool selection_changed = df_view_state_update_selection(vs);
			df_view_items_sync_selection(vs);
			if (selection_changed)
			{
				ui_update_view(df_view_selector_view());
			}
			if (selection_changed && vs->view_mode == DF_VIEW_TYPE_TAGS && !df_tag_review_is_open())
			{
				if (df_view_tags_ops.refresh != NULL)
				{
					df_view_tags_ops.refresh(vs);
				}
				df_frame_view_changed(DF_VIEW_TYPE_TAGS);
			}
			else if (selection_changed && vs->view_mode == DF_VIEW_TYPE_BATCH &&
			         df_batch_mode() == DF_BATCH_MODE_METADATA)
			{
				if (df_view_batch_ops.refresh != NULL)
				{
					df_view_batch_ops.refresh(vs);
				}
				df_frame_view_changed(DF_VIEW_TYPE_BATCH);
			}
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_IMAGE_COMPARE))
		{
			df_view_state_update_pixel_difference(vs);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_SCREEN_SAVER))
		{
			const bool is_playing = vs->display != NULL &&
			                        (df_display_state_is_playing(vs->display) || vs->display->c64 != NULL);
			(void)pf_keep_awake(vs->is_full_screen || is_playing);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_SIDEBAR))
		{
			df_sidebar_populate(vs);
			df_explore_collection_changed(vs);
			df_search resolved = vs->search;
			if (sys_atomic_load_u32(&state.index.thumbnailing_items) == 0 &&
			    df_view_state_resolve_area_search(vs, &resolved) &&
			    (view_gives_way() || df_finding_areas_only_adds(&vs->search)))
			{
				df_history_state_replace_current_search(&vs->history, &vs->search, &resolved);
				(void)df_view_state_open(vs, &resolved, (dd_view_string){0});
			}
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_SIDEBAR_FILE_TYPES_AND_DATES))
		{
			df_sidebar_populate_file_types_and_dates(vs);
			df_explore_collection_changed(vs);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_SIDEBAR_DRIVES))
		{
			df_sidebar_populate_drives(vs);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_SIDEBAR_COUNTS))
		{
			df_sidebar_counts_changed(vs);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_INDEX_SUMMARY))
		{
			df_view_state_invalidate_day_counts(vs);
			df_index_state_queue_update_predictions(&state.index);
			df_index_state_queue_update_summary(&state.index);
			df_face_search_start_scan(state.index.faces);
			df_face_search_names_may_have_changed(state.index.faces);
			if (vs->view_mode == DF_VIEW_TYPE_FACES)
			{
				df_face_search_queue_overview(state.index.faces);
				df_view_faces_model_changed(vs);
			}
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_FACES))
		{
			df_view_faces_changed(vs, true);
			df_view_faces_faces_changed(vs);
			df_sidebar_faces_changed(vs);

			const df_overview* overview = df_face_search_current_overview(state.index.faces);
			if (overview != state.faces_listed)
			{
				if (state.faces_listed != NULL)
				{
					df_overview_release(state.faces_listed);
				}
				state.faces_listed = overview;
				if (df_view_state_is_items_or_media_view(vs) && df_search_reads_faces(&vs->search))
				{
					df_frame_invalidate_view(DF_VIEW_INVALID_REFRESH_ITEMS);
				}
				df_frame_invalidate_view(DF_VIEW_INVALID_SIDEBAR_COUNTS);
				df_explore_faces_changed(vs);
			}
			else if (overview != NULL)
			{
				df_overview_release(overview);
			}
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_MEDIA_ELEMENTS))
		{
			if (ops != NULL && ops->update_media_elements != NULL)
			{
				ops->update_media_elements(vs);
			}
			if (state.other_screen_shown && df_view_presentation_ops.update_media_elements != NULL)
			{
				df_view_presentation_ops.update_media_elements(vs);
			}
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
			                         DF_VIEW_INVALID_CONTROLLER);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_COMMAND_STATE))
		{
			df_commands_update_state();
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_ITEM_SCAN))
		{
			df_index_state_queue_scan_listed_items(&state.index, &vs->display_items);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_PRESENCE))
		{
			if (df_index_state_is_init_complete(&state.index))
			{
				/* Scans publish dates and checksums to the live listing before the next regroup. */
				const df_item_set listed = {.items = vs->listing.items};
				df_index_state_queue_update_presence(&state.index, &listed);
			}
		}

		const bool update_groups = pop_invalid_flag(DF_VIEW_INVALID_GROUP_LAYOUT);
		if (update_groups)
		{
			df_view_state_update_item_groups(vs);
			df_view_state_update_selection(vs);
		}
		if (pop_invalid_flag(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE) || update_groups)
		{
			if (ops != NULL && ops->items_changed != NULL)
			{
				ops->items_changed(vs, false);
			}
			df_view_selector_items_changed(false);
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_ADDRESS))
		{
			df_view_state_update_search_is_favorite_or_collection_root(vs);
			df_toolbar_sync(vs);
			df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_APP_LAYOUT))
		{
			ui_window* mw = df_frame_window();
			if (mw != NULL)
			{
				frame_show_bars_on(mw, vs);
			}
			df_toolbar_sync(vs);
			frame_sync_list_message(vs, ops);
			df_frame_update_other_screen();
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_VIEW_LAYOUT))
		{
			if (ops != NULL && ops->view != NULL)
			{
				ui_update_view(ops->view());
			}
			ui_update_view(df_view_selector_view());
			df_toolbar_sync(vs);
			frame_sync_list_message(vs, ops);
		}

		{
			const bool rebuild = pop_invalid_flag(DF_VIEW_INVALID_INDEX_REBUILD);
			const bool update = pop_invalid_flag(DF_VIEW_INVALID_INDEX);
			if (rebuild)
			{
				df_frame_rebuild_index();
			}
			else if (update)
			{
				df_frame_update_index();
			}
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_FOCUS_ITEM_VISIBLE))
		{
			if (vs->focus_key != 0)
			{
				df_frame_make_visible(vs->focus_key);
			}
		}

		if (pop_invalid_flag(DF_VIEW_INVALID_VIEW_REDRAW))
		{
			const bool whole = sys_atomic_exchange_u32(&state.view_redraw_whole, 0u) != 0;
			const bool scrubber = pop_invalid_flag(DF_VIEW_INVALID_SCRUBBER);
			const bool thumbnails = df_view_items_paint_staged_thumbnails(ops == &df_view_items_ops && !whole);
			const bool playback_only = scrubber && !whole && (ops == &df_view_items_ops || ops == &df_view_media_ops);
			if (playback_only)
			{
				if (ops == &df_view_items_ops)
				{
					df_view_items_update_playback(vs);
				}
				else
				{
					df_view_media_update_playback(vs);
				}
			}
			else if (!thumbnails && ops != NULL && ops->view != NULL)
			{
				ui_update_view(ops->view());
			}
			if (!playback_only || thumbnails)
			{
				df_view_selector_display_changed();
				if (state.other_screen_shown && df_view_presentation_ops.view != NULL)
				{
					ui_update_view(df_view_presentation_ops.view());
				}
			}
		}

		(void)pop_invalid_flag(DF_VIEW_INVALID_CONTROLLER);
		(void)pop_invalid_flag(DF_VIEW_INVALID_TOOLTIP);

		run_asked_task();
		keep_keyboard_in_view();
	}

	if (depth == 1 && sys_atomic_exchange_u32(&state.pending_events_deferred, 0u) != 0)
	{
		post_invalidate();
	}

	sys_atomic_add_u32(&state.completing_pending_events, 0u - 1u);
}

/* ---- Tick & idle --------------------------------------------------------------------------------------------- */

static void frame_tick(void)
{
	if (df_app_is_closing() || !df_frame_is_open())
	{
		return;
	}
	df_view_state* vs = df_view_state_instance();
	if (vs->display != NULL)
	{
		df_view_state_rescan_hydrated_display_item(vs);
	}
	if (vs->view_mode == DF_VIEW_TYPE_ITEMS)
	{
		df_view_items_c64_frame_changed(vs);
	}
	else if (vs->view_mode == DF_VIEW_TYPE_MEDIA)
	{
		df_view_media_c64_frame_changed(vs);
	}
}

void df_frame_folder_changed(dd_string folder)
{
	df_view_state* vs = df_view_state_instance();
	bool is_watched = false;
	for (size_t i = 0; i < vs->search.selector_count; i++)
	{
		const df_item_selector* sel = &vs->search.selectors[i];
		if (df_text_ieq(sel->folder, folder))
		{
			is_watched = true;
			break;
		}
	}
	if (!is_watched && !df_index_state_knows_folder(&state.index, folder))
	{
		return;
	}
	state.folder_change_time = df_av_now();
	add_unique_interned(&state.folders_changed, folder);
}

static void poll_folder_watch(void)
{
	if (state.folder_watch == NULL)
	{
		return;
	}
	uint8_t scratch_buf[4096];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make(scratch_buf, sizeof scratch_buf));
	dd_pack pack = {.alloc = df_alloc()};
	const dd_block* changes = NULL;
	if (sys_watch_take(state.folder_watch, 0, &scratch, &pack, &changes, NULL) == DD_OK && changes != NULL)
	{
		size_t count = 0;
		const dd_ref* refs = sys_watch_changed(changes, &count);
		for (size_t i = 0; i < count; i++)
		{
			df_frame_folder_changed(dd_block_string(changes, refs[i]));
		}
		dd_block_free(changes, df_alloc());
	}
}

static void poll_database_faces_task(dd_view_u8 payload)
{
	(void)payload;
	df_database_poll_faces(df_app_database());
}

static bool video_visible(const df_view_state* vs)
{
	return df_frame_is_open() && vs->display != NULL && vs->display->session != NULL &&
	       vs->display->player_media_info.has_video &&
	       (df_view_state_is_items_or_media_view(vs) || vs->view_mode == DF_VIEW_TYPE_EDIT || state.other_screen_shown);
}

static void present_video(df_view_state* vs, double now)
{
	if (!video_visible(vs) || df_display_state_update_for_present(vs->display, vs, now) == DF_RENDER_VALID)
	{
		return;
	}
	if (vs->view_mode == DF_VIEW_TYPE_ITEMS)
	{
		df_view_items_video_frame_changed(vs->display);
	}
	else if (vs->view_mode == DF_VIEW_TYPE_EDIT)
	{
		df_edit_view_media_changed(true);
	}
	df_view_media_video_frame_changed(vs->display, vs->view_mode == DF_VIEW_TYPE_MEDIA, state.other_screen_shown);
}

static void tick(void)
{
	df_view_state* vs = df_view_state_instance();
	const double now = df_av_now();
	state.enter_spent = state.enter_spent && pf_key_down(UI_KEY_ENTER);

	if (vs->display != NULL && vs->display->session != NULL)
	{
		df_av_session_mute(vs->display->session, vs->display->mute_preview);
		df_av_session_adjust_volume(vs->display->session);
	}

	const bool video = video_visible(vs);
	if (video != state.video_timer_running)
	{
		const dd_status status = ui_view_timer(mailbox_view(), DF_TIMER_VIDEO, video ? DF_VIDEO_INTERVAL_MS : 0);
		if (status == DD_OK)
		{
			state.video_timer_running = video;
		}
		else
		{
			df_log(df_cs("video timer"), dd_status_name(status));
			present_video(vs, now);
		}
	}

	if (df_frame_is_open())
	{
		(void)df_ui_deliver_parked();
		(void)df_command_status_drain_pending();
		df_view_state_tick(vs, now);
		if (vs->view_mode == DF_VIEW_TYPE_EDIT && !video && vs->display != NULL && vs->display->session != NULL)
		{
			df_edit_view_media_changed(false);
		}
		df_view_items_tick(vs, now);
		df_sidebar_tick(vs);
		df_tutorial_tick();

		pf_monitor monitors[DF_MAX_MONITORS];
		size_t mon_count = 0;
		if (pf_monitors((pf_monitor_slice){monitors, DF_MAX_MONITORS}, &mon_count) == DD_OK || mon_count > 0)
		{
			const size_t n = mon_count < DF_MAX_MONITORS ? mon_count : DF_MAX_MONITORS;
			if (df_setting()->show_other_screen)
			{
				update_other_screen_with_monitors(monitors, n);
			}
			update_other_screen_side_with_monitors(monitors, n);
		}
		if (state.other_screen_shown)
		{
			df_view_presentation_tick(vs, now);
		}
		if (vs->view_mode == DF_VIEW_TYPE_MOVIE)
		{
			df_view_movie_tick();
		}
		if (vs->view_mode == DF_VIEW_TYPE_EXPLORE)
		{
			df_explore_tick_model(vs);
		}

		const df_view_ops* ops = df_frame_view_ops(state.active_view);
		if (ops != NULL && ops->progress != NULL)
		{
			const df_view_progress prog = ops->progress(vs);
			if (df_command_progress_needs_animation(prog.shown, prog.total) && state.show_bars)
			{
				ui_update_view(df_toolbar_status_view());
			}
		}

		df_view_items_trim_offscreen(vs, false);
	}

	poll_folder_watch();
	if (state.folder_change_time != 0.0 && (now - state.folder_change_time) > 1.0)
	{
		state.folder_change_time = 0.0;
		df_index_state_queue_validate_changed_folders(&state.index,
		                                              (dd_view_string){(const dd_string*)state.folders_changed.p,
		                                                               state.folders_changed.count});
		df_array_clear(&state.folders_changed);
	}

	if (state.instance_ready)
	{
		publish_instance_state();
	}

	if (state.instance_claim_retry && state.instance_ready && !state.instance_receiver.started &&
	    df_setting()->reuse_existing_window && now >= state.next_instance_claim)
	{
		state.next_instance_claim = now + 2.0;
		(void)reuse_running_instance(false);
	}

	if (state.recording != NULL && df_screen_recording_is_finished(state.recording))
	{
		uint8_t sum_buf[DF_MESSAGE_CAP];
		(void)df_frame_finish_recording(dd_slice_of(sum_buf, sizeof sum_buf));
	}

	if (now >= state.next_face_scan_poll)
	{
		state.next_face_scan_poll = now + 1.0;
		df_face_search_retry_due(state.index.faces, df_now_ms());
	}

	if (df_face_search_book_needs_polling(state.index.faces) && now >= state.next_face_book_poll)
	{
		state.next_face_book_poll = now + 2.0;
		/* Unchecked: a refused poll is repeated two seconds later. */
		(void)df_async_post(DF_QUEUE_DATABASE, poll_database_faces_task, df_bytes_empty());
	}

	if (sys_atomic_load_u32(&state.invalids) != 0)
	{
		df_frame_complete_pending_events();
	}

	mark_startup_settled();
}

/* ---- Keyboard & command routing ------------------------------------------------------------------------------ */

bool df_frame_runs_in_zoom_mode(df_command id)
{
	if (df_command_group_of(id) == DF_CMD_GROUP_RATE_FLAG)
	{
		return true;
	}
	return id == DF_CMD_VIEW_ZOOM || id == DF_CMD_VIEW_ZOOM_TOGGLE_FIT || id == DF_CMD_VIEW_ZOOM_100 ||
	       id == DF_CMD_VIEW_ZOOM_IN || id == DF_CMD_VIEW_ZOOM_OUT || id == DF_CMD_VIEW_ZOOM_PANE_FLIP ||
	       id == DF_CMD_VIEW_ZOOM_FIT || id == DF_CMD_VIEW_ZOOM_FIT_WIDTH || id == DF_CMD_VIEW_ZOOM_FILL ||
	       id == DF_CMD_MENU_ZOOM || id == DF_CMD_MENU_ZOOM_NAVIGATOR || id == DF_CMD_VIEW_ZOOM_NAVIGATOR_AUTO_HIDE ||
	       id == DF_CMD_VIEW_ZOOM_NAVIGATOR_OFF || id == DF_CMD_VIEW_FULLSCREEN;
}

static bool handle_zoom_pan_key_down(uint16_t key, uint16_t mods)
{
	df_view_state* vs = df_view_state_instance();
	if (vs->display == NULL || !df_display_state_is_zoom_mode(vs->display) ||
	    (mods & (UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_SHIFT)) != 0)
	{
		return false;
	}

	const double step = 48.0;
	switch (key)
	{
	case UI_KEY_LEFT: df_display_state_pan_zoom_by(vs->display, (df_pointd){-step, 0.0}); return true;
	case UI_KEY_RIGHT: df_display_state_pan_zoom_by(vs->display, (df_pointd){step, 0.0}); return true;
	case UI_KEY_UP: df_display_state_pan_zoom_by(vs->display, (df_pointd){0.0, -step}); return true;
	case UI_KEY_DOWN: df_display_state_pan_zoom_by(vs->display, (df_pointd){0.0, step}); return true;
	case UI_KEY_PAGE_UP: df_view_state_select_next_media(vs, false); return true;
	case UI_KEY_PAGE_DOWN: df_view_state_select_next_media(vs, true); return true;
	case UI_KEY_HOME: df_display_state_pan_zoom_to_horizontal_edge(vs->display, false); return true;
	case UI_KEY_END: df_display_state_pan_zoom_to_horizontal_edge(vs->display, true); return true;
	default: return false;
	}
}

static bool handle_items_navigation_key_down(uint16_t key, uint16_t mods)
{
	if (handle_zoom_pan_key_down(key, mods))
	{
		return true;
	}

	df_view_state* vs = df_view_state_instance();
	const bool primary = (mods & UI_MOD_CTRL) != 0;
	const bool shift = (mods & UI_MOD_SHIFT) != 0;
	const bool alt = (mods & UI_MOD_ALT) != 0;

	switch (key)
	{
	case PF_KEY_BROWSER_BACK: df_view_state_browse_back(vs); return true;
	case PF_KEY_BROWSER_FORWARD: df_view_state_browse_forward(vs); return true;
	case PF_KEY_BROWSER_REFRESH: df_frame_reload(); return true;
	case PF_KEY_BROWSER_HOME: df_frame_invoke(DF_CMD_VIEW_FULLSCREEN); return true;
	case PF_KEY_BROWSER_STOP:
	case PF_KEY_MEDIA_STOP:
		if (vs->display != NULL && df_display_state_is_playing_media(vs->display))
		{
			df_view_state_pause(vs);
		}
		return true;
	case PF_KEY_MEDIA_PLAY_PAUSE: df_view_state_play(vs); return true;
	case PF_KEY_MEDIA_PREV_TRACK: df_view_state_select_next(vs, false, primary, shift); return true;
	case PF_KEY_MEDIA_NEXT_TRACK: df_view_state_select_next(vs, true, primary, shift); return true;
	case UI_KEY_ENTER:
		if (!primary && !shift && df_view_state_enter(vs))
		{
			return true;
		}
		break;
	default: break;
	}

	if (alt)
	{
		return false;
	}

	const bool in_items = vs->view_mode == DF_VIEW_TYPE_ITEMS;
	const bool focus_only = in_items && primary && !shift;

	if (key == UI_KEY_LEFT)
	{
		if (focus_only)
		{
			df_view_state_focus_next(vs, false);
		}
		else
		{
			df_view_state_select_next(vs, false, primary, shift);
		}
		return true;
	}
	if (key == UI_KEY_RIGHT)
	{
		if (focus_only)
		{
			df_view_state_focus_next(vs, true);
		}
		else
		{
			df_view_state_select_next(vs, true, primary, shift);
		}
		return true;
	}
	if (key == UI_KEY_HOME)
	{
		if (focus_only)
		{
			df_view_state_focus_end(vs, false);
		}
		else
		{
			df_view_state_select_end(vs, false, primary, shift);
		}
		return true;
	}
	if (key == UI_KEY_END)
	{
		if (focus_only)
		{
			df_view_state_focus_end(vs, true);
		}
		else
		{
			df_view_state_select_end(vs, true, primary, shift);
		}
		return true;
	}

	if (!in_items)
	{
		return false;
	}
	if (key == UI_KEY_SPACE && primary && !shift)
	{
		df_view_state_toggle_focus(vs);
		return true;
	}
	if (key == UI_KEY_UP)
	{
		df_view_state_stop_slideshow(vs);
		df_view_items_line_up(primary, shift);
		df_frame_make_visible(vs->focus_key);
		return true;
	}
	if (key == UI_KEY_DOWN)
	{
		df_view_state_stop_slideshow(vs);
		df_view_items_line_down(primary, shift);
		df_frame_make_visible(vs->focus_key);
		return true;
	}
	return false;
}

static void (*test_view_key_probe)(uint16_t key) = NULL;

static uint32_t handle_window_key(const ui_input* in)
{
	df_view_state* vs = df_view_state_instance();
	const df_view_ops* ops = df_frame_view_ops(state.active_view);
	const uint16_t key = in->key;
	const uint16_t mods = in->mods;

	if (df_view_state_is_items_or_media_view(vs) && vs->display != NULL && df_display_state_is_running_c64(vs->display))
	{
		if (key == UI_KEY_ESCAPE)
		{
			if (df_view_state_escape(vs))
			{
				return UI_DONE;
			}
		}
		if (df_view_state_c64_key_down(vs, key, mods))
		{
			return UI_DONE;
		}
	}

	if (test_view_key_probe != NULL)
	{
		test_view_key_probe(key);
	}

	if (ops != NULL && ops->key_down != NULL && ops->key_down(vs, key, mods))
	{
		return UI_DONE;
	}

	if (key == UI_KEY_ENTER && mods == 0 && ask_to_run_task())
	{
		return UI_DONE;
	}

	if (key == UI_KEY_ESCAPE)
	{
		if (ops != NULL && ops->escape != NULL && ops->escape(vs))
		{
			return UI_DONE;
		}
		if (vs->view_mode != DF_VIEW_TYPE_ITEMS && vs->view_mode != DF_VIEW_TYPE_MEDIA)
		{
			if (ops != NULL && ops->exit != NULL)
			{
				ops->exit(vs);
			}
			return UI_DONE;
		}
		if (df_view_state_escape(vs))
		{
			return UI_DONE;
		}
	}

	if (df_view_state_is_items_or_media_view(vs) && handle_items_navigation_key_down(key, mods))
	{
		return UI_DONE;
	}

	const bool zoom_mode = df_view_state_is_items_or_media_view(vs) && vs->display != NULL &&
	                       df_display_state_is_zoom_mode(vs->display);
	if (zoom_mode && (mods & (UI_MOD_CTRL | UI_MOD_ALT)) == 0)
	{
		if ((mods & UI_MOD_SHIFT) == 0 && key == '0')
		{
			df_display_state_toggle_zoom_fit(vs->display);
			return UI_DONE;
		}
		if (key == UI_KEY_EQUALS || key == UI_KEY_ADD)
		{
			df_display_state_adjust_zoom_scale(vs->display, 1);
			return UI_DONE;
		}
		if ((mods & UI_MOD_SHIFT) == 0 && (key == UI_KEY_MINUS || key == UI_KEY_SUBTRACT))
		{
			df_display_state_adjust_zoom_scale(vs->display, -1);
			return UI_DONE;
		}
	}

	return UI_DEFAULT;
}

/* ---- Common view event handler ------------------------------------------------------------------------------- */

bool df_frame_can_exit(void)
{
	df_view_state* vs = df_view_state_instance();
	if (!df_view_state_is_items_or_media_view(vs) || vs->is_full_screen)
	{
		df_commands_run(DF_CMD_VIEW_CLOSE, 0);
		return false;
	}
	if (df_view_movie_ops.confirm_exit != NULL && !df_view_movie_ops.confirm_exit(vs))
	{
		return false;
	}
	remember_panel_widths();
	return true;
}

bool df_frame_edit_has_changes(void)
{
	return df_edit_view_has_changes();
}

static uint32_t handle_posted(const ui_posted* posted)
{
	if (posted->token == DF_POST_TOKEN_CALL)
	{
		df_async_deliver(posted->payload);
		return UI_DONE;
	}
	if (posted->token == DF_POST_TOKEN_INVALIDATE)
	{
		(void)sys_atomic_exchange_u32(&state.invalidate_posted, 0u);
		df_frame_complete_pending_events();
		return UI_DONE;
	}
	if (posted->token == DF_POST_TOKEN_LIST_COMPLETIONS)
	{
		df_toolbar_list_waiting_completions();
		return UI_DONE;
	}
	if (posted->token == DF_POST_TOKEN_OPEN_PENDING)
	{
		open_pending_instance_file_task(posted->payload);
		return UI_DONE;
	}
	return UI_DEFAULT;
}

static uint32_t handle_window_drop(const ui_event* e, ui_reply* reply)
{
	df_view_state* vs = df_view_state_instance();
	const df_view_ops* ops = df_frame_view_ops(state.active_view);

	if (e->type == UI_Q_DROP)
	{
		if (e->in.drop.paths.len > 0)
		{
			ui_reply_effect(reply, UI_EFFECT_LINK);
			return UI_ANSWERED;
		}
		return UI_DEFAULT;
	}

	if (e->type == UI_EV_DROP)
	{
		if (vs->view_mode == DF_VIEW_TYPE_MOVIE && ops != NULL && ops->drop_paths != NULL)
		{
			if (ops->drop_paths(vs, e->in.drop.paths, e->in.drop.at))
			{
				ui_reply_effect(reply, UI_EFFECT_COPY);
				return UI_ANSWERED;
			}
			return UI_DONE;
		}
		if (e->in.drop.paths.len > 0)
		{
			const dd_string first = e->in.drop.paths.p[0];
			(void)df_view_state_open_external_file(vs, first);
			ui_reply_effect(reply, UI_EFFECT_LINK);
			return UI_ANSWERED;
		}
	}
	return UI_DEFAULT;
}

static ui_theme task_theme(const ui_view* view)
{
	const ui_app_def* tables = view->window != NULL ? ui_window_tables(view->window) : NULL;
	ui_theme theme;
	if (tables != NULL && tables->theme != NULL)
	{
		ui_theme_resolve(tables->theme, &theme);
	}
	else
	{
		ui_theme_defaults(!pf_is_running() || pf_system_appearance().dark, &theme);
	}
	return theme;
}

bool df_frame_task_event(ui_view* view, const ui_event* e, df_view_type type)
{
	const bool metadata = type == DF_VIEW_TYPE_BATCH && df_batch_mode() == DF_BATCH_MODE_METADATA;
	if (e->via == UI_VIA_KEY && e->type == UI_EV_COMMIT && e->item == 0)
	{
		/* A field keeps Enter to commit, and still has the keyboard as it does; one losing it commits without. */
		const ui_def* field = ui_def_find(view, e->id);
		if (field != NULL && field->kind == UI_EDIT && field->style != UI_EDIT_MULTILINE)
		{
			const ui_edit_state* edit = ui_state(view, e->id);
			if (edit != NULL && (edit->control.live & UI_FOCUSED) != 0)
			{
				(void)ask_to_run_task();
			}
		}
	}
	if (e->via == UI_VIA_KEY && e->type == UI_EV_OPEN && ask_to_run_task())
	{
		return true;
	}
	if (e->type == UI_EV_PAINT)
	{
		const ui_def* d = ui_def_find(view, e->id);
		if (d == NULL || d->kind != UI_CANVAS || d->icon == 0)
		{
			return false;
		}
		const ui_paint_event* p = &e->in.paint;
		const draw_font_desc desc = {.family = DD_STR("FluentSystemIcons-Resizable"),
		                             .size = 30.0f * p->scale,
		                             .weight = 400};
		draw_font font = 0;
		if (p->text != NULL && draw_font_make(p->text, &desc, &font) == DD_OK)
		{
			const ui_theme theme = task_theme(view);
			const uint32_t ink = type == DF_VIEW_TYPE_OPTIONS || metadata ? UINT32_C(0xFFC7782D) : theme.text;
			df_draw_icon(p, &theme, font, d->icon, (ld_rectf){0, 0, d->width, d->height}, ui_color_draw(ink),
			             (draw_color){0});
		}
		return true;
	}
	if (e->type != UI_EV_OPENED && e->type != UI_EV_RESIZED && e->type != UI_EV_COMMIT)
	{
		return false;
	}
	if (view->def[0].kind != UI_SPLIT || (e->type == UI_EV_COMMIT && e->id != view->def[0].id))
	{
		return false;
	}
	/* The split stores a leading fraction; remember the trailing width in dips, even across window resizes. */
	const ui_theme theme = task_theme(view);
	/* A list's table lies in a dock, under its message. */
	const ui_def* const pane = &view->def[view->def[1].kind == UI_DOCK ? 2 : 1];
	const float rail = (float)((pane->flags & UI_SCROLL_SPLIT_RAIL) ? theme.metrics.scroll_bar
	                                                                : theme.metrics.splitter);
	const float room = view->bounds.width - rail;
	if (e->type == UI_EV_COMMIT)
	{
		if (room > 0.0f &&
		    df_settings_set_view_splitter(df_setting(), type, (int32_t)lround((double)room * (1.0 - e->in.number))))
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE);
		}
		return true;
	}
	ui_split_state* split = ui_state(view, view->def[0].id);
	if (room > 0.0f && split->dragging == 0)
	{
		const int32_t saved = df_settings_view_splitter(df_setting(), type);
		const float preferred = metadata ? fmaxf(360.0f, room * 0.6f) : 360.0f;
		const float width = saved > 0 ? (float)saved : preferred;
		const float least = fminf((float)view->def[0].min, room * 0.5f);
		split->position = 1.0f - df_clamp_f32(width, least, room - least) / room;
		ui_update(view, view->def[0].id);
	}
	return false;
}

uint32_t df_frame_common_event(ui_view* view, const ui_event* e, ui_reply* reply)
{
	switch (e->type)
	{
	case UI_EV_COMMAND:
	{
		df_view_state* vs = df_view_state_instance();
		if (df_view_state_is_items_or_media_view(vs) && vs->display != NULL &&
		    df_display_state_is_zoom_mode(vs->display) && !df_frame_runs_in_zoom_mode((df_command)e->id))
		{
			return UI_DONE;
		}
		if (test_command_probe != NULL)
		{
			test_command_probe((df_command)e->id);
			return UI_DONE;
		}
		if (df_commands_run((df_command)e->id, e->item))
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
			return UI_DONE;
		}
		return UI_DEFAULT;
	}

	case UI_Q_MENU:
		/* A menu of the tables opened over any view - the navigator's zoom menu over Items - has its dynamic sections
		   answered here, as the bars answer theirs. */
		if (e->in.value != 0 && df_commands_query_menu((uint32_t)e->in.value, e->item, reply))
		{
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_Q_CLOSE:
		if (view != mailbox_view())
		{
			return UI_DEFAULT;
		}
		ui_reply_bool(reply, df_frame_can_exit());
		return UI_ANSWERED;

	case UI_EV_POSTED: return handle_posted(&e->in.posted);

	case UI_EV_TIMER:
		if (e->id == DF_TIMER_TICK)
		{
			tick();
			return UI_DONE;
		}
		if (e->id == DF_TIMER_VIDEO)
		{
			present_video(df_view_state_instance(), df_av_now());
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_CANCEL:
	{
		/* Entries consume Escape. A cancelled drag or inline rename must not close the task. */
		const ui_def* field = view != NULL ? ui_def_find(view, e->id) : NULL;
		if (field != NULL && (field->kind == UI_EDIT || field->kind == UI_NUMBER) &&
		    !df_view_state_is_items_or_media_view(df_view_state_instance()) && view->window != NULL &&
		    (view == ui_window_view(view->window, DF_SLOT_CLIENT) ||
		     view == ui_window_view(view->window, DF_SLOT_EDIT_PANEL)))
		{
			return handle_window_key(&(ui_input){.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ESCAPE});
		}
		return UI_DEFAULT;
	}

	case UI_EV_KEY:
		if (e->in.input.kind == UI_IN_KEY_DOWN)
		{
			ui_window* w = view != NULL ? view->window : NULL;
			if (e->in.input.key == UI_KEY_ESCAPE && (e->in.input.mods & UI_MOD_ALT) == 0 && w != NULL &&
			    ui_window_focus(w) == view)
			{
				ui_view* client = ui_window_view(w, DF_SLOT_CLIENT);
				if (client != NULL &&
				    (view == ui_window_view(w, DF_SLOT_TITLE) || view == ui_window_view(w, DF_SLOT_STATUS) ||
				     view == ui_window_view(w, DF_SLOT_SIDEBAR) || view == ui_window_view(w, DF_SLOT_STRIP)))
				{
					ui_window_set_focus(w, client);
					return UI_DONE;
				}
			}
			return handle_window_key(&e->in.input);
		}
		return UI_DEFAULT;

	case UI_Q_DROP:
	case UI_EV_DROP: return handle_window_drop(e, reply);

	case UI_EV_CLOSED:
		if (view == mailbox_view())
		{
			set_mailbox_view(NULL);
			df_async_set_mailbox(NULL);
		}
		return UI_DEFAULT;

	default: return UI_DEFAULT;
	}
}

/* ---- System events ------------------------------------------------------------------------------------------- */

static void on_graphics_device_lost(void)
{
	df_frame_free_graphics_resources(false, false);
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
}

static void on_system_event(void* ctx, pf_system_event ev)
{
	(void)ctx;
	df_view_state* vs = df_view_state_instance();
	switch (ev)
	{
	case PF_SYS_DEVICES_CHANGED:
		state.has_burner_known = false;
		df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT |
		                         DF_VIEW_INVALID_SIDEBAR_DRIVES | DF_VIEW_INVALID_INDEX);
		break;
	case PF_SYS_OPTIONS_CHANGED: df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS); break;
	case PF_SYS_SCREENS_CHANGED: df_frame_invalidate_view(DF_VIEW_INVALID_VISUAL_OPTIONS); break;
	case PF_SYS_SCREEN_LOCKED: df_view_state_stop(vs); break;
	case PF_SYS_SUSPENDING:
		df_view_state_stop(vs);
		df_frame_save_options(false);
		break;
	case PF_SYS_RESUMED:
		df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_SIDEBAR |
		                         DF_VIEW_INVALID_INDEX | DF_VIEW_INVALID_SCREEN_SAVER);
		break;
	case PF_SYS_SESSION_ENDING: df_frame_save_options(false); break;
	case PF_SYS_GRAPHICS_DEVICE_LOST: on_graphics_device_lost(); break;
	case PF_SYS_SCREEN_UNLOCKED:
	case PF_SYS_CLIPBOARD_CHANGED:
	case PF_SYS_APPEARANCE_CHANGED: break;
	}
}

/* ---- Default folder & start_window --------------------------------------------------------------------------- */

void df_frame_open_default_folder(void)
{
	df_view_state* vs = df_view_state_instance();
	const df_command_line* cl = df_command_line_get();
	bool success = false;

	if (cl->selection[0] != '\0')
	{
		success = df_view_state_open_external_file(vs, df_cs(cl->selection));
	}
	else if (cl->folder_path[0] != '\0')
	{
		df_search s;
		df_search_init(&s);
		const df_item_selector sel = df_item_selector_make(df_cs(cl->folder_path), cl->folder_recursive,
		                                                   df_string_empty());
		(void)df_search_add_selector(&s, &sel);
		success = df_view_state_open(vs, &s, (dd_view_string){0});
	}

	if (!success && state.saved_current_search[0] != '\0')
	{
		df_search s;
		df_search_init(&s);
		if (df_search_parse(df_cs(state.saved_current_search), &s) == DD_OK && !df_search_is_empty(&s))
		{
			if (df_search_has_related(&s))
			{
				df_view_state_open_file(vs, s.related.path);
				success = true;
			}
			else
			{
				success = df_view_state_open(vs, &s, (dd_view_string){0});
			}
		}
	}

	if (!success)
	{
		char pic_buf[DF_PATH_CAP];
		dd_string pic_path = df_string_empty();
		if (sys_known_folder_path(SYS_KNOWN_PICTURES, dd_slice_of(pic_buf, sizeof pic_buf), &pic_path, NULL) == DD_OK &&
		    pic_path.len > 0)
		{
			df_search s;
			df_search_init(&s);
			const df_item_selector sel = df_item_selector_make(pic_path, false, df_string_empty());
			(void)df_search_add_selector(&s, &sel);
			(void)df_view_state_open(vs, &s, (dd_view_string){0});
		}
	}
}

dd_status df_frame_start_window(bool offscreen, dd_error* error)
{
	if (state.window_started)
	{
		return DD_OK;
	}

	const df_command_line* cl = df_command_line_get();
	const bool is_agent = cl->agent.session || cl->agent.tool.len > 0;

	{
		char cache_buf[DF_PATH_CAP];
		dd_string cache_folder = df_string_empty();
		if (df_app_cache_folder(dd_slice_of(cache_buf, sizeof cache_buf), &cache_folder) == DD_OK)
		{
			char lower_buf[DF_PATH_CAP];
			size_t lower_len = 0;
			dd_string lower = cache_folder;
			if (txt_lower_string(cache_folder, dd_slice_of(lower_buf, sizeof lower_buf), &lower_len) == DD_OK)
			{
				lower = dd_string_make((const uint8_t*)lower_buf, lower_len);
			}
			char hash_buf[128];
			const dd_string hash = df_to_sha256(lower, dd_slice_of(hash_buf, sizeof hash_buf));
			char lock_name[200];
			snprintf(lock_name, sizeof lock_name, "Diffractor.Profile.%.*s", (int)hash.len, (const char*)hash.p);

			bool already_running = false;
			const dd_status lst = sys_instance_lock_acquire(df_cs(lock_name), &state.profile_lock, &already_running,
			                                                error);
			if (is_agent && (lst != DD_OK || already_running))
			{
				if (already_running)
				{
					dd_fail(error, DD_EXISTS,
					        df_cs("Diffractor is already open with this profile. Close it, or start the session with "
					              "-profile:<folder> to keep one of its own."));
					return DD_EXISTS;
				}
				return lst != DD_OK ? lst : DD_ACCESS_DENIED;
			}
		}
	}

	sys_settings* store = df_settings_store();
	load_options(store);

	if (state.safe_start)
	{
		df_settings_reset_presentation();
	}
	df_frame_apply_run_settings();
	(void)df_text_languages(); /* Cache the installed choices before the window starts handling menu queries. */
	df_load_setting_language();

	df_index_state_init_item_index(&state.index);

	df_settings* s = df_setting();
	const bool root_created = store == NULL || sys_settings_root_created(store);
	if (df_should_seed_default_favorite_tags(s->favorite_tags_initialized, s->favorite_tags[0] == '\0', root_created))
	{
		df_text_copy(dd_slice_of(s->favorite_tags, sizeof s->favorite_tags), df_tt(DF_T_DEFAULT_FAVORITE_TAGS));
	}
	s->favorite_tags_initialized = true;

	df_commands_update_state();

	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = df_cs("Diffractor");
	desc.kind = PF_WINDOW_APP;
	desc.size = (ld_size){1280, 800};
	desc.flags = PF_WINDOW_ACCEPTS_DROPS | PF_WINDOW_DROP_IMAGES;
	if ((pf_capabilities() & PF_CAP_DRAWN_CAPTION) != 0)
	{
		desc.flags |= PF_WINDOW_DRAWN_CAPTION;
	}
	if (offscreen)
	{
		desc.flags |= PF_WINDOW_OFFSCREEN;
	}
	read_window_placement(store, &desc.placement);
	if (desc.placement.valid && desc.placement.maximised)
	{
		desc.flags |= PF_WINDOW_MAXIMISED;
	}

	dd_status st = pf_window_open(DF_WINDOW_MAIN, &desc);
	if (st != DD_OK)
	{
		if (error != NULL && error->text[0] == '\0')
		{
			dd_fail(error, st, df_tt(DF_T_ERROR_CREATE_WINDOW_FAILED));
		}
		return st;
	}

	ui_window* w = pf_window_ui(DF_WINDOW_MAIN);
	ui_window_set_slots(w, (ui_slot_list){main_slots, sizeof main_slots / sizeof main_slots[0]});
	ui_window_show_slot(w, DF_SLOT_SIDEBAR, s->show_sidebar);
	int32_t sidebar_width = s->sidebar.width;
	if (sidebar_width <= 0)
	{
		pf_window_info info;
		const float scale = pf_window_get(DF_WINDOW_MAIN, &info) == DD_OK ? (float)info.scale : 1.0f;
		sidebar_width = df_sidebar_preferred_width(pf_text_cache(), scale);
	}
	ui_window_set_slot_size(w, DF_SLOT_SIDEBAR, (float)sidebar_width);
	ui_window_set_slot_size(w, DF_SLOT_EDIT_PANEL, (float)df_settings_view_splitter(s, DF_VIEW_TYPE_EDIT));
	ui_window_set_slot_size(w, DF_SLOT_TOOLS, (float)df_settings_view_splitter(s, DF_VIEW_TYPE_FACES));
	state.sidebar_slot_width = (float)sidebar_width;

	df_view_state* vs = df_view_state_instance();
	vs->textures = pf_textures();

	st = ui_window_set_view(w, DF_SLOT_TITLE, df_toolbar_title_view(), df_toolbar_title_fn, vs);
	if (st == DD_OK)
	{
		st = ui_window_set_view(w, DF_SLOT_STATUS, df_toolbar_status_view(), df_toolbar_status_fn, vs);
	}
	if (st == DD_OK)
	{
		df_sidebar_init(vs);
		st = ui_window_set_view(w, DF_SLOT_SIDEBAR, df_sidebar_view(), df_sidebar_fn, vs);
	}
	if (st == DD_OK)
	{
		st = ui_window_set_view(w, DF_SLOT_STRIP, df_view_selector_view(), df_view_selector_fn, vs);
	}
	if (st == DD_OK)
	{
		st = ui_window_set_view(w, DF_SLOT_CLIENT, df_view_items_ops.view(), df_view_items_ops.fn, vs);
	}
	if (st != DD_OK)
	{
		(void)pf_window_close(DF_WINDOW_MAIN);
		return st;
	}

	set_mailbox_view(df_toolbar_title_view());
	df_async_set_mailbox(mailbox_view());
	start_database_and_index(s);
	df_av_player_start(state.player);
	(void)pf_system_listen(on_system_event, NULL);
	(void)ui_view_timer(mailbox_view(), DF_TIMER_TICK, DF_TICK_INTERVAL_MS);

	state.show_bars = true;
	state.active_view = DF_VIEW_TYPE_ITEMS;
	df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
	for (size_t i = 0; i < state.starting_media_filter_count; i++)
	{
		df_filter_add_group(&vs->filter, state.starting_media_filter[i]);
	}

	df_frame_open_default_folder();
	df_frame_invalidate_view(DF_VIEW_INVALID_ADDRESS | DF_VIEW_INVALID_SIDEBAR_DRIVES);

	const dd_status startup_status = df_async_post(DF_QUEUE_WORK, startup_work_task, df_bytes_empty());
	if (startup_status != DD_OK)
	{
		df_log(df_cs("startup work"), dd_status_name(startup_status));
	}

	if (s->sound_device[0] != '\0')
	{
		df_view_state_change_audio_device(vs, df_cs(s->sound_device));
	}

	df_view_state_set_group_order(vs, true, state.starting_group_order, true, state.starting_sort_order);
	df_frame_focus_view();

	state.window_started = true;
	state.instance_ready = true;
	publish_instance_state();
	sys_mutex_lock_exclusive(&state.instance_lock);
	const bool instance_file_pending = state.pending_instance_file[0] != '\0';
	sys_mutex_unlock_exclusive(&state.instance_lock);
	if (instance_file_pending)
	{
		open_pending_instance_file();
	}
	return DD_OK;
}

/* ---- av_player host callbacks -------------------------------------------------------------------------------- */

static void player_invalidate_view(void* ctx, uint32_t invalid)
{
	(void)ctx;
	df_frame_invalidate_view(invalid);
}

static void player_save_media_position(void* ctx, dd_string path, double position)
{
	(void)ctx;
	df_index_state_save_media_position(&state.index, path, position);
}

/* ---- Application start & stop -------------------------------------------------------------------------------- */

static bool is_path_absolute(dd_string p)
{
	if (p.len >= 3 && ((p.p[0] >= 'A' && p.p[0] <= 'Z') || (p.p[0] >= 'a' && p.p[0] <= 'z')) && p.p[1] == ':' &&
	    (p.p[2] == '\\' || p.p[2] == '/'))
	{
		return true;
	}
	if (p.len >= 2 && p.p[0] == '\\' && p.p[1] == '\\')
	{
		return true;
	}
	return p.len >= 1 && p.p[0] == '/';
}

static void df_app_step(void* ctx)
{
	(void)ctx;
	df_mcp_drain_jobs();
}

/* Told of a crash on the reporter's thread while the thread that crashed waits: it records what that thread had open so
   the next start skips it, and logs the crash. It waits on nothing for long - the crashed thread may hold any lock. */
static void df_on_crash(void* ctx, const sys_crash_info* info)
{
	(void)ctx;
	if (df_handling_crash_inc() == 1u)
	{
		df_flush_open_files_to_crash_files_list(info->thread);
		df_log_open_files_to_crash_files_list(info->thread);
		df_log(df_cs("df_on_crash"), df_cs("*** CRASH ***"));

		uint8_t ext_buf[16];
		const dd_string ext = df_last_loaded_type_get(dd_slice_of(ext_buf, sizeof ext_buf));
		if (ext.len > 0)
		{
			char msg[64];
			const int n = snprintf(msg, sizeof msg, "Last file type opened: %.*s", (int)ext.len, (const char*)ext.p);
			if (n > 0)
			{
				const size_t len = (size_t)n < sizeof msg ? (size_t)n : sizeof msg - 1u;
				df_log(df_cs("df_on_crash"), dd_string_make((const uint8_t*)msg, len));
			}
		}

#if defined(_WIN32)
		/* A Windows report has a minidump beside it unless the reporter gave up on writing one. */
		if (info->report.len > 0 && info->dump.len == 0)
		{
			df_log(df_cs("df_on_crash"), df_cs("no minidump was written"));
		}
#endif
	}
	(void)df_handling_crash_dec();
}

void df_app_config(pf_config* config, pf_app* app, df_app_test_fn* tests)
{
	memset(config, 0, sizeof *config);
	config->name = dd_string_cstr("Diffractor");
	config->app_id = dd_string_cstr("com.diffractor.Diffractor");
	config->alloc = df_alloc_for(DF_MEMORY_PLATFORM);
	config->ui = df_ui_app();
	config->agent = df_mcp_app();
	config->render = PF_RENDER_AUTO;
	config->data_place = PF_DATA_SYSTEM;
	config->fonts.icons = df_cs("FluentSystemIcons-Resizable");
	config->fonts.icon_font = df_resource_icon_font();
	/* A test run's crash is the runner's to report. A Store package's reaches its publisher through Windows Error
	   Reporting, so it writes no report, but is still told of the crash so the files that crashed are listed. */
	config->crash_reports = tests == NULL;
	config->crash_notify_only = df_store_build();
	config->crash_notify = df_on_crash;

	memset(app, 0, sizeof *app);
	app->start = df_app_start;
	app->step = df_app_step;
	app->stop = df_app_stop;
	g_tests = tests;
}

dd_status df_app_start(void* ctx, const pf_start* start)
{
	(void)ctx;
	memset(&state, 0, sizeof state);
	df_array_init(&state.folders_changed, sizeof(dd_string));
	df_work_progress_reports_init(&state.work_reports);

	df_perf_start();
	app_started_ms = df_now_ms();

	char ver_buf[128];
	df_log(df_cs("main"), df_format_version(false, dd_slice_of(ver_buf, sizeof ver_buf)));

	{
		const dd_string os_desc = pf_system_description();
		char sys_line[256];
		snprintf(sys_line, sizeof sys_line, "%.*s %s %s | %" PRIu32 " cores", (int)os_desc.len, (const char*)os_desc.p,
		         sizeof(void*) == 8 ? "64-bit" : "32-bit", df_debug_build() ? "debug" : "release", sys_cpu_count());
		df_log(df_cs("main"), df_cs(sys_line));
	}

	(void)df_crash_files();
	if (!df_store_build())
	{
		df_keep_crash_report_text();
	}

	df_command_line* cl = df_command_line_get();
	const dd_status cmd_status = df_command_line_parse_args(cl, start->args);
	if (cmd_status != DD_OK)
	{
		state.console_mode = true;
		df_log(df_cs("command line"), dd_status_name(cmd_status));
		(void)sys_console_write_text(SYS_STREAM_ERR, df_cs("Diffractor could not read its command line.\n"), NULL);
		pf_quit(2);
		return DD_OK;
	}

	/* A profile the command line names, itself or through a collection, that cannot be formed stops the start: the
	   default profile used in its place would take that run's settings, a collection's list of folders among them. */
	bool profile_named = cl->profile_folder[0] != '\0';
	if (cl->collection_folder[0] != '\0' && !profile_named)
	{
		profile_named = true;
		df_path_copy(dd_slice_of(cl->profile_folder, sizeof cl->profile_folder), df_cs(cl->collection_folder));
		size_t len = strlen(cl->profile_folder);
		while (len > 0 && (cl->profile_folder[len - 1] == '/' || cl->profile_folder[len - 1] == '\\'))
		{
			cl->profile_folder[--len] = '\0';
		}
		df_path_append(dd_slice_of(cl->profile_folder, sizeof cl->profile_folder), df_cs("-profile"));
	}

	bool profile_used = false;
	if (cl->profile_folder[0] != '\0')
	{
		const dd_string prof = df_cs(cl->profile_folder);
		if (is_path_absolute(prof))
		{
			profile_used = df_use_profile_folder(prof);
		}
		else
		{
			char cur_buf[DF_PATH_CAP];
			dd_string cur = df_string_empty();
			if (sys_folder_path(SYS_FOLDER_CURRENT, dd_slice_of(cur_buf, sizeof cur_buf), &cur, NULL) == DD_OK)
			{
				char joined[DF_PATH_CAP];
				const dd_string full = df_path_combine(cur, prof, dd_slice_of(joined, sizeof joined));
				if (full.len > 0)
				{
					profile_used = df_use_profile_folder(full);
				}
			}
		}
	}
	if (profile_named && !profile_used)
	{
		state.console_mode = true;
		df_log(df_cs("df_app_start"), df_cs("the profile folder named on the command line cannot be formed"));
		(void)sys_console_write_text(SYS_STREAM_ERR,
		                             df_cs("Diffractor cannot form the profile folder named on its command line.\n"),
		                             NULL);
		pf_quit(2);
		return DD_OK;
	}

	ui_agent_options agent_opts;
	memset(&agent_opts, 0, sizeof agent_opts);
	if (start->agent)
	{
		ui_agent_command_line_options(&cl->agent, &agent_opts);
		df_set_network_allowed(agent_opts.allow.network);
	}

	if (!df_store_build())
	{
		df_keep_crash_report_text();
	}

	/* The test program serves an agent's session (-mcp, -tool:) as the application does, so a session can be driven
	   with the test program's fault reports on stderr; else it runs its tests. */
	if (cl->console_test || (g_tests != NULL && !start->agent))
	{
		state.console_mode = true;
		if (g_tests == NULL)
		{
			(void)sys_console_write_text(SYS_STREAM_ERR,
			                             df_cs("Diffractor's tests are a program of their own: diffractor64-tests.\n"),
			                             NULL);
			pf_quit(2);
			return DD_OK;
		}
		const dd_string filter = df_cs(cl->test_filter);
		const dd_view_string filters = filter.len > 0 ? dd_view_string_make(&filter, 1) : dd_view_string_make(NULL, 0);
		const int code = g_tests(filters);
		pf_quit(code);
		return DD_OK;
	}

	if (cl->validate_po)
	{
		state.console_mode = true;
		const int code = (int)df_validate_po();
		pf_quit(code);
		return DD_OK;
	}

	df_settings_read();
	df_frame_apply_run_settings();

	if (!start->agent)
	{
		state.forwarded_launch = reuse_running_instance(true);
		if (state.forwarded_launch)
		{
			state.console_mode = true;
			pf_quit(0);
			return DD_OK;
		}

		sys_settings* store = pf_settings();
		uint32_t unsettled_starts = 0;
		if (store != NULL)
		{
			(void)sys_settings_get_u32(store, df_cs(""), df_cs("unsettled_starts"), &unsettled_starts);
		}
		const df_startup_history history = df_decide_startup(true, unsettled_starts);
		state.safe_start = history.safe_start;
		if (history.record && store != NULL)
		{
			sys_settings_set_u32(store, df_cs(""), df_cs("unsettled_starts"), history.next_unsettled);
		}
		if (state.safe_start)
		{
			char msg[128];
			snprintf(msg, sizeof msg, "%" PRIu32 " starts did not settle - reverting to safe presentation",
			         unsettled_starts);
			df_log(df_cs("df_app_start"), df_cs(msg));
			df_settings_reset_presentation();
		}

		apply_gpu_crash_guard();

		if (!df_store_build())
		{
			char data_buf[DF_PATH_CAP];
			dd_string data_folder = df_string_empty();
			dd_status read_status = pf_app_data_folder(dd_slice_of(data_buf, sizeof data_buf), &data_folder);
			if (read_status == DD_OK && data_folder.len > 0)
			{
				web_crash_reports reports = {0};
				read_status = df_read_crash_reports(data_folder, &reports);
				if (read_status == DD_OK)
				{
					const web_crash_policy policy = {
						.run_may_report = df_run_reports_to_diffractor(),
						.user_allows = df_setting()->send_crash_dumps,
					};
					// Startup merges reports before workers run, separately from the live crash handler.
					static df_crash_files_scratch report_scratch;
					df_collect_crash_reports(df_crash_files(), &reports, &policy, &report_scratch);
				}
			}
			if (read_status != DD_OK)
			{
				df_log(df_cs("reading crash reports"), dd_status_name(read_status));
			}
		}
	}

	/* The indexer skips these files for the rest of the session, so they are stated once rather than left as an
	   unexplained absence of metadata and thumbnails. */
	{
		const df_crash_files_db* crash_files = df_crash_files();
		const size_t skipped = df_crash_files_skipped_count(crash_files);
		if (skipped > 0)
		{
			char msg[160];
			snprintf(msg, sizeof msg, "skipping %zu file(s) that crashed a previous run of this release%s", skipped,
			         df_crash_files_is_full(crash_files) ? " - the crash list is full" : "");
			df_log(df_cs("df_app_start"), df_cs(msg));
		}
	}

	df_connect_yuv_latch();
	df_load_file_types();

	df_location_cache_init(&state.locations);
	df_index_state_init(&state.index, &state.locations);
	df_database_init(&state.db, &state.index);

	const df_av_host av_host = {.invalidate_view = player_invalidate_view, .ctx = NULL};
	state.player = df_av_player_create(av_host, player_save_media_position, NULL);

	/* The view state is made on first use - here, or earlier by the run settings for a collection's recent folders -
	   so it is bound to the index and player: initialised again, it would leak what it held and lose those folders. */
	df_view_state* vs = df_view_state_instance();
	df_view_state_bind(vs, &state.index, state.player);
	df_edit_view_state_init(&state.edit_view_state, vs);
	df_movie_view_state_init(&state.movie_view_state);

	dd_error err = {0};
	const dd_status async_st = df_async_start(&err);
	if (async_st != DD_OK)
	{
		df_log(df_cs("df_app_start"), df_cs(err.text));
		return async_st;
	}

	if (start->agent)
	{
		(void)pf_step_rate(60.0);
	}

	if (start->agent && agent_opts.presence == UI_AGENT_PRESENCE_NONE)
	{
		df_load_setting_language();
		return DD_OK;
	}

	const bool offscreen = start->agent && agent_opts.presence != UI_AGENT_PRESENCE_VISIBLE;
	return df_frame_start_window(offscreen, NULL);
}

void df_app_stop(void* ctx)
{
	(void)ctx;
	if (state.console_mode)
	{
		df_crash_files_shutdown();
		df_array_free(&state.folders_changed);
		df_intern_shutdown();
		return;
	}

	df_perf_note_memory();
	sys_atomic_store_u32(&state.closing, 1u);
	(void)df_cancel_begin(&state.index_cancel);
	df_mcp_cancel_jobs();
	/* A tutorial stops now, answering its call while the window and the view state it reports on still stand: left
	   to ui_agent_destroy's cancel, it would report on both after the teardown. */
	df_tutorial_cancel();
	state.instance_ready = false;
	sys_atomic_store_u32(&state.instance_takes_files, DF_INSTANCE_BUSY);
	sys_instance_receiver_stop(&state.instance_receiver);
	sys_instance_unlock(&state.profile_lock);

	(void)pf_system_listen(NULL, NULL);
	df_async_set_mailbox(NULL);

	(void)df_frame_finish_recording((dd_slice_u8){0});

	if (state.folder_watch != NULL)
	{
		sys_watch_close(state.folder_watch, df_alloc());
		state.folder_watch = NULL;
	}

	if (state.other_screen_shown)
	{
		(void)pf_window_close(DF_WINDOW_OTHER_SCREEN);
		state.other_screen_shown = false;
	}

	if (state.window_started)
	{
		df_frame_save_options(false);
	}

	sys_settings* store = pf_settings();
	if (store != NULL)
	{
		if (!sys_guard_failed(SYS_GUARD_GPU_RENDER))
		{
			sys_guard_set(store, SYS_GUARD_GPU_RENDER, false);
		}
		sys_guard_set(store, SYS_GUARD_HW_VIDEO_DECODE, false);
	}

	df_view_state* vs = df_view_state_instance();
	df_view_state_close(vs);
	df_location_cache_request_stop(&state.locations);
	df_dialogs_stop_web();
	/* The pool first, so no task it runs can post to a database queue that has stopped; then the database workers,
	   which write what is pending and close their databases on their own threads (database_stopping). */
	df_async_stop_pool();
	df_async_stop();
	df_map_osm_host_shutdown();
	df_command_status_discard_at_shutdown();
	df_mcp_end_jobs();
	df_selection_transfer_discard_at_shutdown();

	if (state.player != NULL)
	{
		df_av_player_stop(state.player);
		df_av_player_destroy(state.player);
		state.player = NULL;
	}

	if (state.faces_listed != NULL)
	{
		df_overview_release(state.faces_listed);
		state.faces_listed = NULL;
	}

	df_view_state_free(vs);
	df_movie_view_state_free(&state.movie_view_state);

	df_index_state_reset(&state.index);
	df_index_state_free(&state.index);
	df_database_destroy(&state.db);
	df_location_cache_free(&state.locations);
	df_location_cache_shutdown();

	df_spell_reset();
	df_search_auto_complete_reset();
	df_log_perf_summary();
	df_crash_files_shutdown();

	df_array_free(&state.folders_changed);
	df_settings_store_close();

	df_log(df_cs("main"), df_cs("exit"));
	df_intern_shutdown();
}

/* ---- Screen recording ---------------------------------------------------------------------------------------- */

static bool is_full_path_str(dd_string text)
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

static ld_point record_client_origin(void* ctx)
{
	const uint64_t wkey = (uint64_t)(uintptr_t)ctx;
	pf_window_info info;
	if (pf_window_get(wkey, &info) == DD_OK)
	{
		return (ld_point){info.bounds.left, info.bounds.top};
	}
	return (ld_point){0, 0};
}

static bool record_window_pointer(void* ctx, ld_point* out)
{
	const uint64_t wkey = (uint64_t)(uintptr_t)ctx;
	pf_pointer ptr;
	if (pf_window_pointer(wkey, &ptr) == DD_OK && ptr.inside)
	{
		if (out != NULL)
		{
			*out = ptr.at;
		}
		return true;
	}
	return false;
}

df_screen_recording* df_frame_recording(void)
{
	return state.recording;
}

dd_string df_frame_start_recording(const df_screen_recording_request* request, dd_slice_u8 out_error)
{
	if (state.recording != NULL)
	{
		return df_text_copy(out_error, df_cs("the window is already being recorded"));
	}
	if (request == NULL || !is_full_path_str(request->path))
	{
		char msg[DF_LINE_CAP];
		const dd_string path = request != NULL ? request->path : df_string_empty();
		const int n = snprintf(msg, sizeof msg, "give the full path of the movie to write: %.*s", (int)path.len,
		                       path.p != NULL ? (const char*)path.p : "");
		return df_text_copy(out_error, dd_string_make((const uint8_t*)msg, n > 0 ? (size_t)n : 0));
	}

	df_screen_recording_request launch = *request;
	if (launch.window == 0)
	{
		launch.window = DF_WINDOW_MAIN;
	}
	if (launch.client_origin == NULL)
	{
		launch.client_origin = record_client_origin;
		launch.client_origin_ctx = (void*)(uintptr_t)launch.window;
	}
	if (launch.window_pointer == NULL)
	{
		launch.window_pointer = record_window_pointer;
		launch.window_pointer_ctx = (void*)(uintptr_t)launch.window;
	}

	state.recording = df_start_screen_recording(&launch);
	if (state.recording == NULL)
	{
		return df_text_copy(out_error, df_cs("this platform cannot record its window"));
	}

	char log_msg[DF_PATH_CAP + 32];
	const int ln = snprintf(log_msg, sizeof log_msg, "Recording %.*s", (int)request->path.len,
	                        request->path.p != NULL ? (const char*)request->path.p : "");
	df_log(df_cs("df_frame_start_recording"), dd_string_make((const uint8_t*)log_msg, ln > 0 ? (size_t)ln : 0));
	return df_string_empty();
}

dd_string df_frame_finish_recording(dd_slice_u8 out_summary)
{
	if (state.recording == NULL)
	{
		return df_string_empty();
	}
	df_screen_recording_stop(state.recording);
	const dd_string summary = df_screen_recording_summary(state.recording, out_summary);
	df_screen_recording_destroy(state.recording);
	state.recording = NULL;
	df_log(df_cs("df_frame_finish_recording"), summary);
	return summary;
}

/* ---- P010 textures, invalidation, and test hooks ------------------------------------------------------------- */

bool df_render_p010_textures_enabled(void)
{
	return sys_atomic_load_u32(&g_p010_textures_disabled) == 0;
}

void df_render_set_p010_textures_enabled(bool enabled)
{
	sys_atomic_store_u32(&g_p010_textures_disabled, enabled ? 0u : 1u);
}

uint32_t df_frame_take_invalid_view(void)
{
	return sys_atomic_exchange_u32(&state.invalids, 0u);
}

uint32_t df_frame_full_screen_toggles(void)
{
	return state.full_screen_toggles;
}

uint32_t df_frame_unavailable_reports(void)
{
	return state.unavailable_reports;
}

void df_frame_set_delete_hook_for_tests(void (*fn)(void* ctx, const df_item_set* items), void* ctx)
{
	state.test_delete_hook = fn;
	state.test_delete_hook_ctx = ctx;
}

void df_frame_delete_items_unasked_for_tests(const df_item_set* items)
{
	const dd_allocator* alloc = df_alloc();
	df_delete_ctx* ctx = (df_delete_ctx*)alloc->alloc(alloc->ctx, sizeof *ctx);
	if (ctx == NULL)
	{
		return;
	}
	memset(ctx, 0, sizeof *ctx);
	df_item_set_init(&ctx->items);
	if (df_item_set_copy(&ctx->items, items) != DD_OK)
	{
		df_item_set_free(&ctx->items);
		alloc->free(alloc->ctx, ctx, sizeof *ctx);
		return;
	}
	execute_delete_items(ctx);
}

void df_set_test_can_open_search(bool (*fn)(void* ctx, const df_search* search), void* ctx)
{
	state.test_can_open_search = fn;
	state.test_can_open_search_ctx = ctx;
}

typedef struct df_send_crash_test_ctx
{
	const dd_block* block;
	web_crash_policy policy;
} df_send_crash_test_ctx;

static void send_crash_test_free(void* block)
{
	df_send_crash_test_ctx* ctx = (df_send_crash_test_ctx*)block;
	dd_block_free(ctx->block, df_alloc());
	dd_free(df_alloc(), ctx, sizeof *ctx);
}

static void send_crash_test_task(void* block)
{
	df_send_crash_test_ctx* ctx = (df_send_crash_test_ctx*)block;
	const sys_crash_report* report = sys_crash_report_of(ctx->block);
	if (report != NULL)
	{
		ctx->policy.online = web_is_online();
		web_crash_reports reports;
		memset(&reports, 0, sizeof reports);
		reports.p[0] = report;
		reports.len = 1;
		const web_crash_destination dest = df_crash_report_destination();
		size_t sent = 0;
		(void)web_crash_send(&reports, &ctx->policy, &dest, &sent, NULL);
	}
	send_crash_test_free(ctx);
}

static void copy_crash_test_dump(dd_string dmp_path)
{
	char exe_dir_buf[DF_PATH_CAP];
	dd_string exe_dir = df_string_empty();
	if (sys_folder_path(SYS_FOLDER_EXECUTABLE, dd_slice_of(exe_dir_buf, sizeof exe_dir_buf), &exe_dir, NULL) == DD_OK)
	{
		char test_dir_buf[DF_PATH_CAP];
		const dd_string test_dir = df_path_combine(exe_dir, df_cs("test"),
		                                           dd_slice_of(test_dir_buf, sizeof test_dir_buf));
		/* exe_dir's storage is free once test_dir is made, so the picture's path is made in it. */
		const dd_string jpg_path = df_path_combine(test_dir, df_cs("Test.jpg"),
		                                           dd_slice_of(exe_dir_buf, sizeof exe_dir_buf));
		uint8_t sc_buf[2048];
		dd_arena sc;
		dd_arena_init_growable_over(&sc, dd_slice_of(sc_buf, sizeof sc_buf), df_alloc(), 16384);
		sys_transfer_result tr = {0};
		(void)sys_copy_file(jpg_path, dmp_path, NULL, &sc, &tr, NULL);
		dd_arena_free(&sc);
	}
}

static void post_crash_test_report(dd_string report_path)
{
	uint8_t sc_buf[2048];
	dd_arena sc;
	dd_arena_init_growable_over(&sc, dd_slice_of(sc_buf, sizeof sc_buf), df_alloc(), 16384);
	dd_pack pack = {.alloc = df_alloc()};
	const dd_block* block = NULL;
	if (sys_crash_read(report_path, &sc, &pack, &block, NULL) == DD_OK && block != NULL)
	{
		df_send_crash_test_ctx* ctx = (df_send_crash_test_ctx*)dd_alloc(df_alloc(), sizeof *ctx);
		if (ctx == NULL)
		{
			dd_block_free(block, df_alloc());
		}
		else
		{
			ctx->block = block;
			ctx->policy = (web_crash_policy){.run_may_report = df_run_reports_to_diffractor(),
			                                 .user_allows = df_setting()->send_crash_dumps};
			/* Refused or dropped, the release frees the report unsent. */
			(void)df_async_post_owned(DF_QUEUE_CRASH_REPORTS, send_crash_test_task, ctx, send_crash_test_free);
		}
	}
	dd_arena_free(&sc);
}

typedef struct df_crash_test_buffers
{
	char text_buf[1024];
	char path_buf[DF_PATH_CAP];
	char report_buf[2048];
	char name_buf[128];
	char report_path_buf[DF_PATH_CAP];
	char dmp_path_buf[DF_PATH_CAP];
} df_crash_test_buffers;

/* The buffers are on the heap, not in the action's frame: a refused allocation sends nothing, as the test action cannot. */
static void send_crash_report_test(void)
{
	const dd_allocator* alloc = df_alloc();
	df_crash_test_buffers* b = (df_crash_test_buffers*)dd_alloc(alloc, sizeof *b);
	if (b == NULL)
	{
		return;
	}
	const int64_t now_s = (int64_t)((uint64_t)sys_utc_now() / 10000000ULL) - 11644473600LL;
	const dd_string text = df_crash_report_text(dd_slice_of(b->text_buf, sizeof b->text_buf));
	dd_string exe_path = df_string_empty();
	(void)sys_executable_path(dd_slice_of(b->path_buf, sizeof b->path_buf), &exe_path, NULL);
	const int rn = snprintf(b->report_buf, sizeof b->report_buf,
	                        "libdesktop crash report 1\napplication: %s\nexecutable: %.*s\nstarted: %" PRId64
	                        "\ntime: %" PRId64 "\nsignal: 0 TEST\nthread: %u\n-- text %zu\n%.*s\n-- end\n",
	                        "Diffractor", (int)exe_path.len, exe_path.p != NULL ? (const char*)exe_path.p : "",
	                        now_s - 60, now_s, (uint32_t)sys_thread_id(), text.len, (int)text.len,
	                        text.p != NULL ? (const char*)text.p : "");

	dd_string tmp_dir = df_string_empty();
	if (rn > 0 &&
	    sys_folder_path(SYS_FOLDER_TEMP, dd_slice_of(b->path_buf, sizeof b->path_buf), &tmp_dir, NULL) == DD_OK)
	{
		snprintf(b->name_buf, sizeof b->name_buf, "diffractor-crash-test-%" PRId64 ".txt", now_s);
		const dd_string report_path = df_path_combine(tmp_dir, df_cs(b->name_buf),
		                                              dd_slice_of(b->report_path_buf, sizeof b->report_path_buf));
		sys_file f = {0};
		const sys_open_mode open_mode = {.access = SYS_ACCESS_WRITE, .disposition = SYS_CREATE_ALWAYS};
		if (sys_file_open(report_path, open_mode, &f, NULL) == DD_OK)
		{
			size_t written = 0;
			const size_t report_len = (size_t)rn < sizeof b->report_buf ? (size_t)rn : sizeof b->report_buf - 1;
			(void)sys_file_write_at(&f, 0, dd_view_u8_make((const uint8_t*)b->report_buf, report_len), &written, NULL);
			sys_file_close(&f);
		}
		snprintf(b->name_buf, sizeof b->name_buf, "diffractor-crash-test-%" PRId64 ".dmp", now_s);
		const dd_string dmp_path = df_path_combine(tmp_dir, df_cs(b->name_buf),
		                                           dd_slice_of(b->dmp_path_buf, sizeof b->dmp_path_buf));
		copy_crash_test_dump(dmp_path);
		post_crash_test_report(report_path);
	}
	dd_free(alloc, b, sizeof *b);
}

void df_frame_run_test_action(dd_string action)
{
	if (dd_string_eq(action, df_cs("reset-graphics")))
	{
		/* What the application does when the platform reports its device lost; the platform's own part cannot be
		   forced from here. */
		on_graphics_device_lost();
	}
	else if (dd_string_eq(action, df_cs("crash")))
	{
		/* The write goes through an address the compiler cannot see is zero, so the fault is the one tested, not a
		   null the code names. */
		volatile uintptr_t address = 0;
		*(volatile int*)address = 19;
	}
	else if (dd_string_eq(action, df_cs("send-crash-report")))
	{
		send_crash_report_test();
	}
	else if (dd_string_eq(action, df_cs("new-version")))
	{
		df_settings* s = df_setting();
		s->force_available_version = true;
		s->min_show_update_day = 0;
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_APP_LAYOUT);
	}
}

/* ---- Headless frame tests ------------------------------------------------------------------------------------ */

typedef struct frame_test_host_ctx
{
	draw_text_host text_host;
	draw_text_cache* text_cache;
	dd_arena scratch;
	double now_sec;
	bool popup_shown;
	uint32_t popup_kind;
	uint32_t popup_key;
	ld_rect popup_bounds;
	uint32_t popup_opens;
	uint32_t last_cursor;
	uint32_t closes;
	float body_size;
} frame_test_host_ctx;

static dd_status frame_test_font(void* ctx, uint32_t face, float scale, uint32_t zoom, draw_font* out)
{
	frame_test_host_ctx* hc = (frame_test_host_ctx*)ctx;
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = df_cs("Test Sans");
	const float size = face == UI_FACE_BODY && hc->body_size > 0.0f ? hc->body_size : 13.0f;
	desc.size = size * (scale > 0.0f ? scale : 1.0f) * (float)(zoom > 0 ? zoom : 100) / 100.0f;
	desc.weight = 400;
	return draw_font_make(hc->text_cache, &desc, out);
}

static double frame_test_now(void* ctx)
{
	return ((frame_test_host_ctx*)ctx)->now_sec;
}

static void frame_test_invalidate(void* ctx, ui_window* w)
{
	(void)ctx;
	(void)w;
}

static void frame_test_wake(void* ctx, ui_window* w, double at)
{
	(void)ctx;
	(void)w;
	(void)at;
}

static dd_status frame_test_popup_open(void* ctx, ui_window* w, uint32_t popup, const ui_popup_desc* desc)
{
	(void)w;
	frame_test_host_ctx* hc = (frame_test_host_ctx*)ctx;
	hc->popup_shown = true;
	hc->popup_key = popup;
	hc->popup_kind = desc != NULL ? desc->kind : 0;
	hc->popup_bounds = desc != NULL ? desc->bounds : (ld_rect){0};
	++hc->popup_opens;
	return DD_OK;
}

static void frame_test_popup_move(void* ctx, ui_window* w, uint32_t popup, ld_rect bounds)
{
	(void)w;
	frame_test_host_ctx* hc = (frame_test_host_ctx*)ctx;
	if (hc->popup_key == popup)
	{
		hc->popup_bounds = bounds;
	}
}

static void frame_test_popup_close(void* ctx, ui_window* w, uint32_t popup)
{
	(void)w;
	frame_test_host_ctx* hc = (frame_test_host_ctx*)ctx;
	if (hc->popup_key == popup)
	{
		hc->popup_shown = false;
	}
}

static ld_rect frame_test_work_area(void* ctx, ui_window* w)
{
	(void)ctx;
	(void)w;
	return (ld_rect){0, 0, 1280, 800};
}

static dd_status frame_test_clipboard_set(void* ctx, dd_string text)
{
	(void)ctx;
	(void)text;
	return DD_OK;
}

static dd_status frame_test_clipboard_get(void* ctx, dd_slice_u8 out, size_t* len)
{
	(void)ctx;
	(void)out;
	*len = 0;
	return DD_NOT_FOUND;
}

static void frame_test_cursor(void* ctx, ui_window* w, uint32_t cursor)
{
	(void)w;
	((frame_test_host_ctx*)ctx)->last_cursor = cursor;
}

static void frame_test_ime(void* ctx, ui_window* w, uint32_t surface, ld_rect caret, bool on)
{
	(void)ctx;
	(void)w;
	(void)surface;
	(void)caret;
	(void)on;
}

static dd_status frame_test_format_time(void* ctx, int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len)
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

static void frame_test_window_command(void* ctx, ui_window* w, uint32_t command)
{
	(void)w;
	if (command == UI_CMD_CLOSE)
	{
		++((frame_test_host_ctx*)ctx)->closes;
	}
}

static uint32_t frame_test_window_state(void* ctx, ui_window* w)
{
	(void)ctx;
	(void)w;
	return UI_WINDOW_ACTIVE;
}

static bool frame_test_window_create(frame_test_host_ctx* hc, ui_host* host, ld_size size, float scale,
                                     ui_window** out_w, uint8_t** out_mem, size_t* out_mem_size)
{
	const dd_allocator* alloc = df_alloc();
	memset(hc, 0, sizeof *hc);
	hc->text_host = draw_test_host();
	draw_text_cache_config tc_cfg;
	memset(&tc_cfg, 0, sizeof tc_cfg);
	tc_cfg.fonts = 16;
	tc_cfg.entries = 64;
	tc_cfg.arena_bytes = 64 * 1024;
	tc_cfg.scratch_glyphs = 1024;
	tc_cfg.scratch_lines = 128;
	if (draw_text_cache_create(&hc->text_host, &tc_cfg, alloc, &hc->text_cache) != DD_OK)
	{
		return false;
	}
	dd_arena_init_growable(&hc->scratch, alloc, 16 * 1024);

	memset(host, 0, sizeof *host);
	host->ctx = hc;
	host->text = hc->text_cache;
	host->font = frame_test_font;
	host->now = frame_test_now;
	host->invalidate = frame_test_invalidate;
	host->wake = frame_test_wake;
	host->popup_open = frame_test_popup_open;
	host->popup_move = frame_test_popup_move;
	host->popup_close = frame_test_popup_close;
	host->work_area = frame_test_work_area;
	host->clipboard_set = frame_test_clipboard_set;
	host->clipboard_get = frame_test_clipboard_get;
	host->cursor = frame_test_cursor;
	host->ime = frame_test_ime;
	host->format_time = frame_test_format_time;
	host->window_command = frame_test_window_command;
	host->window_state = frame_test_window_state;

	ui_window_config cfg;
	memset(&cfg, 0, sizeof cfg);
	cfg.host = host;
	cfg.tables = df_ui_app();
	cfg.scratch = &hc->scratch;
	cfg.size = size;
	cfg.scale = scale;

	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)alloc->alloc(alloc->ctx, wsize);
	if (wmem == NULL)
	{
		dd_arena_free(&hc->scratch);
		draw_text_cache_destroy(hc->text_cache, alloc);
		return false;
	}
	if (ui_window_init(dd_slice_of(wmem, wsize), &cfg, out_w) != DD_OK)
	{
		alloc->free(alloc->ctx, wmem, wsize);
		dd_arena_free(&hc->scratch);
		draw_text_cache_destroy(hc->text_cache, alloc);
		return false;
	}
	ui_window_set_slots(*out_w, (ui_slot_list){main_slots, sizeof main_slots / sizeof main_slots[0]});
	*out_mem = wmem;
	*out_mem_size = wsize;
	return true;
}

static void frame_test_window_destroy(frame_test_host_ctx* hc, ui_window* w, uint8_t* wmem, size_t wsize)
{
	const dd_allocator* alloc = df_alloc();
	ui_window_close(w);
	alloc->free(alloc->ctx, wmem, wsize);
	dd_arena_free(&hc->scratch);
	draw_text_cache_destroy(hc->text_cache, alloc);
}

typedef struct frame_test_hover_view
{
	ui_view base;
	ui_button_state btn1;
	ui_button_state btn2;
} frame_test_hover_view;

static const ui_def frame_test_hover_def[] = {
	{.kind = UI_COLUMN, .children = 2, .pad = 8, .gap = 8},
	{.kind = UI_BUTTON,
     .style = UI_BUTTON_ICON,
     .id = 1,
     .width = 120,
     .height = 32,
     .state = offsetof(frame_test_hover_view, btn1),
     .command = DF_CMD_EXPLORE},
	{.kind = UI_BUTTON,
     .style = UI_BUTTON_ICON,
     .id = 2,
     .width = 120,
     .height = 32,
     .state = offsetof(frame_test_hover_view, btn2),
     .command = DF_CMD_FACES},
};

static uint32_t frame_test_noop_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)view;
	(void)e;
	(void)reply;
	return UI_DEFAULT;
}

static const ui_snapshot_node* frame_test_chrome_node(const ui_snapshot* snap, const ui_view* view, uint32_t id)
{
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
	for (size_t i = 0; i < nodes.len; ++i)
	{
		const ui_snapshot_node* n = &nodes.p[i];
		if (n->view == view->index && n->id == id && n->width > 0 && n->height > 0)
		{
			return n;
		}
	}
	return NULL;
}

static ld_point frame_test_chrome_centre(const ui_snapshot_node* n)
{
	return (ld_point){n->x + n->width / 2, n->y + n->height / 2};
}

static bool frame_test_chrome_icon_label(const ui_frame* frame, const ui_view* view, const ui_snapshot_node* button,
                                         uint32_t icon, dd_string label)
{
	int32_t icon_right = -1;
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
			const int32_t x = layer->bounds.left + cmd->p.text.origin.x;
			const int32_t y = layer->bounds.top + cmd->p.text.origin.y;
			if (x < button->x || x >= button->x + button->width || y < button->y || y >= button->y + button->height)
			{
				continue;
			}
			const draw_text_layout* layout = draw_list_layout(layer->list, cmd);
			if (layout == NULL)
			{
				continue;
			}
			const int32_t right = x + layout->extent.width;
			if (layout->glyphs.len == 1 && layout->glyphs.p[0].glyph == icon)
			{
				icon_right = right;
				continue;
			}
			size_t pos = 0;
			size_t glyph = 0;
			while (pos < label.len && glyph < layout->glyphs.len &&
			       layout->glyphs.p[glyph].glyph == txt_utf8_decode(label, pos))
			{
				pos = txt_utf8_next(label, pos);
				++glyph;
			}
			if (icon_right >= 0 && icon_right < x && pos == label.len && glyph == layout->glyphs.len &&
			    right <= button->x + button->width && right <= layer->clip.right)
			{
				return true;
			}
		}
	}
	return false;
}

bool df_frame_test_top_chrome(void)
{
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){2400, 900}, 1.5f, &w, &wmem, &wsize))
	{
		return false;
	}

	df_view_state* vs = df_view_state_instance();
	ui_view* title = df_toolbar_title_view();
	ui_view* status = df_toolbar_status_view();
	ui_frame frame;
	const dd_allocator* alloc = df_alloc();
	dd_pack pack = {.alloc = alloc};
	const ui_snapshot* snap = NULL;
	const bool attached = ui_window_set_view(w, DF_SLOT_TITLE, title, df_toolbar_title_fn, vs) == DD_OK &&
	                      ui_window_set_view(w, DF_SLOT_STATUS, status, df_toolbar_status_fn, vs) == DD_OK;
	/* The command table, the pending invalidations and the mailbox are the process's, and every later case reads them:
	   the hook leaves them as it found them. Its posts go to a window it closes, which never hears them. */
	const ui_app_def* tables = df_ui_app();
	uint8_t saved_states[DF_COMMAND_COUNT];
	memcpy(saved_states, tables->command_states, tables->command_count);
	const uint32_t saved_invalids = sys_atomic_load_u32(&state.invalids);
	const uint32_t saved_posted = sys_atomic_load_u32(&state.invalidate_posted);
	ui_view* saved_mailbox = mailbox_view();
	set_mailbox_view(title);
	bool items_ok = false;
	bool task_ok = false;
	bool more_ok = false;
	bool history_ok = false;
	bool exit_ok = false;
	if (attached)
	{
		const bool make_movie = state.movie_view_state.project == NULL;
		if (make_movie)
		{
			df_movie_view_state_init(&state.movie_view_state);
		}
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
		df_commands_update_state();
		df_toolbar_sync(vs);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		if (ui_window_snapshot(w, &pack, &snap) == DD_OK)
		{
			const ui_snapshot_node* address = frame_test_chrome_node(snap, title, DF_TITLE_ADDRESS);
			const ui_snapshot_node* back = frame_test_chrome_node(snap, title, DF_TITLE_BACK);
			const ui_snapshot_node* menu = frame_test_chrome_node(snap, title, DF_TITLE_MENU);
			const ui_snapshot_node* maximise = frame_test_chrome_node(snap, title, DF_TITLE_MAXIMISE);
			const ui_snapshot_node* quit = frame_test_chrome_node(snap, title, DF_TITLE_CLOSE);
			items_ok = address != NULL && back != NULL && menu != NULL && maximise != NULL && quit != NULL &&
			           back->x < address->x && address->x + address->width < menu->x &&
			           abs(frame_test_chrome_centre(address).x - 1200) <= 30 &&
			           ui_window_hit(w, frame_test_chrome_centre(address)) == UI_HIT_CLIENT &&
			           ui_window_hit(w, frame_test_chrome_centre(back)) == UI_HIT_CLIENT &&
			           ui_window_hit(w, frame_test_chrome_centre(maximise)) == UI_HIT_MAXIMISE &&
			           ui_window_hit(w, frame_test_chrome_centre(quit)) == UI_HIT_CLOSE &&
			           frame_test_chrome_node(snap, title, DF_TITLE_CLOSE_VIEW) == NULL &&
			           ui_window_hit(w, (ld_point){address->x - 4, address->y + address->height / 2}) == UI_HIT_CAPTION;
			dd_block_free(&snap->block, alloc);
		}
		s_test_window = w;
		const dd_status exit_status = ui_command_run(w, DF_CMD_EXIT, 0, UI_VIA_NONE);
		s_test_window = NULL;
		exit_ok = exit_status == DD_OK && hc.closes == 1;

		const ld_size narrow = {480, 900};
		ui_window_resize(w, narrow, 1.5f);
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_OPTIONS);
		df_commands_update_state();
		df_toolbar_sync(vs);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		if (ui_window_snapshot(w, &pack, &snap) == DD_OK)
		{
			const ui_snapshot_node* close = frame_test_chrome_node(snap, title, DF_TITLE_CLOSE_VIEW);
			const ui_snapshot_node* more = frame_test_chrome_node(snap, status, DF_STATUS_MORE);
			const ui_snapshot_node* save = frame_test_chrome_node(snap, status, DF_STATUS_BOTTOM_BUTTON);
			task_ok = close != NULL && more != NULL && save != NULL && save->x >= more->x + more->width &&
			          frame_test_chrome_node(snap, title, DF_TITLE_ADDRESS) == NULL &&
			          frame_test_chrome_node(snap, title, DF_TITLE_CLOSE) == NULL &&
			          close->command == DF_CMD_VIEW_CLOSE && !df_command_enabled(DF_CMD_EXIT) &&
			          ui_window_hit(w, frame_test_chrome_centre(close)) == UI_HIT_CLIENT &&
			          frame_test_chrome_icon_label(&frame, title, close, DF_ICON_BACK,
			                                       df_command_toolbar_text(DF_CMD_VIEW_CLOSE)) &&
			          frame_test_chrome_icon_label(&frame, status, save, DF_ICON_SAVE,
			                                       df_command_toolbar_text(DF_CMD_OPTIONS_SAVE));
			if (more != NULL)
			{
				const ld_point at = frame_test_chrome_centre(more);
				ui_input click = {.kind = UI_IN_POINTER_DOWN,
				                  .button = UI_POINTER_LEFT,
				                  .clicks = 1,
				                  .at = {(float)at.x, (float)at.y}};
				(void)ui_window_input(w, &click);
				click.kind = UI_IN_POINTER_UP;
				(void)ui_window_input(w, &click);
			}
			dd_block_free(&snap->block, alloc);
		}
		(void)ui_window_frame(w, &hc.scratch, &frame);
		if (ui_window_snapshot(w, &pack, &snap) == DD_OK)
		{
			const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
			bool help = false;
			bool cancel = false;
			for (size_t i = 0; i < nodes.len; ++i)
			{
				const ui_snapshot_node* n = &nodes.p[i];
				if (n->role == UI_ROLE_MENU_ITEM)
				{
					help |= n->command == DF_CMD_OPTIONS_HELP;
					cancel |= n->command == DF_CMD_OPTIONS_CANCEL;
				}
			}
			more_ok = help && cancel;
			dd_block_free(&snap->block, alloc);
		}
		const ui_input escape = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ESCAPE};
		(void)ui_window_input(w, &escape);
		task_ok = task_ok && !ui_window_may_close(w) && vs->view_mode == DF_VIEW_TYPE_ITEMS && ui_window_may_close(w);
		const df_view_type history_views[] = {DF_VIEW_TYPE_EXPLORE, DF_VIEW_TYPE_FACES,  DF_VIEW_TYPE_EDIT,
		                                      DF_VIEW_TYPE_RENAME,  DF_VIEW_TYPE_BATCH,  DF_VIEW_TYPE_IMPORT,
		                                      DF_VIEW_TYPE_SYNC,    DF_VIEW_TYPE_LOCATE, DF_VIEW_TYPE_TAGS,
		                                      DF_VIEW_TYPE_MOVIE};
		hc.body_size = 32.0f;
		history_ok = true;
		for (size_t i = 0; i < sizeof history_views / sizeof history_views[0]; ++i)
		{
			df_view_state_set_view_mode(vs, history_views[i]);
			df_commands_update_state();
			df_toolbar_sync(vs);
			(void)ui_window_frame(w, &hc.scratch, &frame);
			if (ui_window_snapshot(w, &pack, &snap) != DD_OK)
			{
				history_ok = false;
				continue;
			}
			const ui_snapshot_node* close = frame_test_chrome_node(snap, title, DF_TITLE_CLOSE_VIEW);
			const ui_snapshot_node* maximise = frame_test_chrome_node(snap, title, DF_TITLE_MAXIMISE);
			const ui_snapshot_node* label = frame_test_chrome_node(snap, title, DF_TITLE_VIEW_TITLE);
			const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
			size_t exits = 0;
			for (size_t j = 0; j < nodes.len; ++j)
			{
				const ui_snapshot_node* n = &nodes.p[j];
				if (n->width > 0 && n->height > 0 && (n->view == title->index || n->view == status->index) &&
				    (n->command == DF_CMD_VIEW_CLOSE || n->command == DF_CMD_BROWSE_BACK || n->command == UI_CMD_CLOSE))
				{
					++exits;
				}
			}
			history_ok &= label != NULL && label->width > 0 && maximise != NULL &&
			              label->x + label->width <= maximise->x &&
			              frame_test_chrome_node(snap, title, DF_TITLE_ADDRESS) == NULL &&
			              frame_test_chrome_node(snap, status, DF_STATUS_ITEM_FILTER) == NULL && exits == 1 &&
			              close != NULL && close->command == DF_CMD_VIEW_CLOSE &&
			              close->x >= maximise->x + maximise->width && close->x + close->width <= narrow.width &&
			              ui_window_hit(w, frame_test_chrome_centre(close)) == UI_HIT_CLIENT &&
			              frame_test_chrome_icon_label(&frame, title, close, DF_ICON_BACK,
			                                           df_command_toolbar_text(DF_CMD_VIEW_CLOSE));
			dd_block_free(&snap->block, alloc);
		}
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
		df_locate_view_reset();
		df_edit_view_reset();
		if (make_movie)
		{
			df_movie_view_state_free(&state.movie_view_state);
		}
	}
	set_mailbox_view(saved_mailbox);
	sys_atomic_store_u32(&state.invalids, saved_invalids);
	sys_atomic_store_u32(&state.invalidate_posted, saved_posted);
	memcpy(tables->command_states, saved_states, tables->command_count);
	frame_test_window_destroy(&hc, w, wmem, wsize);
	return items_ok && task_ok && more_ok && history_ok && exit_ok;
}

static bool frame_test_preview_accent(const ui_frame* frame, const ui_view* status, const ui_snapshot_node* button,
                                      ui_color accent)
{
	for (size_t i = 0; i < frame->layer_count; ++i)
	{
		const ui_layer* layer = &frame->layers[i];
		if (layer->key != status->layer || layer->list == NULL)
		{
			continue;
		}
		const draw_cmd_view commands = draw_list_commands(layer->list);
		for (size_t j = 0; j < commands.len; ++j)
		{
			const draw_cmd* cmd = &commands.p[j];
			if (cmd->op == DRAW_OP_FILL_ROUNDED_RECT && draw_color_to_color32(cmd->p.rect.colour) == accent)
			{
				const ld_rect r = cmd->p.rect.rect;
				const ld_point c = frame_test_chrome_centre(button);
				if (r.left + layer->bounds.left <= c.x && r.right + layer->bounds.left > c.x &&
				    r.top + layer->bounds.top <= c.y && r.bottom + layer->bounds.top > c.y)
				{
					return true;
				}
			}
		}
	}
	return false;
}

df_photo_edit_test_layout df_frame_test_photo_edit_layout(void)
{
	df_photo_edit_test_layout result = {0};
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){1500, 1000}, 1.5f, &w, &wmem, &wsize))
	{
		return result;
	}
	df_view_state* vs = df_view_state_instance();
	const df_view_type previous = vs->view_mode;
	ui_view* status = df_toolbar_status_view();
	ui_view* edit = df_view_edit_ops.view();
	ui_view* strip = df_view_selector_view();
	ui_view* panel = df_edit_panel_view();
	uint8_t* preview_state = &df_ui_app()->command_states[DF_CMD_EDIT_ITEM_PREVIEW - 1];
	const uint8_t saved_state = *preview_state;
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	ui_window_set_theme(w, &theme);
	const bool attached = ui_window_set_view(w, DF_SLOT_STATUS, status, df_toolbar_status_fn, vs) == DD_OK &&
	                      ui_window_set_view(w, DF_SLOT_CLIENT, edit, df_view_edit_ops.fn, vs) == DD_OK &&
	                      ui_window_set_view(w, DF_SLOT_STRIP, strip, df_view_selector_fn, vs) == DD_OK &&
	                      frame_show_edit_panel_on(w, vs, true) == DD_OK;
	if (attached)
	{
		ui_window_show_slot(w, DF_SLOT_SIDEBAR, false);
		ui_window_show_slot(w, DF_SLOT_STRIP, true);
		vs->view_mode = DF_VIEW_TYPE_ITEMS;
		df_toolbar_sync(vs);
		vs->view_mode = DF_VIEW_TYPE_EDIT;
		ui_frame frame;
		dd_pack pack = {.alloc = df_alloc()};
		const ui_snapshot* snap = NULL;
		uint32_t quality_id = 0;
		for (int32_t checked = 0; checked <= 1; ++checked)
		{
			*preview_state = checked ? UI_COMMAND_CHECKED : 0;
			df_toolbar_sync(vs);
			(void)ui_window_frame(w, &hc.scratch, &frame);
			if (ui_window_snapshot(w, &pack, &snap) == DD_OK)
			{
				const ui_snapshot_node* preview = frame_test_chrome_node(snap, status, DF_STATUS_EDIT_PREVIEW);
				const ui_snapshot_node* save = frame_test_chrome_node(snap, status, DF_STATUS_BOTTOM_BUTTON);
				const ui_snapshot_node* quality_label = NULL;
				const ui_snapshot_node* quality_slider = NULL;
				const ui_snapshot_node* quality_number = NULL;
				const dd_string quality_name = df_tt(DF_T_OPTIONS_JPEG_QUALITY);
				const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
				for (size_t i = 0; i < nodes.len; ++i)
				{
					const ui_snapshot_node* node = &nodes.p[i];
					if (node->view != panel->index || !dd_string_eq(ui_snapshot_string(snap, node->name), quality_name))
					{
						continue;
					}
					if (node->role == UI_ROLE_SLIDER)
					{
						quality_slider = node;
						quality_id = node->id;
					}
					else if (node->role == UI_ROLE_SPIN_BOX)
					{
						quality_number = node;
					}
					else if (node->kind == UI_LABEL)
					{
						quality_label = node;
					}
				}
				result.quality_row = quality_label != NULL && quality_slider != NULL && quality_number != NULL &&
				                     quality_label->parent == quality_slider->parent &&
				                     quality_slider->parent == quality_number->parent &&
				                     quality_label->x + quality_label->width <= quality_slider->x &&
				                     quality_slider->x + quality_slider->width <= quality_number->x &&
				                     quality_label->y < quality_number->y + quality_number->height &&
				                     quality_label->y + quality_label->height > quality_number->y;
				if (result.quality_row && (size_t)quality_label->parent < nodes.len)
				{
					const ui_snapshot_node* const quality_row = &nodes.p[quality_label->parent];
					const float scale = panel->scale;
					const int32_t inset = (int32_t)lround(8.0 * (double)scale);
					const int32_t panel_left = (int32_t)lround((double)panel->bounds.x * (double)scale);
					const int32_t panel_right = panel_left +
					                            (int32_t)lround((double)panel->bounds.width * (double)scale);
					result.quality_row = quality_row->x == panel_left + inset &&
					                     quality_row->x + quality_row->width == panel_right - inset;
				}
				const bool matches = save != NULL && preview != NULL && preview->command == DF_CMD_EDIT_ITEM_PREVIEW &&
				                     ((preview->state & UI_STATE_CHECKED) != 0) == (checked != 0) &&
				                     frame_test_preview_accent(&frame, status, preview, theme.accent) == (checked != 0);
				if (checked)
				{
					result.checked_preview = matches;
				}
				else
				{
					result.unchecked_preview = matches;
				}
				dd_block_free(&snap->block, df_alloc());
			}
		}
		result.split_layout = strip->bounds.width > 0.0f && strip->bounds.width == edit->bounds.width &&
		                      strip->bounds.x == edit->bounds.x &&
		                      panel->bounds.x == edit->bounds.x + edit->bounds.width + theme.metrics.splitter &&
		                      panel->bounds.y == edit->bounds.y && panel->bounds.height > edit->bounds.height &&
		                      fabsf(panel->bounds.y + panel->bounds.height - strip->bounds.y - strip->bounds.height) <
		                          0.1f;

		const ld_size narrow = {480, 1000};
		ui_window_resize(w, narrow, 1.5f);
		(void)ui_reveal(panel, quality_id, 0);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		if (ui_window_snapshot(w, &pack, &snap) == DD_OK)
		{
			const ui_snapshot_node* more = frame_test_chrome_node(snap, status, DF_STATUS_MORE);
			const ui_snapshot_node* quality_label = NULL;
			const ui_snapshot_node* quality_slider = NULL;
			const ui_snapshot_node* quality_number = NULL;
			const dd_string quality_name = df_tt(DF_T_OPTIONS_JPEG_QUALITY);
			const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
			for (size_t i = 0; i < nodes.len; ++i)
			{
				const ui_snapshot_node* node = &nodes.p[i];
				if (node->view == status->index && node->id == DF_STATUS_BOTTOM_BUTTON && more != NULL &&
				    node->x >= more->x + more->width && node->x + node->width <= narrow.width &&
				    frame_test_chrome_icon_label(&frame, status, node, DF_ICON_SAVE, df_cs("Save & close")))
				{
					result.narrow_save = true;
				}
				if (node->view == panel->index && dd_string_eq(ui_snapshot_string(snap, node->name), quality_name))
				{
					if (node->role == UI_ROLE_SLIDER)
					{
						quality_slider = node;
					}
					else if (node->role == UI_ROLE_SPIN_BOX)
					{
						quality_number = node;
					}
					else if (node->kind == UI_LABEL)
					{
						quality_label = node;
					}
				}
			}
			if (quality_label != NULL && quality_slider != NULL && quality_number != NULL &&
			    quality_label->parent == quality_slider->parent && quality_slider->parent == quality_number->parent &&
			    (size_t)quality_label->parent < nodes.len)
			{
				const ui_snapshot_node* const row = &nodes.p[quality_label->parent];
				result.quality_wrapped = quality_label->y + quality_label->height <= quality_slider->y &&
				                         quality_slider->y == quality_number->y && quality_slider->x == row->x &&
				                         quality_label->height < quality_slider->height;
			}
			dd_block_free(&snap->block, df_alloc());
		}
		if (frame_show_edit_panel_on(w, vs, false) == DD_OK)
		{
			(void)ui_window_frame(w, &hc.scratch, &frame);
			result.strip_restored = strip->bounds.width > 0.0f && strip->bounds.width == status->bounds.width;
		}
	}
	*preview_state = saved_state;
	vs->view_mode = previous;
	df_toolbar_sync(vs);
	frame_test_window_destroy(&hc, w, wmem, wsize);
	return result;
}

df_frame_bars_shown df_frame_test_bars(void)
{
	df_frame_bars_shown shown = {false, false, false};
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){1200, 800}, 1.0f, &w, &wmem, &wsize))
	{
		return shown;
	}

	/* The frame's view and bars, and the invalidations the bars post, are the process's: the hook puts them back. */
	const df_view_state* vs = df_view_state_instance();
	const uint32_t saved_invalids = sys_atomic_load_u32(&state.invalids);
	const uint32_t saved_posted = sys_atomic_load_u32(&state.invalidate_posted);
	const df_view_type saved_view = state.active_view;
	const bool saved_bars = state.show_bars;
	state.active_view = vs->view_mode;
	frame_show_bars_on(w, vs);
	shown.title = ui_window_slot_shown(w, DF_SLOT_TITLE);
	shown.status = ui_window_slot_shown(w, DF_SLOT_STATUS);
	shown.sidebar = ui_window_slot_shown(w, DF_SLOT_SIDEBAR);
	state.active_view = saved_view;
	state.show_bars = saved_bars;
	sys_atomic_store_u32(&state.invalids, saved_invalids);
	sys_atomic_store_u32(&state.invalidate_posted, saved_posted);
	frame_test_window_destroy(&hc, w, wmem, wsize);
	return shown;
}

bool df_frame_test_shortcut_hints(struct dd_test* t)
{
	(void)t;
	const ui_app_def* tables = df_ui_app();
	const ui_command* exp_cmd = ui_app_command(tables, DF_CMD_EXPLORE);
	const ui_command* fac_cmd = ui_app_command(tables, DF_CMD_FACES);
	const ui_command* exit_cmd = ui_app_command(tables, DF_CMD_EXIT);
	if (exp_cmd == NULL || fac_cmd == NULL || exit_cmd == NULL)
	{
		return false;
	}
	uint8_t kbuf[64];
	const dd_string exp_key = ui_command_keys_text(exp_cmd, dd_slice_of(kbuf, sizeof kbuf));
	if (exp_key.len == 0)
	{
		return false;
	}
	const dd_string fac_key = ui_command_keys_text(fac_cmd, dd_slice_of(kbuf, sizeof kbuf));
	if (fac_key.len == 0)
	{
		return false;
	}

	df_view_state* vs = df_view_state_instance();
	const bool saved_fs = vs->is_full_screen;
	vs->is_full_screen = false;
	const bool normal_ok = !df_frame_is_full_screen();
	vs->is_full_screen = true;
	const bool fs_ok = df_frame_is_full_screen();
	vs->is_full_screen = saved_fs;
	return normal_ok && fs_ok;
}

df_bubble_screen_result df_frame_test_bubble_screen_coordinates_detail(void)
{
	df_bubble_screen_result res = {true, true, true, true, true, true};
	const float scales[2] = {1.0f, 2.0f};
	bool first_hover = true;

	for (size_t si = 0; si < 2; ++si)
	{
		frame_test_host_ctx hc;
		ui_host host;
		ui_window* w = NULL;
		uint8_t* wmem = NULL;
		size_t wsize = 0;
		if (!frame_test_window_create(&hc, &host, (ld_size){1000, 800}, scales[si], &w, &wmem, &wsize))
		{
			return (df_bubble_screen_result){false, false, false, false, false, false};
		}

		frame_test_hover_view title_v;
		memset(&title_v, 0, sizeof title_v);
		title_v.base.def = frame_test_hover_def;
		title_v.base.count = sizeof frame_test_hover_def / sizeof frame_test_hover_def[0];
		title_v.base.size = sizeof title_v;

		frame_test_hover_view status_v;
		memset(&status_v, 0, sizeof status_v);
		status_v.base.def = frame_test_hover_def;
		status_v.base.count = sizeof frame_test_hover_def / sizeof frame_test_hover_def[0];
		status_v.base.size = sizeof status_v;

		frame_test_hover_view client_v;
		memset(&client_v, 0, sizeof client_v);
		client_v.base.def = frame_test_hover_def;
		client_v.base.count = sizeof frame_test_hover_def / sizeof frame_test_hover_def[0];
		client_v.base.size = sizeof client_v;

		(void)ui_window_set_view(w, DF_SLOT_TITLE, &title_v.base, frame_test_noop_fn, NULL);
		(void)ui_window_set_view(w, DF_SLOT_STATUS, &status_v.base, frame_test_noop_fn, NULL);
		(void)ui_window_set_view(w, DF_SLOT_CLIENT, &client_v.base, frame_test_noop_fn, NULL);

		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);

		/* Client view hover */
		const float cx = (client_v.base.bounds.x + 30.0f) * scales[si];
		const float cy = (client_v.base.bounds.y + 20.0f) * scales[si];
		ui_input move = {.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = {cx, cy}, .time = 0.0};
		(void)ui_window_input(w, &move);
		ui_window_tick(w, 0.0);
		if (first_hover)
		{
			res.waits_half_second = !hc.popup_shown;
			first_hover = false;
		}
		hc.now_sec = 1.0;
		ui_window_tick(w, hc.now_sec);
		if (!hc.popup_shown || hc.popup_bounds.top < (int32_t)(client_v.base.bounds.y * scales[si]))
		{
			res.gesture_converted = false;
			res.popup_received_screen = false;
		}
		if (client_v.base.bounds.y <= 0.0f)
		{
			res.hover_in_client = false;
		}

		/* Title-bar hover */
		const float tx = (title_v.base.bounds.x + 30.0f) * scales[si];
		const float ty = (title_v.base.bounds.y + 20.0f) * scales[si];
		ui_input tmove = {.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = {tx, ty}, .time = 1.5};
		(void)ui_window_input(w, &tmove);
		hc.now_sec = 2.5;
		ui_window_tick(w, hc.now_sec);
		if (!hc.popup_shown || hc.popup_bounds.top >= (int32_t)(client_v.base.bounds.y * scales[si]))
		{
			res.title_converted = false;
		}

		/* Status-bar hover */
		const float sx = (status_v.base.bounds.x + 30.0f) * scales[si];
		const float sy = (status_v.base.bounds.y + 20.0f) * scales[si];
		ui_input smove = {.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = {sx, sy}, .time = 3.0};
		(void)ui_window_input(w, &smove);
		hc.now_sec = 4.0;
		ui_window_tick(w, hc.now_sec);
		if (!hc.popup_shown || hc.popup_bounds.top <= (int32_t)(title_v.base.bounds.height * scales[si]))
		{
			res.status_converted = false;
		}

		frame_test_window_destroy(&hc, w, wmem, wsize);
	}
	return res;
}

bool df_frame_test_bubble_screen_coordinates(struct dd_test* t)
{
	(void)t;
	const df_bubble_screen_result r = df_frame_test_bubble_screen_coordinates_detail();
	return r.waits_half_second && r.gesture_converted && r.popup_received_screen && r.hover_in_client &&
	       r.title_converted && r.status_converted;
}

bool df_frame_test_bubble_dwell(struct dd_test* t)
{
	(void)t;
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){800, 600}, 1.0f, &w, &wmem, &wsize))
	{
		return false;
	}

	frame_test_hover_view cv;
	memset(&cv, 0, sizeof cv);
	cv.base.def = frame_test_hover_def;
	cv.base.count = sizeof frame_test_hover_def / sizeof frame_test_hover_def[0];
	cv.base.size = sizeof cv;
	(void)ui_window_set_view(w, DF_SLOT_CLIENT, &cv.base, frame_test_noop_fn, NULL);

	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);

	bool ok = true;
	const float cx = cv.base.bounds.x + 30.0f;
	const float cy = cv.base.bounds.y + 20.0f;
	ui_input move = {.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = {cx, cy}, .time = 0.0};
	(void)ui_window_input(w, &move);
	if (hc.popup_shown)
	{
		ok = false;
	}
	hc.now_sec = 0.450;
	ui_window_tick(w, hc.now_sec);
	if (hc.popup_shown)
	{
		ok = false;
	}
	hc.now_sec = 0.600;
	ui_window_tick(w, hc.now_sec);
	if (!hc.popup_shown)
	{
		ok = false;
	}

	/* Moving off the button dismisses the tooltip. */
	ui_input leave = {.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = {500.0f, 500.0f}, .time = 0.700};
	(void)ui_window_input(w, &leave);
	if (hc.popup_shown)
	{
		ok = false;
	}

	frame_test_window_destroy(&hc, w, wmem, wsize);
	return ok;
}

df_fast_hover_result df_frame_test_fast_hover_bubbles_detail(void)
{
	df_fast_hover_result res = {false, false, false};
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){800, 600}, 1.0f, &w, &wmem, &wsize))
	{
		return res;
	}

	frame_test_hover_view cv;
	memset(&cv, 0, sizeof cv);
	cv.base.def = frame_test_hover_def;
	cv.base.count = sizeof frame_test_hover_def / sizeof frame_test_hover_def[0];
	cv.base.size = sizeof cv;
	(void)ui_window_set_view(w, DF_SLOT_CLIENT, &cv.base, frame_test_noop_fn, NULL);

	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);

	const float cx = cv.base.bounds.x + 30.0f;
	const float cy1 = cv.base.bounds.y + 20.0f;
	const float cy2 = cv.base.bounds.y + 60.0f;
	ui_input m1 = {.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = {cx, cy1}, .time = 0.0};
	(void)ui_window_input(w, &m1);
	hc.now_sec = 0.600;
	ui_window_tick(w, hc.now_sec);
	res.follows_first = hc.popup_shown;
	const ld_rect first_bounds = hc.popup_bounds;

	/* Move directly to the second button row. */
	ui_input m2 = {.kind = UI_IN_POINTER_MOVE, .via = UI_VIA_POINTER, .at = {cx, cy2}, .time = 0.650};
	(void)ui_window_input(w, &m2);
	res.stays_visible_between_rows = hc.popup_shown;
	hc.now_sec = 1.200;
	ui_window_tick(w, hc.now_sec);
	res.follows_second = hc.popup_shown &&
	                     (hc.popup_bounds.top != first_bounds.top || hc.popup_bounds.left != first_bounds.left);

	frame_test_window_destroy(&hc, w, wmem, wsize);
	return res;
}

bool df_frame_test_fast_hover_bubbles(struct dd_test* t)
{
	(void)t;
	const df_fast_hover_result res = df_frame_test_fast_hover_bubbles_detail();
	return res.follows_first && res.follows_second && res.stays_visible_between_rows;
}

void df_frame_set_view_key_probe_for_test(void (*fn)(uint16_t key))
{
	test_view_key_probe = fn;
}

bool df_frame_test_key_down(uint16_t key, uint16_t mods)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = UI_IN_KEY_DOWN;
	in.key = key;
	in.mods = mods;
	return handle_window_key(&in) == UI_DONE;
}

static uint32_t frame_test_shortcut_event(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	return e->type == UI_EV_COMMAND ? df_frame_common_event(view, e, reply) : UI_DEFAULT;
}

bool df_frame_test_shortcut(uint16_t key, uint16_t mods)
{
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){800, 600}, 1.0f, &w, &wmem, &wsize))
	{
		return false;
	}
	static const ui_def def[] = {{.kind = UI_ROW}};
	ui_view view = {.def = def, .count = 1, .size = sizeof view};
	bool handled = false;
	if (ui_window_set_view(w, DF_SLOT_CLIENT, &view, frame_test_shortcut_event, NULL) == DD_OK)
	{
		ui_window_set_focus(w, &view);
		const ui_input in = {.kind = UI_IN_KEY_DOWN, .key = key, .mods = mods};
		handled = ui_window_input(w, &in);
	}
	frame_test_window_destroy(&hc, w, wmem, wsize);
	return handled;
}

void df_frame_set_command_probe_for_test(void (*fn)(df_command id))
{
	test_command_probe = fn;
}

bool df_frame_test_command(df_command id)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_COMMAND;
	e.id = (uint32_t)id;
	return df_frame_common_event(NULL, &e, NULL) == UI_DONE;
}

typedef struct frame_test_content_view
{
	ui_view base;
	ui_button_state btn;
	ui_label_state lbl;
	uint32_t presses;
} frame_test_content_view;

static const ui_def frame_test_content_def[] = {
	{.kind = UI_COLUMN, .children = 2, .pad = 8, .gap = 8},
	{.kind = UI_BUTTON,
     .id = 1,
     .width = 120,
     .height = 32,
     .state = offsetof(frame_test_content_view, btn),
     .text = DD_STR("Link")},
	{.kind = UI_LABEL,
     .id = 2,
     .width = 120,
     .height = 24,
     .state = offsetof(frame_test_content_view, lbl),
     .text = DD_STR("Read only")},
};

static uint32_t frame_test_content_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;
	frame_test_content_view* v = (frame_test_content_view*)view;
	if (e->type == UI_EV_PRESS && e->id == 1)
	{
		++v->presses;
		return UI_DONE;
	}
	return UI_DEFAULT;
}

bool df_frame_test_view_content_gestures(struct dd_test* t)
{
	(void)t;
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){400, 300}, 1.0f, &w, &wmem, &wsize))
	{
		return false;
	}

	frame_test_content_view cv;
	memset(&cv, 0, sizeof cv);
	cv.base.def = frame_test_content_def;
	cv.base.count = sizeof frame_test_content_def / sizeof frame_test_content_def[0];
	cv.base.size = sizeof cv;
	(void)ui_window_set_view(w, DF_SLOT_CLIENT, &cv.base, frame_test_content_fn, NULL);

	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);

	bool ok = true;
	const float cx = cv.base.bounds.x + 30.0f;
	const float cy = cv.base.bounds.y + 20.0f;
	ui_input down = {.kind = UI_IN_POINTER_DOWN,
	                 .via = UI_VIA_POINTER,
	                 .button = UI_POINTER_LEFT,
	                 .clicks = 1,
	                 .at = {cx, cy}};
	ui_input up = {.kind = UI_IN_POINTER_UP,
	               .via = UI_VIA_POINTER,
	               .button = UI_POINTER_LEFT,
	               .clicks = 1,
	               .at = {cx, cy}};
	(void)ui_window_input(w, &down);
	(void)ui_window_input(w, &up);
	if (cv.presses != 1)
	{
		ok = false;
	}

	/* Removing the view removes its content from input routing. */
	(void)ui_window_set_view(w, DF_SLOT_CLIENT, NULL, NULL, NULL);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	(void)ui_window_input(w, &down);
	(void)ui_window_input(w, &up);
	if (cv.presses != 1)
	{
		ok = false;
	}

	frame_test_window_destroy(&hc, w, wmem, wsize);
	return ok;
}

bool df_frame_test_strip_splitter(struct dd_test* t)
{
	(void)t;
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){1000, 800}, 1.0f, &w, &wmem, &wsize))
	{
		return false;
	}

	frame_test_hover_view strip_v;
	memset(&strip_v, 0, sizeof strip_v);
	strip_v.base.def = frame_test_hover_def;
	strip_v.base.count = sizeof frame_test_hover_def / sizeof frame_test_hover_def[0];
	strip_v.base.size = sizeof strip_v;

	frame_test_hover_view client_v;
	memset(&client_v, 0, sizeof client_v);
	client_v.base.def = frame_test_hover_def;
	client_v.base.count = sizeof frame_test_hover_def / sizeof frame_test_hover_def[0];
	client_v.base.size = sizeof client_v;

	(void)ui_window_set_view(w, DF_SLOT_STRIP, &strip_v.base, frame_test_noop_fn, NULL);
	(void)ui_window_set_view(w, DF_SLOT_CLIENT, &client_v.base, frame_test_noop_fn, NULL);
	ui_window_show_slot(w, DF_SLOT_STRIP, true);

	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);

	bool ok = true;
	const float initial = ui_window_slot_size(w, DF_SLOT_STRIP);
	if (initial <= 0.0f || initial > 160.0f)
	{
		ok = false;
	}

	/* Drag the horizontal splitter just above the strip upward to 500. */
	const float splitter_y = strip_v.base.bounds.y - 2.0f;
	ui_input down = {.kind = UI_IN_POINTER_DOWN,
	                 .via = UI_VIA_POINTER,
	                 .button = UI_POINTER_LEFT,
	                 .clicks = 1,
	                 .at = {500.0f, splitter_y}};
	ui_input drag_up = {.kind = UI_IN_POINTER_MOVE,
	                    .via = UI_VIA_POINTER,
	                    .button = UI_POINTER_LEFT,
	                    .at = {500.0f, 500.0f}};
	ui_input up = {.kind = UI_IN_POINTER_UP,
	               .via = UI_VIA_POINTER,
	               .button = UI_POINTER_LEFT,
	               .clicks = 1,
	               .at = {500.0f, 500.0f}};
	(void)ui_window_input(w, &down);
	(void)ui_window_input(w, &drag_up);
	(void)ui_window_input(w, &up);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	const float grown = ui_window_slot_size(w, DF_SLOT_STRIP);
	if (grown <= initial + 100.0f)
	{
		ok = false;
	}

	/* Clamp upper and lower bounds. */
	ui_window_set_slot_size(w, DF_SLOT_STRIP, 1000.0f);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	if (ui_window_slot_size(w, DF_SLOT_STRIP) > 400.0f)
	{
		ok = false;
	}
	ui_window_set_slot_size(w, DF_SLOT_STRIP, 10.0f);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	if (ui_window_slot_size(w, DF_SLOT_STRIP) < 96.0f)
	{
		ok = false;
	}

	frame_test_window_destroy(&hc, w, wmem, wsize);
	return ok;
}

typedef struct frame_test_tab_view
{
	ui_view base;
	ui_edit_state edit;
	char edit_buf[64];
	ui_radio_state radio;
	ui_button_state btn;
} frame_test_tab_view;

static const ui_def frame_test_tab_def[] = {
	{.kind = UI_COLUMN, .children = 3, .pad = 8, .gap = 8},
	{.kind = UI_EDIT,
     .id = 1,
     .width = 160,
     .height = 28,
     .state = offsetof(frame_test_tab_view, edit),
     .buffer = offsetof(frame_test_tab_view, edit_buf),
     .capacity = sizeof(((frame_test_tab_view*)0)->edit_buf)},
	{.kind = UI_RADIO, .id = 2, .children = 2, .state = offsetof(frame_test_tab_view, radio)},
	{.kind = UI_LABEL, .id = 10, .text = DD_STR("One")},
	{.kind = UI_LABEL, .id = 11, .text = DD_STR("Two")},
	{.kind = UI_BUTTON,
     .id = 3,
     .width = 120,
     .height = 28,
     .state = offsetof(frame_test_tab_view, btn),
     .text = DD_STR("Go")},
};

bool df_frame_test_tab_order(struct dd_test* t)
{
	(void)t;
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){1000, 600}, 1.0f, &w, &wmem, &wsize))
	{
		return false;
	}

	frame_test_hover_view title_v;
	memset(&title_v, 0, sizeof title_v);
	title_v.base.def = frame_test_hover_def;
	title_v.base.count = sizeof frame_test_hover_def / sizeof frame_test_hover_def[0];
	title_v.base.size = sizeof title_v;

	frame_test_tab_view client_v;
	memset(&client_v, 0, sizeof client_v);
	client_v.base.def = frame_test_tab_def;
	client_v.base.count = sizeof frame_test_tab_def / sizeof frame_test_tab_def[0];
	client_v.base.size = sizeof client_v;
	client_v.radio.value = 10;

	frame_test_hover_view status_v;
	memset(&status_v, 0, sizeof status_v);
	status_v.base.def = frame_test_hover_def;
	status_v.base.count = sizeof frame_test_hover_def / sizeof frame_test_hover_def[0];
	status_v.base.size = sizeof status_v;

	(void)ui_window_set_view(w, DF_SLOT_TITLE, &title_v.base, frame_test_noop_fn, NULL);
	(void)ui_window_set_view(w, DF_SLOT_CLIENT, &client_v.base, frame_test_noop_fn, NULL);
	(void)ui_window_set_view(w, DF_SLOT_STATUS, &status_v.base, frame_test_noop_fn, NULL);

	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);

	bool ok = true;
	ui_window_set_focus(w, &title_v.base);
	ui_input tab = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_TAB};

	/* Step through title (2 buttons) -> client (edit, radio, button) -> status (2 buttons). */
	int steps = 0;
	bool saw_title = false;
	bool saw_client_edit = false;
	bool saw_client_radio = false;
	bool saw_client_btn = false;
	bool saw_status = false;
	while (steps < 12)
	{
		ui_view* fv = ui_window_focus(w);
		if (fv == &title_v.base)
		{
			saw_title = true;
		}
		else if (fv == &client_v.base)
		{
			if (client_v.base.focus == 1)
			{
				saw_client_edit = true;
			}
			else if (client_v.base.focus == 2)
			{
				saw_client_radio = true;
			}
			else if (client_v.base.focus == 3)
			{
				saw_client_btn = true;
			}
		}
		else if (fv == &status_v.base)
		{
			saw_status = true;
		}
		(void)ui_window_input(w, &tab);
		++steps;
	}
	if (!saw_title || !saw_client_edit || !saw_client_radio || !saw_client_btn || !saw_status)
	{
		ok = false;
	}

	frame_test_window_destroy(&hc, w, wmem, wsize);
	return ok;
}

typedef struct frame_test_link_view
{
	ui_view base;
	ui_button_state link;
	int32_t clicks;
} frame_test_link_view;

static const ui_def frame_test_link_def[] = {
	{.kind = UI_COLUMN, .children = 1, .pad = 8, .gap = 8},
	{.kind = UI_BUTTON,
     .style = UI_BUTTON_LINK,
     .id = 1,
     .width = 180,
     .height = 24,
     .state = offsetof(frame_test_link_view, link),
     .command = DF_CMD_VIEW_FAVORITE_TAGS,
     .text = DD_STR("Show all tags")},
};

static uint32_t frame_test_link_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;
	frame_test_link_view* lv = (frame_test_link_view*)view;
	if (e->type == UI_EV_COMMAND && e->id == DF_CMD_VIEW_FAVORITE_TAGS)
	{
		++lv->clicks;
		return UI_DONE;
	}
	return UI_DEFAULT;
}

bool df_frame_test_link_click(void)
{
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){600, 300}, 1.0f, &w, &wmem, &wsize))
	{
		return false;
	}

	frame_test_link_view lv;
	memset(&lv, 0, sizeof lv);
	lv.base.def = frame_test_link_def;
	lv.base.count = sizeof frame_test_link_def / sizeof frame_test_link_def[0];
	lv.base.size = sizeof lv;

	(void)ui_window_set_view(w, DF_SLOT_CLIENT, &lv.base, frame_test_link_fn, NULL);
	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);

	const float lx = lv.base.bounds.x + lv.link.control.bounds.x + lv.link.control.bounds.width * 0.5f;
	const float ly = lv.base.bounds.y + lv.link.control.bounds.y + lv.link.control.bounds.height * 0.5f;
	ui_input down = {.kind = UI_IN_POINTER_DOWN,
	                 .via = UI_VIA_POINTER,
	                 .button = UI_POINTER_LEFT,
	                 .clicks = 1,
	                 .at = {lx, ly}};
	ui_input up = {.kind = UI_IN_POINTER_UP,
	               .via = UI_VIA_POINTER,
	               .button = UI_POINTER_LEFT,
	               .clicks = 1,
	               .at = {lx, ly}};
	(void)ui_window_input(w, &down);
	(void)ui_window_input(w, &up);
	const bool ok = lv.clicks == 1;

	frame_test_window_destroy(&hc, w, wmem, wsize);
	return ok;
}

typedef struct frame_test_kbd_view
{
	ui_view base;
	ui_canvas_state canvas;
	ui_edit_state edit;
	char edit_buf[64];
	ui_button_state btn;
	int32_t canvas_keys;
	int32_t select_alls;
} frame_test_kbd_view;

static const ui_def frame_test_kbd_def[] = {
	{.kind = UI_COLUMN, .children = 3, .pad = 8, .gap = 8},
	{.kind = UI_CANVAS, .id = 1, .width = 160, .height = 60, .state = offsetof(frame_test_kbd_view, canvas)},
	{.kind = UI_EDIT,
     .id = 2,
     .width = 160,
     .height = 28,
     .state = offsetof(frame_test_kbd_view, edit),
     .buffer = offsetof(frame_test_kbd_view, edit_buf),
     .capacity = sizeof(((frame_test_kbd_view*)0)->edit_buf)},
	{.kind = UI_BUTTON,
     .id = 3,
     .width = 120,
     .height = 28,
     .state = offsetof(frame_test_kbd_view, btn),
     .text = DD_STR("B")},
};

static uint32_t frame_test_common_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	if (e->type == UI_EV_KEY && state.active_view == DF_VIEW_TYPE_MOVIE)
	{
		return df_view_movie_ops.fn(NULL, view, e, reply);
	}
	return df_frame_common_event(view, e, reply);
}

static void frame_test_escape_answer(void* ctx, uint32_t answer)
{
	*(uint32_t*)ctx = answer;
}

df_escape_routing_result df_frame_test_escape_routing(void)
{
	df_escape_routing_result result = {0};
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){640, 480}, 1.0f, &w, &wmem, &wsize))
	{
		return result;
	}
	frame_test_kbd_view client = {0};
	frame_test_kbd_view bar = {0};
	client.base = (ui_view){.def = frame_test_kbd_def,
	                        .count = sizeof frame_test_kbd_def / sizeof frame_test_kbd_def[0],
	                        .size = sizeof client};
	bar.base = client.base;
	df_view_state* vs = df_view_state_instance();
	const ui_app_def* tables = df_ui_app();
	const ui_command* close = ui_app_command(tables, DF_CMD_VIEW_CLOSE);
	LD_CHECK(close != NULL);
	uint8_t* close_state = &tables->command_states[close - tables->commands];
	const uint8_t saved_close_state = *close_state;
	const uint32_t saved_invalids = sys_atomic_load_u32(&state.invalids);
	const uint32_t saved_toggles = state.full_screen_toggles;
	const df_view_type saved_view = state.active_view;
	const ui_input esc = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_ESCAPE};
	if (ui_window_set_view(w, DF_SLOT_CLIENT, &client.base, frame_test_common_fn, NULL) == DD_OK &&
	    ui_window_set_view(w, DF_SLOT_STATUS, &bar.base, frame_test_common_fn, NULL) == DD_OK &&
	    ui_focus(&client.base, 3))
	{
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_OPTIONS);
		*close_state = 0;
		ui_window_set_focus(w, &client.base);
		const df_dialog_spec spec = {.title = DD_STR("Confirm"),
		                             .buttons = {DF_DIALOG_YES, DF_DIALOG_NO},
		                             .default_button = DF_DIALOG_YES};
		uint32_t answer = 0;
		if (df_dialog_show_in_window_for_test(w, &spec, frame_test_escape_answer, &answer) == DD_OK)
		{
			(void)ui_window_input(w, &esc);
			result.modal_cancelled = answer == DF_DIALOG_CANCEL && vs->view_mode == DF_VIEW_TYPE_OPTIONS;
			ui_view* dialog = df_dialog_current();
			if (dialog != NULL)
			{
				ui_view_close(dialog);
			}
		}
		if (ui_focus(&bar.base, 3))
		{
			(void)ui_window_input(w, &esc);
			result.bar_yielded_focus = ui_window_focus(w) == &client.base && vs->view_mode == DF_VIEW_TYPE_OPTIONS;
		}
		(void)ui_window_input(w, &esc);
		result.task_closed = vs->view_mode == DF_VIEW_TYPE_ITEMS;
		*close_state = UI_COMMAND_DISABLED;
		ui_view* strip = df_view_selector_view();
		if (ui_window_set_view(w, DF_SLOT_STRIP, strip, df_view_selector_fn, vs) == DD_OK)
		{
			ui_window_show_slot(w, DF_SLOT_STRIP, true);
			ui_window_set_focus(w, strip);
			if (ui_window_focus(w) == strip)
			{
				(void)ui_window_input(w, &esc);
				result.strip_yielded_focus = ui_window_focus(w) == &client.base;
			}
			ui_window_show_slot(w, DF_SLOT_STRIP, false);
		}
		result.items_left_alone = ui_window_input(w, &esc) == UI_DEFAULT && vs->view_mode == DF_VIEW_TYPE_ITEMS;

		df_common_display_state common;
		df_common_display_state_init(&common);
		df_display_state* display = df_display_state_create(&common);
		if (display != NULL)
		{
			df_display_state* const saved_display = vs->display;
			vs->display = display;
			df_view_state_set_view_mode(vs, DF_VIEW_TYPE_MEDIA);
			vs->is_full_screen = true;
			display->can_zoom = true;
			df_zoom_view_state_set_explicit(&common.zoom, 2.0, (df_pointd){0.5, 0.5});
			*close_state = 0;

			ui_window_set_focus(w, &client.base);
			if (ui_focus(&client.base, 3))
			{
				(void)ui_window_input(w, &esc);
				result.zoom_ended_first = !df_display_state_is_zoom_mode(display) &&
				                          state.full_screen_toggles == saved_toggles;
				(void)ui_window_input(w, &esc);
				result.fullscreen_exit_requested = state.full_screen_toggles == saved_toggles + 1u;
			}

			vs->is_full_screen = false;
			vs->display = saved_display;
			df_display_state_release(display);
			df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
		}
		df_common_display_state_free(&common);

		const df_movie_view_state saved_movie = state.movie_view_state;
		df_movie_view_state_init(&state.movie_view_state);
		if (state.movie_view_state.project != NULL)
		{
			df_view_state_set_view_mode(vs, DF_VIEW_TYPE_MOVIE);
			state.movie_view_state.playing = DF_MOVIE_PLAYING_MOVIE;
			(void)ui_window_input(w, &esc);
			result.movie_stopped_first = vs->view_mode == DF_VIEW_TYPE_MOVIE &&
			                             !df_movie_view_state_is_playing(&state.movie_view_state);
			(void)ui_window_input(w, &esc);
			result.movie_closed = vs->view_mode == DF_VIEW_TYPE_ITEMS;
			df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
		}
		df_movie_view_state_free(&state.movie_view_state);
		state.movie_view_state = saved_movie;

		const df_view_type tasks[] = {DF_VIEW_TYPE_EDIT,    DF_VIEW_TYPE_BATCH,  DF_VIEW_TYPE_IMPORT,
		                              DF_VIEW_TYPE_SYNC,    DF_VIEW_TYPE_LOCATE, DF_VIEW_TYPE_TAGS,
		                              DF_VIEW_TYPE_EXPLORE, DF_VIEW_TYPE_FACES};
		result.other_tasks_closed = true;
		for (size_t i = 0; i < sizeof tasks / sizeof tasks[0]; ++i)
		{
			df_view_state_set_view_mode(vs, tasks[i]);
			ui_window_set_focus(w, &client.base);
			(void)ui_window_input(w, &esc);
			result.other_tasks_closed &= vs->view_mode == DF_VIEW_TYPE_ITEMS;
			df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
		}

		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_RENAME);
		ui_view* rename_view = df_view_rename_ops.view();
		if (ui_window_set_view(w, DF_SLOT_CLIENT, rename_view, df_view_rename_ops.fn, vs) == DD_OK)
		{
			for (uint32_t i = 0; i < rename_view->count; ++i)
			{
				if (rename_view->def[i].kind == UI_EDIT && ui_focus(rename_view, rename_view->def[i].id))
				{
					(void)ui_window_input(w, &esc);
					result.rename_field_closed = vs->view_mode == DF_VIEW_TYPE_ITEMS;
					break;
				}
			}
		}
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
	}
	frame_test_window_destroy(&hc, w, wmem, wsize);
	state.active_view = saved_view;
	state.full_screen_toggles = saved_toggles;
	sys_atomic_store_u32(&state.invalids, saved_invalids);
	*close_state = saved_close_state;
	return result;
}

static df_command s_test_ran = DF_CMD_NONE;

static void frame_test_note_run(df_command id)
{
	s_test_ran = id;
}

/* The command the asked-for run reaches, once the pending events would be done. */
static df_command frame_test_take_run(void)
{
	s_test_ran = DF_CMD_NONE;
	run_asked_task();
	return s_test_ran;
}

df_enter_routing_result df_frame_test_enter_routing(void)
{
	df_enter_routing_result result = {0};
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){1000, 700}, 1.0f, &w, &wmem, &wsize))
	{
		return result;
	}
	df_view_state* vs = df_view_state_instance();
	const ui_app_def* tables = df_ui_app();
	const ui_command* run = ui_app_command(tables, DF_CMD_TOOL_RUN);
	LD_CHECK(run != NULL);
	uint8_t* run_state = &tables->command_states[run - tables->commands];
	const uint8_t saved_run_state = *run_state;
	const uint32_t saved_invalids = sys_atomic_load_u32(&state.invalids);
	const df_view_type saved_view = state.active_view;
	const ui_input enter = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_ENTER};
	const ui_input down = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_DOWN};
	const ui_input esc = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_ESCAPE};
	df_view_state_set_view_mode(vs, DF_VIEW_TYPE_RENAME);
	state.active_view = DF_VIEW_TYPE_RENAME;
	test_command_probe = frame_test_note_run;
	ui_view* view = df_view_rename_ops.view();
	uint32_t field = 0;
	uint32_t choice = 0;
	for (uint32_t i = 0; i < view->count; ++i)
	{
		field = field == 0 && view->def[i].kind == UI_EDIT ? view->def[i].id : field;
		choice = choice == 0 && view->def[i].kind == UI_RADIO ? view->def[i].id : choice;
	}
	if (ui_window_set_view(w, DF_SLOT_CLIENT, view, df_view_rename_ops.fn, vs) == DD_OK && ui_focus(view, field))
	{
		*run_state = 0;
		(void)ui_window_input(w, &enter);
		result.field_ran = frame_test_take_run() == DF_CMD_TOOL_RUN;
		result.ran_once = frame_test_take_run() == DF_CMD_NONE;

		*run_state = UI_COMMAND_DISABLED;
		(void)ui_window_input(w, &enter);
		result.disabled_left_alone = frame_test_take_run() == DF_CMD_NONE && vs->view_mode == DF_VIEW_TYPE_RENAME;
		*run_state = 0;

		(void)ui_window_input(w, &down);
		(void)ui_window_input(w, &down);
		(void)ui_window_input(w, &enter);
		result.completion_only_chosen = frame_test_take_run() == DF_CMD_NONE;

		const ui_input typed = {.kind = UI_IN_TEXT, .via = UI_VIA_KEY, .text = DD_STR("x")};
		(void)ui_window_input(w, &typed);
		(void)ui_window_input(w, &esc);
		(void)ui_focus(view, field);
		(void)ui_window_input(w, &typed);
		result.leaving_only_commits = ui_focus(view, choice) && frame_test_take_run() == DF_CMD_NONE;

		(void)ui_window_input(w, &enter);
		result.choice_ran = frame_test_take_run() == DF_CMD_TOOL_RUN;

		const ui_event open = {.type = UI_EV_OPEN, .via = UI_VIA_KEY, .item = 1};
		result.row_ran = df_frame_task_event(view, &open, DF_VIEW_TYPE_RENAME) &&
		                 frame_test_take_run() == DF_CMD_TOOL_RUN;

		/* With a bar shown, hiding the task's view gives the bar the keyboard, and showing it again leaves it there. */
		frame_test_kbd_view bar = {0};
		bar.base = (ui_view){.def = frame_test_kbd_def,
		                     .count = sizeof frame_test_kbd_def / sizeof frame_test_kbd_def[0],
		                     .size = sizeof bar};
		(void)ui_window_set_view(w, DF_SLOT_STATUS, &bar.base, frame_test_common_fn, NULL);
		ui_window_show_slot(w, DF_SLOT_CLIENT, false);
		ui_window_show_slot(w, DF_SLOT_CLIENT, true);
		const bool lost = ui_window_focus(w) != view;
		s_test_window = w;
		keep_keyboard_in_view();
		result.keyboard_returned = lost && ui_window_focus(w) == view;
		(void)ui_window_input(w, &esc);
		s_test_window = NULL;
		result.escape_heard = vs->view_mode == DF_VIEW_TYPE_ITEMS;
		(void)ui_window_set_view(w, DF_SLOT_STATUS, NULL, NULL, NULL);
	}
	df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
	test_command_probe = NULL;
	frame_test_window_destroy(&hc, w, wmem, wsize);
	state.active_view = saved_view;
	state.enter_task = DF_VIEW_TYPE_NONE;
	sys_atomic_store_u32(&state.invalids, saved_invalids);
	*run_state = saved_run_state;
	return result;
}

static uint32_t frame_test_kbd_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;
	frame_test_kbd_view* kv = (frame_test_kbd_view*)view;
	if (e->type == UI_EV_KEY && e->id == 1 && e->in.input.kind == UI_IN_KEY_DOWN)
	{
		++kv->canvas_keys;
		if (e->in.input.key == 'Z' && (e->in.input.mods & UI_MOD_CTRL) != 0)
		{
			return UI_DONE;
		}
		return UI_DEFAULT;
	}
	if (e->type == UI_EV_COMMAND && e->id == DF_CMD_SELECT_ALL)
	{
		++kv->select_alls;
		return UI_DONE;
	}
	return UI_DEFAULT;
}

df_focused_key_result df_frame_test_focused_key_routing(void)
{
	df_focused_key_result res;
	memset(&res, 0, sizeof res);
	frame_test_host_ctx hc;
	ui_host host;
	ui_window* w = NULL;
	uint8_t* wmem = NULL;
	size_t wsize = 0;
	if (!frame_test_window_create(&hc, &host, (ld_size){400, 300}, 1.0f, &w, &wmem, &wsize))
	{
		return res;
	}

	frame_test_kbd_view kv;
	memset(&kv, 0, sizeof kv);
	kv.base.def = frame_test_kbd_def;
	kv.base.count = sizeof frame_test_kbd_def / sizeof frame_test_kbd_def[0];
	kv.base.size = sizeof kv;
	kv.canvas.wants = UI_CANVAS_KEYS;

	(void)ui_window_set_view(w, DF_SLOT_CLIENT, &kv.base, frame_test_kbd_fn, NULL);
	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);

	const ui_input ctrl_z = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = 'Z', .mods = UI_MOD_CTRL};
	const ui_input ctrl_a = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = 'A', .mods = UI_MOD_CTRL};

	/* Canvas focused: Ctrl+Z consumed by view, Ctrl+A falls through to DF_CMD_SELECT_ALL. */
	ui_window_set_focus(w, &kv.base);
	(void)ui_focus(&kv.base, 1);
	res.undo_handled = ui_window_input(w, &ctrl_z) == UI_DONE;
	res.view_keys_after_undo = kv.canvas_keys;
	(void)ui_window_input(w, &ctrl_a);
	res.unhandled_reached_global = kv.select_alls == 1;
	res.view_keys_after_unhandled = kv.canvas_keys;

	/* Non-canvas control (button) focused: Ctrl+Z does not dispatch to canvas. */
	(void)ui_focus(&kv.base, 3);
	res.unfocused_consumed = ui_window_input(w, &ctrl_z) == UI_DONE;
	res.view_keys_after_unfocused = kv.canvas_keys;

	/* Edit focused: Ctrl+A is handled by text edit and does not reach DF_CMD_SELECT_ALL. */
	(void)ui_focus(&kv.base, 2);
	const int32_t before_edit = kv.select_alls;
	(void)ui_window_input(w, &ctrl_a);
	res.edit_blocked_global = kv.select_alls == before_edit;
	res.view_keys_after_edit = kv.canvas_keys;

	frame_test_window_destroy(&hc, w, wmem, wsize);
	return res;
}
