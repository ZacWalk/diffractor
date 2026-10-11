// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Main application frame and lifecycle. Declares startup/shutdown callbacks for pf_run,
// the main window's slots and view-ops routing, frame functions called by the model and commands,
// and coalesced view invalidation on the UI thread.

#ifndef DF_APP_H
#define DF_APP_H

#include "app_command_ids.h"
#include "df_base.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/ui/window.h"
#include "model.h"
#include "ui_view.h"
#include "util_interfaces.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_av_player;
struct df_database;
struct df_index_state;
struct df_location_cache;
struct df_screen_recording;
struct df_screen_recording_request;

/* ---- Main window and slots ----------------------------------------------------------------------------------- */

enum
{
	DF_WINDOW_MAIN = 1,
	DF_WINDOW_OTHER_SCREEN = 2
};

typedef enum df_slot
{
	DF_SLOT_TITLE = 1,
	DF_SLOT_STATUS,
	DF_SLOT_SIDEBAR,
	DF_SLOT_STRIP,
	DF_SLOT_CLIENT,
	DF_SLOT_TOOLS,
	DF_SLOT_EDIT_PANEL
} df_slot;

/* ---- Command list (declared in app_commands.h; guarded if app.h is included first) ---------------------------- */

typedef struct df_command_list df_command_list;

/* ---- Application lifecycle (pf_app callbacks) ---------------------------------------------------------------- */

/* The test program's entry: runs the tests the filters select (none selects all) and answers the exit code. */
typedef int df_app_test_fn(dd_view_string filters);

/* Fills the platform's description of Diffractor and its lifecycle callbacks: what main hands pf_run. The test
   program passes its runner, and Diffractor then starts in its console mode and runs the tests in place of the
   window; the application passes NULL. Before pf_run. */
void df_app_config(pf_config* config, pf_app* app, df_app_test_fn* tests);

/* Parses the command line, runs the tests (in the test program) or /validate-po if requested, handles
   single-instance forwarding, initializes settings/index/workers, and opens the main window (unless deferred by
   -mcp-ui:none). UI thread. */
dd_status df_app_start(void* ctx, const pf_start* start);

/* Clean shutdown: saves options, stops instance receiver and workers, closes player/index/db, and shuts down
   the string intern pool last. UI thread. */
void df_app_stop(void* ctx);

/* Whether shutdown has begun; workers poll this to abandon long loops early. Any thread. */
bool df_app_is_closing(void);

/* Opens the main window and starts the index if not already started (e.g. on demand from an agent tool).
   UI thread. */
dd_status df_frame_start_window(bool offscreen, dd_error* error);

/* ---- Frame queries and window access ------------------------------------------------------------------------- */

/* Returns the main window's ui_window, or NULL while the main window is not open. UI thread. */
ui_window* df_frame_window(void);

/* Whether the main window is currently open. UI thread. */
bool df_frame_is_open(void);

/* Coalesces DF_VIEW_INVALID_* bits and schedules UI-thread handling in dependency order. Any thread. */
void df_frame_invalidate_view(uint32_t invalid);
/* Queues a staged thumbnail's paint-only change to Items when it is shown. UI thread. */
void df_frame_invalidate_thumbnail_stage(uint64_t key, uint32_t invalid);

/* Sets an optional observer called from df_frame_invalidate_view (for tests). Pass NULL to clear. */
typedef void df_invalidate_observer_fn(void* ctx, uint32_t invalid);
void df_frame_set_invalidate_observer(df_invalidate_observer_fn* fn, void* ctx);

/* Drains pending DF_VIEW_INVALID_* bits immediately on the UI thread in dependency order. UI thread. */
void df_frame_complete_pending_events(void);

/* Toggles full screen on the main window and switches between Items and Media views as needed. UI thread. */
void df_frame_toggle_full_screen(void);
bool df_frame_is_full_screen(void);
/* Shows the title, status bar, sidebar and tools that the view, full screen and a zoomed picture leave. UI thread. */
void df_frame_update_bars(void);

/* Asks the active view whether it can exit before opening a new search; reports busy operation if not. UI thread. */
bool df_frame_can_open_search(const df_search* search);

/* Called by model when a search finishes: updates folder watches, views, sidebar, and invalidations. UI thread. */
void df_frame_search_complete(const df_search* search, bool path_changed);

/* Reports an unavailable search scope with Retry / Parent choices. UI thread. */
void df_frame_report_scope_unavailable(const df_search* search);

/* Called when focus item changes in the listing: reveals in Items and selector strip. UI thread. */
void df_frame_item_focus_changed(uint64_t focus_key, uint64_t previous_key);

/* Scrolls the Items view so item_key is visible. UI thread. */
void df_frame_make_visible(uint64_t item_key);

/* Called when the displayed item changes: notifies active view and selector strip, prioritizes face scan.
   UI thread. */
void df_frame_display_changed(void);

/* Called by model as a view state is freed: the views that keep it to read forget it, so none reads it freed.
   UI thread. */
void df_frame_forget_view_state(const df_view_state* vs);

/* Switches the client slot and selector strip to match view, deactivating the old view and activating the new one.
   UI thread. */
void df_frame_view_changed(df_view_type view);

/* Runs command id as its button or menu row would. UI thread. */
void df_frame_invoke(df_command id);

/* Updates hovered command for tooltip display. UI thread. */
void df_frame_command_hover(df_command id, ld_rect window_bounds);

/* Shows a dynamic command menu at `at` (in view's dips). UI thread. */
void df_frame_track_menu(ui_view* view, ld_pointf at, df_command_list commands);
void df_frame_set_track_menu_hook_for_test(void (*fn)(void* ctx, ui_view* view, ld_pointf at), void* ctx);

/* Moves keyboard focus to the active client view. UI thread. */
void df_frame_focus_view(void);

/* Releases cached graphics resources (display textures, item thumbnails) either for offscreen items or all.
   UI thread. */
void df_frame_free_graphics_resources(bool items_only, bool offscreen_only);

/* Confirms (if needed) and deletes items via Trash/Recycle Bin or permanently. UI thread. */
void df_frame_delete_items(const df_item_set* items);
bool df_frame_file_op_pending(void);

/* Opens Tags view on a specific tag across the collection (or rename). UI thread. */
void df_frame_open_tag_review(dd_string tag, bool rename);

/* Opens the last bulk change in Locate or Tags for undo review. UI thread. */
void df_frame_open_bulk_change(void);

/* Sets or clears transient overlay status text on the client view. UI thread. */
void df_frame_set_status(dd_string title, dd_string text);
void df_frame_clear_status(void);

/* Reports or finishes taskbar progress under source key. UI thread. */
void df_frame_work_progress(const void* source, int64_t done, int64_t total);
void df_frame_work_finished(const void* source);

/* Returns the df_view_ops table for type, or NULL for DF_VIEW_TYPE_NONE. Any thread. */
const df_view_ops* df_frame_view_ops(df_view_type type);

/* Returns the currently active client view type. UI thread. */
df_view_type df_frame_active_view(void);

/* ---- Common view event handler ------------------------------------------------------------------------------- */

/* Shared view event handler called by views returning UI_DEFAULT: routes UI_EV_COMMAND, UI_EV_POSTED (DF_POST_TOKEN_*),
   UI_EV_TIMER, UI_Q_MENU (DF_MENU_COMMANDS), UI_Q_WHY, UI_Q_CLOSE, UI_Q_DROP / UI_EV_DROP, and unhandled UI_EV_KEY.
   UI thread. */
uint32_t df_frame_common_event(ui_view* view, const ui_event* e, ui_reply* reply);

/* Task views use a root split or a separately docked tools panel, with a canvas for the large heading glyph. */
bool df_frame_task_event(ui_view* view, const ui_event* e, df_view_type type);

/* ---- Additional frame & application helpers ------------------------------------------------------------------ */

bool df_is_app_installed(void);
void df_load_setting_language(void);
void df_frame_select_language(dd_string lang_code);
void df_frame_save_options(bool search_only);
void df_frame_reload(void);
void df_frame_update_index(void);
void df_frame_rebuild_index(void);
void df_frame_queue_index_update(bool forget_cached_metadata);
void df_frame_update_other_screen(void);
bool df_frame_other_screen_left(void);
bool df_frame_other_screen_shown(void);
bool df_frame_can_write_movies(void);
bool df_frame_has_burner(void);
void df_frame_reset_has_burner(void);
bool df_frame_can_exit(void);
bool df_frame_edit_has_changes(void);
void df_frame_folder_changed(dd_string folder);
void df_frame_open_default_folder(void);
void df_frame_select_from_selector(uint64_t item_key, uint16_t mods);
void df_frame_reset_selector_selection_anchor(void);
void df_frame_apply_run_settings(void);
bool df_frame_runs_in_zoom_mode(df_command id);

void df_frame_web_service_cache_get(dd_string key, void (*fn)(void* ctx, dd_string val), void* ctx);
void df_frame_web_service_cache_put(dd_string key, dd_string value);

typedef struct df_app_info_pair
{
	dd_string key;
	char value[DF_LINE_CAP];
	bool brief; /* one of the few the logo's bubble shows first */
} df_app_info_pair;

dd_status df_frame_calc_app_info(struct df_index_state* index, bool include_state, df_array* out_pairs);

void df_parse_more_folders(df_index_roots* result, dd_string more_folders);
void df_parse_more_folders_with_drives(df_index_roots* result, dd_string more_folders, const df_array* drives);

float df_command_progress_alpha(bool active, int64_t total, int64_t now_ms);
bool df_command_progress_needs_animation(bool active, int64_t total);

typedef struct df_status_repaint_result
{
	bool status_bar;
	bool view;
} df_status_repaint_result;

df_status_repaint_result df_status_repaints(bool active, int64_t total, bool debug_overlay);

/* ---- Module state accessors ---------------------------------------------------------------------------------- */

struct df_location_cache* df_app_locations(void);
struct df_index_state* df_app_index(void);
struct df_database* df_app_database(void);
struct df_av_player* df_app_player(void);
df_edit_view_state* df_app_edit_view_state(void);
df_movie_view_state* df_app_movie_view_state(void);

struct df_screen_recording* df_frame_recording(void);
dd_string df_frame_start_recording(const struct df_screen_recording_request* request, dd_slice_u8 out_error);
dd_string df_frame_finish_recording(dd_slice_u8 out_summary);
void df_frame_run_test_action(dd_string action);
void df_frame_set_delete_hook_for_tests(void (*fn)(void* ctx, const struct df_item_set* items), void* ctx);
/* Deletes items permanently, as a confirmed Delete does, without asking. Tests. */
void df_frame_delete_items_unasked_for_tests(const struct df_item_set* items);
void df_set_test_can_open_search(bool (*fn)(void* ctx, const df_search* search), void* ctx);

typedef struct df_bubble_screen_result
{
	bool waits_half_second;
	bool gesture_converted;
	bool popup_received_screen;
	bool hover_in_client;
	bool title_converted;
	bool status_converted;
} df_bubble_screen_result;

typedef struct df_fast_hover_result
{
	bool follows_first;
	bool follows_second;
	bool stays_visible_between_rows;
} df_fast_hover_result;

struct dd_test;
bool df_frame_test_shortcut_hints(struct dd_test* t);
bool df_frame_test_top_chrome(void);
typedef struct df_photo_edit_test_layout
{
	bool unchecked_preview;
	bool checked_preview;
	bool split_layout;
	bool narrow_save;
	bool strip_restored;
	bool quality_row;
	bool quality_wrapped;
} df_photo_edit_test_layout;

df_photo_edit_test_layout df_frame_test_photo_edit_layout(void);
typedef struct df_escape_routing_result
{
	bool modal_cancelled;
	bool bar_yielded_focus;
	bool task_closed;
	bool other_tasks_closed;
	bool rename_field_closed;
	bool strip_yielded_focus;
	bool items_left_alone;
	bool zoom_ended_first;
	bool fullscreen_exit_requested;
	bool movie_stopped_first;
	bool movie_closed;
} df_escape_routing_result;
df_escape_routing_result df_frame_test_escape_routing(void);
/* What Enter did in a task view, and the keyboard coming back to a view that lost it. */
typedef struct df_enter_routing_result
{
	bool field_ran;
	bool ran_once;
	bool disabled_left_alone;
	bool completion_only_chosen;
	bool leaving_only_commits;
	bool choice_ran;
	bool row_ran;
	bool keyboard_returned;
	bool escape_heard;
} df_enter_routing_result;
df_enter_routing_result df_frame_test_enter_routing(void);
/* The bars a window shows around the view state's view: its slots after the frame places them. */
typedef struct df_frame_bars_shown
{
	bool title;
	bool status;
	bool sidebar;
} df_frame_bars_shown;
df_frame_bars_shown df_frame_test_bars(void);
bool df_frame_test_bubble_screen_coordinates(struct dd_test* t);
df_fast_hover_result df_frame_test_fast_hover_bubbles_detail(void);
void df_frame_set_view_key_probe_for_test(void (*fn)(uint16_t key));
bool df_frame_test_key_down(uint16_t key, uint16_t mods);
bool df_frame_test_shortcut(uint16_t key, uint16_t mods);
void df_frame_set_command_probe_for_test(void (*fn)(df_command id));
bool df_frame_test_command(df_command id);
df_bubble_screen_result df_frame_test_bubble_screen_coordinates_detail(void);
bool df_frame_test_bubble_dwell(struct dd_test* t);
bool df_frame_test_fast_hover_bubbles(struct dd_test* t);
bool df_frame_test_view_content_gestures(struct dd_test* t);
bool df_frame_test_strip_splitter(struct dd_test* t);
typedef struct df_focused_key_result
{
	bool undo_handled;
	int32_t view_keys_after_undo;
	bool unhandled_reached_global;
	int32_t view_keys_after_unhandled;
	bool unfocused_consumed;
	int32_t view_keys_after_unfocused;
	bool edit_blocked_global;
	int32_t view_keys_after_edit;
} df_focused_key_result;

bool df_frame_test_tab_order(struct dd_test* t);
bool df_frame_test_link_click(void);
df_focused_key_result df_frame_test_focused_key_routing(void);
uint32_t df_frame_take_invalid_view(void);
/* The full screen toggles the model asked for while no window was open - the C++ tests' null strategy's count. */
uint32_t df_frame_full_screen_toggles(void);
uint32_t df_frame_unavailable_reports(void);
bool df_render_p010_textures_enabled(void);
void df_render_set_p010_textures_enabled(bool enabled);

#ifdef __cplusplus
}
#endif

#endif
