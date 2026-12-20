// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The read-only document the selection panel shows for a file Diffractor has no viewer
// for: the head of its bytes as text when they read as text, and as a hex dump when they do not,
// laid out in rows, selected and copied. Decoding is pure and runs on a load thread; layout and the
// selection belong to the UI thread. No drawing and no I/O - ui_document.h draws it, and
// docs/selection-controls.md owns the behaviour.

#ifndef DF_MODEL_DOCUMENT_H
#define DF_MODEL_DOCUMENT_H

#include "df_base.h"
#include "libdesktop/text/syntax.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum df_document_encoding
{
	DF_DOC_ENC_BINARY = 0,
	DF_DOC_ENC_UTF8,
	DF_DOC_ENC_UTF16LE,
	DF_DOC_ENC_UTF16BE,
	DF_DOC_ENC_WINDOWS_1252,
} df_document_encoding;

/* A place in the document: a line and a byte offset into its UTF-8. In a hex dump the line is a row of
   the dump and the offset a column of its text, which is ASCII. */
typedef struct df_document_position
{
	int32_t line;
	int32_t offset;
} df_document_position;

static inline bool df_document_position_eq(df_document_position a, df_document_position b)
{
	return a.line == b.line && a.offset == b.offset;
}

static inline int32_t df_document_position_cmp(df_document_position a, df_document_position b)
{
	if (a.line != b.line)
	{
		return a.line < b.line ? -1 : 1;
	}
	if (a.offset != b.offset)
	{
		return a.offset < b.offset ? -1 : 1;
	}
	return 0;
}

typedef struct df_document_line_span
{
	uint32_t start;
	uint32_t length;
} df_document_line_span;

/* The decoded text of a file. Immutable once made, so a load thread builds it and hands it over.
   Freed whole with df_document_text_free. */
typedef struct df_document_text
{
	df_document_encoding encoding;
	txt_language language;
	bool csv;
	/* UTF-8 without its line breaks; lines index into it. */
	dd_string text;
	uint8_t* text_buf;
	size_t text_cap;
	const dd_allocator* alloc;
	df_array lines;   /* df_document_line_span */
	df_array cookies; /* uint32_t: highlighter state at start of each line; empty if stateless */
} df_document_text;

void df_document_text_init(df_document_text* self);
void df_document_text_free(df_document_text* self);

static inline bool df_document_text_is_text(const df_document_text* self)
{
	return self->encoding != DF_DOC_ENC_BINARY;
}

static inline dd_string df_document_text_line(const df_document_text* self, size_t i)
{
	const df_document_line_span* span = (const df_document_line_span*)df_array_at(&self->lines, i);
	return dd_string_make(self->text.p + span->start, span->length);
}

/* Reads the head of a file as text. Bytes that do not read as text - or text_allowed false - leave the
   encoding binary and the text empty, and the document is a hex dump of the bytes themselves. The
   extension, with or without its dot, chooses the highlighter.
   Initializes and writes *out; caller frees with df_document_text_free. */
dd_status df_decode_document(dd_view_u8 bytes, dd_string extension, bool text_allowed, df_document_text* out);

/* The columns a code point takes in a monospaced font: two for the wide East Asian ranges and emoji,
   none for combining marks, joiners and variation selectors, one for anything else. */
int32_t df_document_column_width(uint32_t cp);

/* One code point of a row as it is drawn: where it starts in the source line, where in the drawn
   text, and at which column. A row's cells end with one for the row's end. */
typedef struct df_document_cell
{
	uint32_t source;
	uint32_t display;
	int32_t column;
} df_document_cell;

typedef struct df_document_row_text
{
	df_array display; /* uint8_t */
	df_array cells;   /* df_document_cell */
	/* The drawn text of a dump, which a copy takes, rather than the source text. */
	bool is_dump;
} df_document_row_text;

void df_document_row_text_init(df_document_row_text* self);
void df_document_row_text_free(df_document_row_text* self);

static inline dd_string df_document_row_text_display(const df_document_row_text* self)
{
	return dd_string_make(self->display.p, self->display.count);
}

typedef struct df_document_text_row
{
	uint32_t line;
	uint32_t begin;
	uint32_t end;
} df_document_text_row;

enum
{
	DF_DOC_TAB_SIZE = 4,
	/* A line longer than this is drawn without syntax colouring: a minified file is one line, and
	   colouring a row starts from the start of its line. */
	DF_DOC_MAX_HIGHLIGHTED_LINE = 16 * 1024
};

/* A document's layout and selection. Text wraps at word boundaries to the columns it is given; a dump
   shows as many bytes a row as it is given. Every call that needs the bytes of a dump is passed them,
   because they belong to whoever loaded them. UI thread. */
typedef struct df_document_state
{
	df_document_text text;
	df_array rows; /* df_document_text_row */
	int32_t columns;
	size_t byte_count;
	df_document_position anchor;
	df_document_position caret;
	/* Set by a press on the document and cleared by any other press in the view. Copy and Select all
	   act on the document only while it is set. */
	bool focused;
} df_document_state;

/* Initializes state, taking ownership of *text (zeroes *text). */
void df_document_state_init(df_document_state* self, df_document_text* text);
void df_document_state_free(df_document_state* self);

static inline bool df_document_state_is_text(const df_document_state* self)
{
	return df_document_text_is_text(&self->text);
}

/* Text: wraps to `columns` characters a row. Dump: `columns` bytes a row over byte_count bytes.
   A dump laid out at a new width loses its selection, whose columns no longer name the same bytes. */
dd_status df_document_state_layout(df_document_state* self, int32_t columns, size_t byte_count);

static inline int32_t df_document_state_columns(const df_document_state* self)
{
	return self->columns;
}

size_t df_document_state_row_count(const df_document_state* self);

/* Fills *out with the display text and cells for row. Caller initializes/frees *out. */
dd_status df_document_state_row_text(const df_document_state* self, size_t row, dd_view_u8 bytes,
                                     df_document_row_text* out);

/* The document line a row shows: its own index in a dump. */
int32_t df_document_state_row_line(const df_document_state* self, size_t row);
size_t df_document_state_row_of(const df_document_state* self, df_document_position pos);

/* The position nearest a column of a row, rounding to the closer side of the character it lands on. */
df_document_position df_document_state_position_at(const df_document_state* self, size_t row, double column,
                                                   dd_view_u8 bytes);

/* The character a column of a row falls on - what a double click selects the word of - where
   position_at gives the gap nearest it. Past the end of the row, its last character. */
df_document_position df_document_state_character_at(const df_document_state* self, size_t row, double column,
                                                    dd_view_u8 bytes);

/* The drawn text of one row of a dump: the offset, then the bytes in hex, then the bytes as ASCII.
   Writes into out (must hold at least df_document_dump_row_chars(bytes_per_row) bytes). */
int32_t df_document_dump_ascii_column(int32_t bytes_per_row);
int32_t df_document_dump_row_chars(int32_t bytes_per_row);
dd_status df_document_dump_row(dd_view_u8 bytes, int32_t bytes_per_row, size_t row, dd_slice_u8 out,
                               dd_string* out_line);

static inline bool df_document_state_has_selection(const df_document_state* self)
{
	return !df_document_position_eq(self->anchor, self->caret);
}

static inline void df_document_state_selection(const df_document_state* self, df_document_position* out_from,
                                               df_document_position* out_to)
{
	if (df_document_position_cmp(self->anchor, self->caret) < 0)
	{
		*out_from = self->anchor;
		*out_to = self->caret;
	}
	else
	{
		*out_from = self->caret;
		*out_to = self->anchor;
	}
}

static inline void df_document_state_select(df_document_state* self, df_document_position from, df_document_position to)
{
	self->anchor = from;
	self->caret = to;
}

static inline void df_document_state_clear_selection(df_document_state* self)
{
	self->anchor.line = 0;
	self->anchor.offset = 0;
	self->caret.line = 0;
	self->caret.offset = 0;
}

void df_document_state_select_all(df_document_state* self, dd_view_u8 bytes);
void df_document_state_select_word(df_document_state* self, df_document_position at, dd_view_u8 bytes);

/* Writes the selected text into arena and sets *out to a view of it (valid as long as arena lives). */
dd_status df_document_state_selected_text(const df_document_state* self, dd_view_u8 bytes, dd_arena* arena,
                                          dd_string* out);

#ifdef __cplusplus
}
#endif

#endif
