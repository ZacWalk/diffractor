// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: People and the Unknown and Hidden face inboxes, face review and undoable placements.
// Owned by docs/faces.md#9-the-faces-view.

#ifndef DF_VIEW_FACES_H
#define DF_VIEW_FACES_H

#include "app_icons.h"
#include "app_text_ids.h"
#include "df_base.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "model.h"
#include "model_faces.h"
#include "model_faces_book.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "ui_view.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The Faces view's operations table for DF_SLOT_CLIENT (ui_view.h). */
extern const df_view_ops df_view_faces_ops;

/* ---- Scope --------------------------------------------------------------------------------------------------- */

/* docs/faces.md#96-a-folders-faces: what Unknown is limited to - a folder and its subfolders - or, empty, nothing. */
typedef struct df_faces_scope
{
	dd_string folder; /* interned; empty for none */
} df_faces_scope;

static inline bool df_faces_scope_is_empty(df_faces_scope s)
{
	return s.folder.len == 0;
}

/* Whether a picture or video path is in the folder or below it; anything is, where nothing limits Unknown. */
static inline bool df_faces_scope_contains(df_faces_scope s, dd_string path)
{
	if (df_faces_scope_is_empty(s))
	{
		return true;
	}
	uint8_t scratch_buf[2 * DF_PATH_CAP];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf));
	bool contains = false;
	return sys_path_contains(s.folder, sys_path_folder(path), &scratch, &contains) == DD_OK && contains;
}

static inline bool df_faces_scope_eq(df_faces_scope a, df_faces_scope b)
{
	return df_text_ieq(a.folder, b.folder);
}

/* ---- View model (immutable df_shared block) ------------------------------------------------------------------ */

/* What a row or a face is cut from: a face face search found, a picture's region, or a whole picture. */
typedef struct df_faces_shown
{
	bool has_face;
	uint32_t face;
	dd_string path; /* interned */
	/* Fractions of the upright picture; empty for the whole picture. */
	df_rectd area;
	/* In a video, the frame the face was found in, in milliseconds: docs/faces.md#33-videos. */
	bool has_frame_ms;
	uint32_t frame_ms;
	dd_string file_name_of_person; /* Interned metadata name before resolving former names. */
} df_faces_shown;

static inline bool df_faces_shown_has_area(const df_faces_shown* s)
{
	return s->area.width > 0.0 && s->area.height > 0.0;
}

/* A face of the store, where it was found. Reads store. Any thread. */
df_faces_shown df_faces_shown_of(const df_face_store* store, uint32_t face);

/* Formats the unique crop key for s into out and returns a view of out. Any thread. */
dd_string df_faces_crop_key(const df_faces_shown* s, dd_slice_u8 out);

/* A person the collection's files name, as their metadata names them. */
typedef struct df_faces_view_person
{
	dd_string name; /* interned; as most of their pictures spell them */
	uint32_t pictures;
	df_faces_shown face;
	df_array named; /* df_faces_shown: each region naming them, and each picture naming them without one */
} df_faces_view_person;

/* What the Faces view shows, made off the UI thread from the index and face search, and replaced whole. */
typedef struct df_faces_view_model
{
	df_shared shared;            /* kind DF_SHARED_FACES_VIEW_MODEL */
	const df_face_store* store;  /* retained, may be NULL */
	const df_overview* overview; /* retained, may be NULL */
	df_array people;             /* df_faces_view_person, most pictures first */
	df_array hidden_regions;     /* df_faces_shown without a detector match */
	df_array not_face_regions;   /* df_faces_shown without a detector match */
	df_faces_scope scope;        /* the folder Unknown was limited to when this was made */
	df_array scoped_runs;        /* uint8_t (0 or 1), one per run in store */
	df_array named_by_folder;    /* uint32_t: sorted faces of the one group of Unknown the folder's name is
	                                offered for */
} df_faces_view_model;

/* Retains m (or passes NULL through). Any thread. */
const df_faces_view_model* df_faces_view_model_retain(const df_faces_view_model* m);

/* Releases m (NULL is ignored). Any thread. */
void df_faces_view_model_release(const df_faces_view_model* m);

/* Finds person by name (case-insensitive) in m->people, or NULL. Returned pointer lives as long as m is retained. */
const df_faces_view_person* df_faces_view_model_find_person(const df_faces_view_model* m, dd_string name);

/* Works out scope, scoped_runs and named_by_folder from m->store and m->overview. Called during build. */
void df_faces_view_model_limit_to(df_faces_view_model* m, df_faces_scope to);

/* Whether face is in the scope m was made for. Reads m. Any thread. */
bool df_faces_view_model_in_scope(const df_faces_view_model* m, uint32_t face);

/* Builds a retained df_faces_view_model off the UI thread from index, store and overview, limited by scope.
   cancel(cancel_ctx) answers true once the model is no longer wanted. Returns NULL if cancelled or on OOM.
   Caller releases with df_faces_view_model_release. */
const df_faces_view_model* df_make_faces_view_model(struct df_index_state* index, const df_face_store* store,
                                                    const df_overview* overview, df_faces_cancel_fn* cancel,
                                                    void* cancel_ctx, df_faces_scope scope);

/* ---- Name writes plan (docs/faces.md#10-saving-names-to-files) ------------------------------------------------ */

typedef struct df_face_edits_entry
{
	dd_string path; /* interned */
	df_face_name_edits edits;
} df_face_edits_entry;

typedef struct df_face_name_plan
{
	df_array edits; /* df_face_edits_entry */
	size_t named;
	size_t removed;
} df_face_name_plan;

void df_face_name_plan_init(df_face_name_plan* plan);
void df_face_name_plan_free(df_face_name_plan* plan);
dd_status df_plan_person_rename(const df_faces_view_person* person, dd_string to, df_face_name_plan* plan);

/* Plans name edits for every picture whose book decisions differ from its file regions. Caller frees out. */
dd_status df_plan_name_writes(struct df_index_state* index, df_face_book* book, df_face_name_plan* out);

/* ---- Picture naming & search helpers ------------------------------------------------------------------------- */

typedef enum df_picture_naming
{
	DF_PICTURE_NAMING_ANYONE = 0,
	DF_PICTURE_NAMING_SOMEONE_ELSE
} df_picture_naming;

typedef struct df_picture_named
{
	bool named;
	bool next;
} df_picture_named;

typedef struct df_picture_face_target
{
	bool has_face;
	uint32_t face;
	dd_string refusal;
} df_picture_face_target;

typedef struct df_person_word
{
	dd_string text;      /* interned */
	df_array highlights; /* uint32_t pairs or df_text_part */
	int32_t occurrences;
} df_person_word;

/* ---- View records (bound to UI_LIST / UI_TILES) -------------------------------------------------------------- */

typedef enum df_face_row_kind
{
	DF_FACE_ROW_UNKNOWN = 0,
	DF_FACE_ROW_HIDDEN_FACES,
	DF_FACE_ROW_SURNAME,
	DF_FACE_ROW_PERSON,
	DF_FACE_ROW_FILE_PERSON
} df_face_row_kind;

typedef struct df_face_row
{
	uint64_t key;      /* non-zero hash of str_key for UI_USE_KEY */
	dd_string str_key; /* interned: "unknown", "hidden", "p:<id>", "n:<lower>", "s:<lower>" */
	df_face_row_kind what;
	char title[DF_NAME_CAP];
	char detail[DF_LINE_CAP];
	dd_string surname; /* interned; empty if alone */
	df_faces_shown face;
	df_faces_shown previews[3];
	dd_string preview_keys[3]; /* interned crop keys, in paint order */
	uint32_t preview_count;
	df_array overview_people; /* int32_t indices into overview->people */
	df_array file_people;     /* int32_t indices into model->people */
	uint32_t book_person;
	uint32_t icon; /* DF_ICON_* for UI_USE_ICON */
	uint8_t depth; /* 0 for top-level/surname, 1 for grouped under surname */
	uint8_t template_index;
	uint8_t ui_state; /* UI_ITEM_* owned by UI_LIST */
	bool has_children;
} df_face_row;

static inline bool df_face_row_is_named(const df_face_row* r)
{
	return r->what == DF_FACE_ROW_PERSON || r->what == DF_FACE_ROW_FILE_PERSON;
}

typedef struct df_face_cell
{
	uint64_t key;      /* non-zero hash of str_key for UI_USE_KEY */
	dd_string str_key; /* interned crop key */
	df_faces_shown shown;
	char caption[DF_NAME_CAP];
	char detail[DF_LINE_CAP];
	df_member_kind member;
	float score;
	bool hidden;
	bool not_a_face;
	bool probably_not_face;
	uint32_t aspect_w; /* 1, 1 for square face tiles */
	uint32_t aspect_h;
	uint8_t ui_state; /* UI_ITEM_* owned by UI_TILES */
	ld_rectf bounds;
} df_face_cell;

typedef enum df_face_heading_action
{
	DF_HEADING_ACTION_CONFIRM_ALL = 0,
	DF_HEADING_ACTION_NAME,
	DF_HEADING_ACTION_HIDE,
	DF_HEADING_ACTION_NOT_FACES
} df_face_heading_action;

typedef enum df_face_suggestion_action
{
	DF_SUGGESTION_ACTION_CONFIRM = 0,
	DF_SUGGESTION_ACTION_REJECT,
	DF_SUGGESTION_ACTION_NAME,
	DF_SUGGESTION_ACTION_NOT_A_FACE
} df_face_suggestion_action;

typedef struct df_face_heading_button
{
	df_face_heading_action action;
	uint64_t key;
	ld_rectf bounds; /* in view dips; empty if not laid out */
} df_face_heading_button;

typedef struct df_face_heading
{
	char text[DF_LINE_CAP];
	char label[DF_NAME_CAP];
	size_t before;
	df_face_heading_button buttons[2];
	uint32_t button_count;
	ld_rectf bounds;
	dd_string key; /* interned */
} df_face_heading;

static inline bool df_face_heading_has(const df_face_heading* h, df_face_heading_action action)
{
	for (uint32_t i = 0; i < h->button_count; ++i)
	{
		if (h->buttons[i].action == action)
		{
			return true;
		}
	}
	return false;
}

typedef enum df_face_pane
{
	DF_FACE_PANE_GROUPS = 0,
	DF_FACE_PANE_FACES
} df_face_pane;

typedef struct df_face_drop_target
{
	int32_t row;
	bool list;
	bool valid;
} df_face_drop_target;

typedef struct df_face_suggestion_button
{
	df_face_suggestion_action action;
	ld_rectf bounds;
} df_face_suggestion_button;

typedef struct df_face_person_preview
{
	uint64_t key;
	int32_t row;
	char title[DF_NAME_CAP];
	char detail[DF_LINE_CAP];
	uint8_t ui_state;
} df_face_person_preview;

/* Mirror edit kept until the next overview. */
typedef struct df_face_moved
{
	uint32_t face;
	dd_string row_key;   /* interned */
	dd_string offer_key; /* interned */
	float score;
	df_member_kind kind;
	uint64_t generation;
	bool not_a_face;
} df_face_moved;

/* ---- View navigation & lifecycle (UI thread) ----------------------------------------------------------------- */

void df_view_faces_open(df_view_state* s, dd_string person);
void df_view_faces_open_at_face(df_view_state* s, uint32_t face);
void df_view_faces_review_folder(df_view_state* s, dd_string folder);
void df_view_faces_show_all_unknown(df_view_state* s);
void df_view_faces_filter_people(df_view_state* s, dd_string text);
void df_view_faces_set_tile_size(df_view_state* s, int32_t size);
void df_view_faces_model_changed(df_view_state* s);
void df_view_faces_faces_changed(df_view_state* s);
/* A view state about to be freed: the Faces view stops reading it. */
void df_view_faces_forget_model(const df_view_state* s);
void df_view_faces_reset(void);

/* The right-hand inspector/controls view (scanning progress, backup, delete). */
ui_view* df_view_faces_panel_view(void);
uint32_t df_view_faces_panel_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

/* ---- State inspection for commands, agent tools and tests (UI thread) -------------------------------------------- */

df_faces_scope df_view_faces_scope(void);
dd_string df_view_faces_years_person(void);
dd_string df_view_faces_filter_text(void);
dd_string df_view_faces_status_detail(void);
bool df_view_faces_is_current(const df_view_state* s);
dd_string df_view_faces_faces_title(void);
dd_string df_view_faces_faces_detail(void);
bool df_view_faces_reviewing_rows(void);
dd_string df_view_faces_review_person(void);

const df_face_row* df_view_faces_rows(size_t* out_count);
bool df_view_faces_is_row_selected(int32_t row);
int32_t df_view_faces_focus_row(void);
dd_status df_view_faces_selected_rows(df_array* out_indices); /* int32_t */
void df_view_faces_select_rows(df_view_state* s, dd_view_i32 rows);
ld_rectf df_view_faces_row_bounds(int32_t row);
bool df_view_faces_surname_collapsed(dd_string surname);

const df_face_cell* df_view_faces_cells(size_t* out_count);
bool df_view_faces_is_cell_selected(int32_t cell);
int32_t df_view_faces_focus_cell(void);
dd_status df_view_faces_selected_cells(df_array* out_indices); /* int32_t */
void df_view_faces_select_cells(df_view_state* s, dd_view_i32 cells);
void df_view_faces_sync_bounds_from_snapshot(const void* snap);
ld_rectf df_view_faces_cell_bounds(int32_t cell);

const df_face_heading* df_view_faces_headings(size_t* out_count);
ld_rectf df_view_faces_heading_button_bounds(const df_face_heading_button* button);
dd_status df_view_faces_cells_under(int32_t heading, df_array* out_indices); /* int32_t */

size_t df_view_faces_shortcuts_of(int32_t cell, df_face_suggestion_action out[4]);
size_t df_view_faces_suggestion_buttons(int32_t cell, df_face_suggestion_button out[4]);
ld_rectf df_view_faces_suggestion_button_bounds(int32_t index, df_face_suggestion_action action);

const df_faces_view_model* df_view_faces_model(void);
uint64_t df_view_faces_book_generation(void);
uint64_t df_view_faces_grid_revision(void);
bool df_view_faces_book_editable(const df_view_state* s);
df_face_pane df_view_faces_pane_now(void);
void df_view_faces_set_pane(df_face_pane pane);
int32_t df_view_faces_find_row(dd_string key);

/* ---- Helpers shared with view_faces_actions.c (UI thread) -------------------------------------------------------- */

void df_view_faces_hold_rows(void);
void df_view_faces_release_rows(df_view_state* s);
void df_view_faces_build_rows(df_view_state* s);
void df_view_faces_request_model(df_view_state* s);
void df_view_faces_changed(df_view_state* s, bool layout);
void df_view_faces_ensure_row_visible(int32_t row);
bool df_view_faces_can_rename_row(const df_view_state* s, int32_t row);
dd_status df_view_faces_known_names(const df_view_state* s, df_array* out_names); /* dd_string interned */
df_face_ref df_view_faces_ref_of(const df_faces_shown* shown);
df_face_moved df_view_faces_placement_of(uint32_t face);
void df_view_faces_open_items(df_view_state* s, const df_search* search, dd_view_string selection);
void df_view_faces_open_picture_in_folder(df_view_state* s, dd_string path);
const df_faces_shown* df_view_faces_single_selected_face(void);
const df_faces_shown* df_view_faces_face_search_target(void);
dd_string df_view_faces_person_search_target(dd_slice_u8 out);

void df_view_faces_set_open_person(dd_string person);
void df_view_faces_set_filter_text(dd_string text);
void df_view_faces_clear_surname_collapsed(dd_string surname);
void df_view_faces_set_combining(bool combining);
bool df_view_faces_is_combining(void);
void df_view_faces_clear_moved(void);
void df_view_faces_record_moved(const df_face_moved* m);
bool df_view_faces_find_moved(uint32_t face, df_face_moved* out);
void df_view_faces_set_selection_labels(dd_string title, dd_string detail, dd_string confirm_label,
                                        dd_string remove_label, dd_string delete_label);
void df_view_faces_set_panel_progress(dd_string text, bool photos, bool videos, bool pause_visible, df_text_id action,
                                      dd_string book_text, bool delete_enabled);
void df_view_faces_request_crop_for(const df_faces_shown* face, int32_t edge);
const df_image* df_view_faces_find_crop_image(const df_faces_shown* face);

/* ---- Actions & commands (implemented in view_faces_actions.c) ---------------------------------------------------- */

/* docs/faces.md#31-turning-it-on-and-off: turn on/off/pause/delete face search. */
typedef void df_face_bool_fn(void* ctx, bool ok);
void df_turn_on_face_search(df_view_state* s, bool photos, bool videos, df_face_bool_fn* done, void* ctx);
void df_turn_off_face_search(df_view_state* s);
void df_pause_face_search(df_view_state* s, bool paused);
void df_delete_face_data(df_view_state* s, df_face_bool_fn* done, void* ctx);

/* docs/faces.md#65-saving-and-moving-the-face-book: writes the face book to a CSV file at path, or reads one into it,
   on the calling thread - a worker's, as either takes a while. Writes what happened into message (at least a byte),
   followed by a zero, and returns whether it worked: an export the face book's changes overtake asks to be made
   again, and one short of memory fails rather than write part of the book. Any thread. */
bool df_export_face_book_now(df_view_state* s, dd_string path, dd_slice_u8 message);
bool df_import_face_book_now(df_view_state* s, dd_string path, dd_slice_u8 message);
/* The same on DF_QUEUE_WORK, saying what happened in a message box, or nothing once the main window has closed. UI
   thread. */
void df_export_face_book(df_view_state* s, dd_string path);
void df_import_face_book(df_view_state* s, dd_string path);

/* docs/faces.md#93-faces-on-a-picture: name or review a face on a picture. */
typedef void df_picture_named_fn(void* ctx, df_picture_named result);
void df_name_picture_face(df_view_state* s, uint32_t face, df_picture_naming how, bool offer_next,
                          df_picture_named_fn* done, void* ctx);
bool df_review_picture_face(df_view_state* s, uint32_t face, bool confirm);
df_picture_face_target df_only_face_on_picture(df_view_state* s, dd_string path);
void df_review_faces_in(df_view_state* s, dd_string folder);

/* Command availability and labels. */
bool df_view_faces_faces_targeted(void);
dd_string df_view_faces_rename_text(void);
dd_string df_view_faces_confirm_text(void);
dd_string df_view_faces_remove_text(void);
dd_string df_view_faces_delete_text(void);
dd_string df_view_faces_search_tooltip(df_command id, dd_slice_u8 out);

bool df_view_faces_can_rename(const df_view_state* s);
dd_string df_view_faces_placement_destination(const df_view_state* s, dd_slice_u8 out);
void df_view_faces_follow_placement(df_view_state* s);
bool df_view_faces_can_undo_placement(const df_view_state* s);
dd_string df_view_faces_undo_detail(void);
void df_view_faces_undo_placement(df_view_state* s);
bool df_view_faces_can_hide(const df_view_state* s);
bool df_view_faces_can_show_again(const df_view_state* s);
bool df_view_faces_can_mark_not_a_face(const df_view_state* s);
bool df_view_faces_can_reject(const df_view_state* s);
bool df_view_faces_can_name_faces(const df_view_state* s);
bool df_view_faces_can_confirm(const df_view_state* s);
bool df_view_faces_can_search_face(void);
bool df_view_faces_can_search_person(void);
bool df_view_faces_can_open_in_folder(void);
bool df_view_faces_can_delete_pictures(void);
bool df_view_faces_can_save_names(const df_view_state* s);

void df_view_faces_rename(df_view_state* s);
void df_view_faces_hide(df_view_state* s, bool hidden);
void df_view_faces_mark_not_a_face(df_view_state* s);
void df_view_faces_reject(df_view_state* s);
void df_view_faces_name_faces(df_view_state* s);
void df_view_faces_confirm(df_view_state* s);
void df_view_faces_search_face(df_view_state* s);
void df_view_faces_search_person(df_view_state* s);
void df_view_faces_open_in_folder(df_view_state* s);
void df_view_faces_delete_pictures(df_view_state* s);
void df_view_faces_save_names(df_view_state* s);
void df_view_faces_export_data(df_view_state* s);
void df_view_faces_import_data(df_view_state* s);
void df_view_faces_select_all(df_view_state* s);

void df_view_faces_rename_to(df_view_state* s, int32_t row, dd_string name);
void df_view_faces_move_cells_to_row(df_view_state* s, dd_view_i32 cells, int32_t row);
void df_view_faces_move_cells_to_name(df_view_state* s, dd_view_i32 cells, dd_string name);
void df_view_faces_press_heading_button(df_view_state* s, int32_t heading, df_face_heading_action action);
void df_view_faces_drop(df_view_state* s, df_face_pane from, dd_view_i32 items, df_face_drop_target target);
void df_view_faces_review_suggestion(df_view_state* s, int32_t index, const df_faces_shown* target, dd_string person,
                                     df_face_suggestion_action action);
void df_view_faces_apply_placement(df_view_state* s, dd_view_i32 cells, df_face_action action, dd_string name);
void df_view_faces_name_cells(df_view_state* s, dd_view_i32 cells, bool one_face);

dd_string df_view_faces_folder_name_offered(dd_view_i32 cells, dd_slice_u8 out);
void df_view_faces_update_status(const df_view_state* s);
void df_view_faces_update_selection(const df_view_state* s);

dd_string df_view_faces_heading_action_text(df_face_heading_action action);
dd_string df_view_faces_heading_action_hint(df_face_heading_action action);
df_icon df_view_faces_heading_action_icon(df_face_heading_action action);
dd_string df_view_faces_suggestion_action_text(df_face_suggestion_action action, dd_slice_u8 out);

void df_view_faces_model_arrived_for_tests(df_view_state* s, const df_faces_view_model* model);
void df_view_faces_click_cell_for_tests(df_view_state* s, int32_t cell, bool shift, bool ctrl);
void df_view_faces_layout_for_tests(df_view_state* s, ld_size size);
void df_view_faces_key_down_for_tests(df_view_state* s, uint32_t key, uint16_t mods);
void df_view_faces_toggle_surname_for_tests(df_view_state* s, int32_t row);
void df_view_faces_scroll_for_tests(df_view_state* s, int32_t y);
bool df_view_faces_render_people_for_tests(df_view_state* s, ld_size size, dd_slice_u8 out_long, dd_slice_u8 out_short);
dd_string df_view_faces_bubble_cell_for_tests(df_view_state* s, int32_t cell, dd_slice_u8 out);
int32_t df_view_faces_scroll_y_for_tests(void);
bool df_view_faces_wheel_for_tests(df_view_state* s, int32_t delta_y);
void df_view_faces_click_heading_for_tests(df_view_state* s, int32_t heading);
dd_string df_view_faces_status(void);

#ifdef __cplusplus
}
#endif

#endif
