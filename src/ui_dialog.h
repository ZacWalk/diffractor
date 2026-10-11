// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Dialog management and layout over libdesktop's ui_dialog_show. Provides the generic
// modal dialog (title, icon, Markdown text, optional UI_FORM, up to four buttons), the status
// dialog for background work with optional Cancel, extra row kinds for C++ controls that do not
// map onto UI_FORM, and what the agent tools read to find the open dialog.

#ifndef DF_UI_DIALOG_H
#define DF_UI_DIALOG_H

#include "df_base.h"
#include "app_icons.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/window.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* The content comes first in the keyboard order; the caption row supplies the title and window Close. */
#define DF_DIALOG_CONTENT(rows, spacing) {.kind = UI_COLUMN, .children = (rows), .dock = UI_FILL, .gap = (spacing)}
#define DF_DIALOG_CLOSE(block, member, button_id, button_flags)                                                        \
	{.kind = UI_BUTTON,                                                                                                \
	 .id = (button_id),                                                                                                \
	 .icon = DF_ICON_CLOSE,                                                                                            \
	 .label = DF_T_BUTTON_CLOSE,                                                                                       \
	 .width = 32,                                                                                                      \
	 .height = 32,                                                                                                     \
	 .style = UI_BUTTON_ICON,                                                                                          \
	 .state = offsetof(block, member),                                                                                 \
	 .flags = (button_flags) | UI_BUTTON_ICON_ONLY}

/* ---- Generic dialog contract (ui-architecture.md section 4) --------------------------------------------------- */

typedef enum df_dialog_button
{
	DF_DIALOG_OK = 1,
	DF_DIALOG_CANCEL,
	DF_DIALOG_YES,
	DF_DIALOG_NO,
	DF_DIALOG_RETRY,
	DF_DIALOG_CUSTOM1,
	DF_DIALOG_CUSTOM2,
	DF_DIALOG_CUSTOM3
} df_dialog_button;

/* Called on the UI thread after the dialog closes. button is the df_dialog_button pressed, or DF_DIALOG_CANCEL when
   dismissed without picking a choice. */
typedef void df_dialog_fn(void* ctx, uint32_t button);

typedef struct df_dialog_spec
{
	dd_string title;
	uint32_t icon;                    /* df_icon */
	dd_string text;                   /* Markdown */
	const ui_form_field* form_fields; /* optional: a UI_FORM over form_struct (ui/bind.h's ui_form, ui_bind_form) */
	uint32_t form_field_count;
	void* form_struct;          /* the caller's, read and written by the form; lives until the callback */
	dd_slice_u8 multiline_text; /* instead of a form: zero-terminated buffer updated only on OK; lives until callback */
	uint32_t multiline_label;   /* string id */
	uint32_t suggestions_label;
	dd_string suggestions;    /* words toggled in the multiline draft */
	uint32_t buttons[4];      /* df_dialog_button; 0 ends */
	dd_string button_text[4]; /* empty: the button's own word */
	uint32_t button_tip[4];
	uint32_t default_button;
	float width;     /* dips; 0: the theme's */
	bool shows_work; /* a status of work under way, not a question: the agent waits it out */
} df_dialog_spec;

/* Shows the generic dialog over df_frame_window(). Replacing any already-open generic dialog (closing it with
   DF_DIALOG_CANCEL). Never waits; calls fn(ctx, button) on the UI thread when closed. Shown (DD_OK), fn runs exactly
   once; not shown (any other status), fn never runs and ctx is still the caller's to free. UI thread only. */
dd_status df_dialog_show(const df_dialog_spec* spec, df_dialog_fn* fn, void* ctx);
dd_status df_dialog_show_in_window_for_test(ui_window* w, const df_dialog_spec* spec, df_dialog_fn* fn, void* ctx);
void df_dialog_set_window_for_test(ui_window* w);

/* The window dialogs show over: the frame's, or the one a test has set. NULL before the frame has one. UI thread. */
ui_window* df_dialog_window(void);

/* Shows an OK message dialog. fn and ctx may be NULL. UI thread only. */
dd_status df_dialog_message(uint32_t icon, dd_string title, dd_string text, df_dialog_fn* fn, void* ctx);

/* Shows an OK / Cancel confirmation dialog. ok_text empty uses the default OK word. UI thread only. */
dd_status df_dialog_confirm(uint32_t icon, dd_string title, dd_string text, dd_string ok_text, df_dialog_fn* fn,
                            void* ctx);
void df_dialog_confirm_cancel(dd_string operation, df_dialog_fn* fn, void* ctx);

/* ---- Status dialog (work under way) -------------------------------------------------------------------------- */

/* Shows the status dialog with an indeterminate or determinate progress bar and optional Cancel button.
   on_cancel(ctx, DF_DIALOG_CANCEL) is called if the user cancels. UI thread only. */
dd_status df_dialog_status_show(uint32_t icon, dd_string text, bool can_cancel, df_dialog_fn* on_cancel, void* ctx);

/* Updates the status dialog's text and progress (total == 0 for indeterminate). No-op if not open. UI thread only. */
void df_dialog_status_update(dd_string text, int64_t done, int64_t total);

/* Closes the status dialog without invoking on_cancel. No-op if not open. UI thread only. */
void df_dialog_status_close(void);

/* Detaches the matching callback without closing the view. UI thread, during shutdown. */
void df_dialog_status_forget_context(void* ctx);

/* ---- Agent and inspection helpers (app_mcp_ui.c) ------------------------------------------------------------- */

/* Whether any dialog (generic, status, or tracked custom view) is currently open. UI thread only. */
bool df_dialog_is_open(void);

/* The frontmost open dialog view, or NULL when none is open. UI thread only. */
ui_view* df_dialog_current(void);

/* Monotonically increasing counter incremented each time a dialog opens or tracks. UI thread only. */
uint64_t df_dialog_generation(void);

/* Whether the frontmost open dialog shows background work under way (agent waits it out). UI thread only. */
bool df_dialog_shows_work(void);

/* Registers or unregisters a custom dialog view (shown via ui_dialog_show) so df_dialog_is_open() and
   df_dialog_current() see it. UI thread only. */
void df_dialog_track(ui_view* view, bool shows_work);
void df_dialog_untrack(ui_view* view);

/* ---- Extra row kinds for C++ dialog controls that do not map onto UI_FORM ------------------------------------ */

typedef enum df_dialog_extra_kind
{
	DF_DIALOG_EXTRA_NONE = 0,
	/* Two images side by side with Before / After labels. */
	DF_DIALOG_EXTRA_BEFORE_AFTER,
	/* Strip of up to 7 selection thumbnails + "+N" overflow badge. */
	DF_DIALOG_EXTRA_THUMBNAILS,
	/* Wrapping row of clickable/checkable word chips. */
	DF_DIALOG_EXTRA_WORD_CHIPS,
	/* Two integer numbers separated by "of" (e.g. track X of Y). */
	DF_DIALOG_EXTRA_NUM_PAIR,
	/* Desktop-aspect wallpaper preview image with maximize toggle. */
	DF_DIALOG_EXTRA_WALLPAPER
} df_dialog_extra_kind;

typedef void df_dialog_word_fn(void* ctx, dd_string word);
typedef bool df_dialog_word_checked_fn(void* ctx, dd_string word);

typedef struct df_dialog_extra_row
{
	df_dialog_extra_kind kind;
	dd_string label;
	union
	{
		void (*before_after)(const ui_paint_event* paint, ld_rect before, ld_rect after);
		struct
		{
			const df_image* const* images;
			size_t image_count;
			size_t total_count;
		} thumbnails;
		struct
		{
			dd_view_string words;
			df_dialog_word_fn* on_word;
			df_dialog_word_checked_fn* is_checked;
			void* ctx;
		} word_chips;
		struct
		{
			int32_t* first;
			int32_t* second;
		} num_pair;
		struct
		{
			const df_image* image;
			const bool* maximize;
		} wallpaper;
	} data;
} df_dialog_extra_row;

typedef struct df_dialog_extra_list
{
	const df_dialog_extra_row* p;
	size_t len;
} df_dialog_extra_list;

/* Shows a generic dialog with optional extra non-form rows rendered in the dialog's canvas/extra area.
   The images/pointers in extras must outlive the dialog until its callback runs. UI thread only. */
dd_status df_dialog_show_ex(const df_dialog_spec* spec, df_dialog_extra_list extras, df_dialog_fn* fn, void* ctx);

/* Resets module state (for tests). UI thread only. */
void df_dialog_reset(void);

draw_simple_transform df_before_after_preview_destination_transform(draw_simple_transform source_transform);

#ifdef __cplusplus
}
#endif

#endif
