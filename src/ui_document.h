// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Presents decoded documents (model_document) as a libdesktop view or embedded canvas:
// UI_CODE bound with ui_bind_document for text, UI_MARKDOWN for Markdown, and a UI_CANVAS drawing
// model_document's layout for hex dumps and source-preserving views, with selection, copy and search.

#ifndef DF_UI_DOCUMENT_H
#define DF_UI_DOCUMENT_H

#include "df_base.h"
#include "libdesktop/text/buffer.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/theme.h"
#include "model_document.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DF_DOC_FIND_CAP = 256
};

struct df_display_state;
enum
{
	DF_CSV_COLUMNS = 16
};
typedef struct df_csv_preview
{
	df_array rows;
	df_array storage;
	ui_field fields[DF_CSV_COLUMNS + 1];
	uint32_t columns;
} df_csv_preview;

void df_csv_clear(df_csv_preview* csv);
dd_status df_csv_build(df_csv_preview* csv, const df_document_text* text);
ui_binding df_csv_binding(df_csv_preview* csv);

typedef struct df_preview
{
	ui_box_state panel;
	ui_label_state title;
	char caption[512];
	ui_button_state source, hex_button, wrap, render, expand;
	ui_switch_state modes;
	ui_code_state code;
	char find[DF_DOC_FIND_CAP];
	ui_hex_state hex;
	ui_table_state archive;
	df_csv_preview csv;
	ui_scroll_state scroll;
	ui_markdown_state markdown;
	struct df_display_state* display;
	uint32_t generation;
	bool ready;
	uint64_t failed_member; /* the archive's row whose failure the caption tells */
} df_preview;

enum
{
	DF_PREVIEW_PANEL = 9000,
	DF_PREVIEW_TITLE,
	DF_PREVIEW_SOURCE,
	DF_PREVIEW_HEX,
	DF_PREVIEW_WRAP,
	DF_PREVIEW_RENDER,
	DF_PREVIEW_EXPAND,
	DF_PREVIEW_MODES,
	DF_PREVIEW_CODE,
	DF_PREVIEW_BYTES,
	DF_PREVIEW_TABLE,
	DF_PREVIEW_SCROLL,
	DF_PREVIEW_MARKDOWN
};

// clang-format off
#define DF_PREVIEW_ROWS(block, options) \
	{.kind=UI_COLUMN, .children=2, .id=DF_PREVIEW_PANEL, .flags=options, .grow=1, .gap=4, .state=offsetof(block, preview.panel)}, \
	{.kind=UI_ROW, .children=6, .gap=4}, \
	{.kind=UI_LABEL, .id=DF_PREVIEW_TITLE, .grow=1, .state=offsetof(block, preview.title), \
	 .buffer=offsetof(block, preview.caption), .capacity=sizeof(((block*)0)->preview.caption)}, \
	{.kind=UI_BUTTON, .id=DF_PREVIEW_RENDER, .text=DD_STR("Preview"), .state=offsetof(block, preview.render)}, \
	{.kind=UI_BUTTON, .id=DF_PREVIEW_SOURCE, .text=DD_STR("Text"), .state=offsetof(block, preview.source)}, \
	{.kind=UI_BUTTON, .id=DF_PREVIEW_HEX, .text=DD_STR("Hex"), .state=offsetof(block, preview.hex_button)}, \
	{.kind=UI_BUTTON, .id=DF_PREVIEW_WRAP, .text=DD_STR("Wrap"), .state=offsetof(block, preview.wrap)}, \
	{.kind=UI_BUTTON, .id=DF_PREVIEW_EXPAND, .command=DF_CMD_VIEW_FULLSCREEN, .style=UI_BUTTON_ICON, \
	 .icon=DF_ICON_FULLSCREEN, .state=offsetof(block, preview.expand)}, \
	{.kind=UI_SWITCH, .children=5, .id=DF_PREVIEW_MODES, .grow=1, .state=offsetof(block, preview.modes)}, \
	{.kind=UI_SPACER}, \
	{.kind=UI_CODE, .id=DF_PREVIEW_CODE, .min_height=200, .flags=UI_READ_ONLY|UI_FOCUSABLE, \
	 .buffer=offsetof(block, preview.find), .capacity=DF_DOC_FIND_CAP, .state=offsetof(block, preview.code)}, \
	{.kind=UI_HEX, .id=DF_PREVIEW_BYTES, .min_height=280, .flags=UI_READ_ONLY|UI_FOCUSABLE, .state=offsetof(block, preview.hex)}, \
	{.kind=UI_TABLE, .id=DF_PREVIEW_TABLE, .min_height=320, .flags=UI_FOCUSABLE, .state=offsetof(block, preview.archive)}, \
	{.kind=UI_SCROLL, .id=DF_PREVIEW_SCROLL, .children=1, .style=UI_SCROLL_VERTICAL, .min_height=280, .state=offsetof(block, preview.scroll)}, \
	{.kind=UI_MARKDOWN, .id=DF_PREVIEW_MARKDOWN, .flags=UI_SELECTABLE|UI_FOCUSABLE, .state=offsetof(block, preview.markdown)}
// clang-format on

void df_preview_sync(df_preview* p, ui_view* view, struct df_display_state* display, dd_string name, bool archive);
void df_preview_clear(df_preview* p, ui_view* view);
/* The table's row was opened: true when it is a C64 file in the archive on display, which then loads. UI thread. */
struct df_view_state;
bool df_preview_open(const df_preview* p, const struct df_view_state* s, uint32_t id, uint64_t row);
bool df_preview_press(df_preview* p, ui_view* view, uint32_t id);
void df_preview_resize(df_preview* p, ui_view* view);

/* ---- Canvas state for model_document layout (hex dumps & source-preserving text) ----------------------------- */

typedef struct df_document_canvas_state
{
	df_document_state* doc; /* borrowed, or owned when owns_doc is true */
	dd_view_u8 bytes;       /* borrowed bytes for hex dump */
	uint8_t* owned_bytes;   /* optional owned copy from df_alloc() */
	size_t owned_bytes_cap;
	const dd_allocator* alloc;
	bool owns_doc;

	float line_height_dip;
	double char_width_dip;
	float dump_width_dip;
	float layout_width_dip;
	float scroll_y;
	float viewport_h;
	bool tracking;
	bool allow_select;
	uint32_t generation;

	char find_query[DF_DOC_FIND_CAP];
	df_document_position find_at;
} df_document_canvas_state;

void df_document_canvas_init(df_document_canvas_state* self, bool allow_select);
void df_document_canvas_free(df_document_canvas_state* self);

/* Binds a borrowed df_document_state and borrowed bytes to the canvas. */
void df_document_canvas_set_borrowed(df_document_canvas_state* self, df_document_state* doc, dd_view_u8 bytes);

/* Creates an owned binary dump df_document_state from a copy of bytes. */
dd_status df_document_canvas_set_dump_bytes(df_document_canvas_state* self, dd_view_u8 bytes);

/* Computes layout for width_dip and returns total content height in dips. */
float df_document_canvas_measure(df_document_canvas_state* self, draw_text_cache* text_cache, draw_font code_font,
                                 float scale, float width_dip);

/* Maps a point in canvas dips to a document position. */
df_document_position df_document_canvas_position_from_point(const df_document_canvas_state* self, ld_rectf bounds,
                                                            ld_pointf loc, bool character);

/* Paints the visible rows of self->doc inside bounds (canvas dips). */
void df_document_canvas_paint(df_document_canvas_state* self, const ui_paint_event* p, const ui_theme* theme,
                              draw_font code_font, ld_rectf bounds);

/* Handles pointer input (press, move, release, double-click, wheel) in canvas dips. Returns true if handled. */
bool df_document_canvas_pointer(df_document_canvas_state* self, ld_rectf bounds, const ui_input* in,
                                bool* out_need_redraw);

/* Handles keyboard input (Ctrl+C copy, Ctrl+A select all, Escape) on the canvas. Returns true if handled. */
bool df_document_canvas_key(df_document_canvas_state* self, uint16_t key, uint16_t mods, bool* out_need_redraw);

/* Copies the current selection to the system clipboard. Returns DD_OK if copied, DD_NOT_FOUND if no selection. */
dd_status df_document_canvas_copy(const df_document_canvas_state* self);

/* Finds the next occurrence of query (UTF-8) from the current caret/find_at and selects it.
   Returns true if a match was found. */
bool df_document_canvas_find(df_document_canvas_state* self, dd_string query, bool forward);

/* Answers UI_Q_SNAPSHOT for the document canvas. */
dd_status df_document_canvas_snapshot(const df_document_canvas_state* self, ld_rectf bounds, ui_reply* reply);

/* ---- Self-contained document view (UI_SWITCH: UI_CODE / UI_MARKDOWN / UI_CANVAS) ----------------------------- */

enum
{
	DF_DOC_ID_SWITCH = 1,
	DF_DOC_ID_CODE = 2,
	DF_DOC_ID_MARKDOWN = 3,
	DF_DOC_ID_CANVAS = 4
};

typedef enum df_document_view_mode
{
	DF_DOC_MODE_CODE = 0,
	DF_DOC_MODE_MARKDOWN = 1,
	DF_DOC_MODE_CANVAS = 2
} df_document_view_mode;

typedef struct df_document_view
{
	ui_view view;
	ui_switch_state switcher;
	ui_code_state code;
	char find_buf[DF_DOC_FIND_CAP];
	ui_markdown_state markdown;
	ui_canvas_state canvas;

	txt_buffer* buffer;
	df_document_canvas_state canvas_state;
	uint32_t generation;
	draw_font code_font;
} df_document_view;

/* Initializes a df_document_view block (must be zeroed or uninitialized; sets view.def/count/size). */
dd_status df_document_view_init(df_document_view* self, dd_string name);

/* Frees owned txt_buffer and canvas resources. Call after UI_EV_CLOSED. */
void df_document_view_free(df_document_view* self);

/* Binds doc + bytes to the view, choosing UI_MARKDOWN, UI_CODE (with UI_DOC_WRAP | UI_DOC_NAVIGATE), or
   UI_CANVAS (for hex dumps / binary). Calls ui_update on the view if shown. */
dd_status df_document_view_bind(df_document_view* self, df_document_state* doc, dd_view_u8 bytes);

/* The view callback for df_document_view. */
uint32_t df_document_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

#ifdef __cplusplus
}
#endif

#endif
