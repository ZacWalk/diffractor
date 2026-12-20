// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Document view and canvas implementation over model_document and libdesktop's UI_CODE,
// UI_MARKDOWN and UI_CANVAS kinds, keeping selection, copy, search and syntax/hex-dump colouring.

#include "ui_document.h"

#include "app_colors.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/syntax.h"
#include "libdesktop/text/wildcard.h"
#include "libdesktop/ui/snapshot.h"

#include <float.h>
#include <math.h>
#include <string.h>

enum
{
	DF_DOC_PADDING_PX = 4,
	DF_DOC_BYTE_STEP = 4,
	DF_DOC_MAX_BYTES_PER_LINE = 32,
	DF_DOC_SAMPLE_CHARS = 64,
	DF_DOC_MIN_COLUMNS = 8
};

/* ---- Colour slots & palette ---------------------------------------------------------------------------------- */

typedef enum df_doc_colour_slot
{
	DF_SLOT_BASE = 0,
	DF_SLOT_DIM,
	DF_SLOT_CONTROL,
	DF_SLOT_HIGH_BYTE,
	DF_SLOT_KEYWORD,
	DF_SLOT_COMMENT,
	DF_SLOT_NUMBER,
	DF_SLOT_STRING,
	DF_SLOT_PREPROCESSOR,
	DF_SLOT_HEADING1,
	DF_SLOT_HEADING2,
	DF_SLOT_HEADING3,
	DF_SLOT_BOLD,
	DF_SLOT_ITALIC,
	DF_SLOT_LINK,
	DF_SLOT_MUTED,
	DF_SLOT_BULLET,
	DF_SLOT_COUNT
} df_doc_colour_slot;

static df_doc_colour_slot slot_of_style(txt_style style)
{
	switch (style)
	{
	case TXT_STYLE_CODE_KEYWORD:
	case TXT_STYLE_CODE_CONTROL: return DF_SLOT_KEYWORD;
	case TXT_STYLE_CODE_COMMENT:
	case TXT_STYLE_MD_QUOTE: return DF_SLOT_COMMENT;
	case TXT_STYLE_CODE_NUMBER: return DF_SLOT_NUMBER;
	case TXT_STYLE_CODE_STRING:
	case TXT_STYLE_CODE_ESCAPE:
	case TXT_STYLE_MD_CODE: return DF_SLOT_STRING;
	case TXT_STYLE_CODE_PREPROCESSOR: return DF_SLOT_PREPROCESSOR;
	case TXT_STYLE_MD_HEADING1: return DF_SLOT_HEADING1;
	case TXT_STYLE_MD_HEADING2: return DF_SLOT_HEADING2;
	case TXT_STYLE_MD_HEADING3: return DF_SLOT_HEADING3;
	case TXT_STYLE_MD_BOLD: return DF_SLOT_BOLD;
	case TXT_STYLE_MD_ITALIC: return DF_SLOT_ITALIC;
	case TXT_STYLE_MD_LINK_TEXT: return DF_SLOT_LINK;
	case TXT_STYLE_MD_LINK_URL:
	case TXT_STYLE_MD_MARKER: return DF_SLOT_MUTED;
	case TXT_STYLE_MD_BULLET: return DF_SLOT_BULLET;
	case TXT_STYLE_MAIN_WND_CLR:
	case TXT_STYLE_TOOL_WND_CLR:
	case TXT_STYLE_WHITE_SPACE:
	case TXT_STYLE_NORMAL_BKGND:
	case TXT_STYLE_NORMAL_TEXT:
	case TXT_STYLE_SEL_MARGIN:
	case TXT_STYLE_SEL_BKGND:
	case TXT_STYLE_SEL_TEXT:
	case TXT_STYLE_ERROR_BKGND:
	case TXT_STYLE_ERROR_TEXT:
	case TXT_STYLE_CODE_OPERATOR:
	case TXT_STYLE_CODE_TYPE:
	case TXT_STYLE_CODE_FUNCTION:
	case TXT_STYLE_CODE_IDENTIFIER:
	case TXT_STYLE_CODE_CONSTANT: return DF_SLOT_BASE;
	}
	return DF_SLOT_BASE;
}

static draw_color color_from_bgr(uint32_t bgr)
{
	const uint32_t r = (bgr >> 16) & 0xFFu;
	const uint32_t g = (bgr >> 8) & 0xFFu;
	const uint32_t b = bgr & 0xFFu;
	return draw_color_rgba8(r, g, b, 255u);
}

static void make_palette(const ui_theme* theme, draw_color out[DF_SLOT_COUNT])
{
	const draw_color fg = ui_color_draw(theme->text);
	out[DF_SLOT_BASE] = fg;
	out[DF_SLOT_DIM] = draw_color_with_alpha(fg, fg.a * 0.77f);
	out[DF_SLOT_CONTROL] = draw_color_lighten(ui_color_draw(theme->selection), 0.22f);
	out[DF_SLOT_HIGH_BYTE] = draw_color_lighten(df_color_duplicate_background(), 0.66f);
	out[DF_SLOT_KEYWORD] = color_from_bgr(UINT32_C(0x569CD6));
	out[DF_SLOT_COMMENT] = color_from_bgr(UINT32_C(0x6A9955));
	out[DF_SLOT_NUMBER] = color_from_bgr(UINT32_C(0xB5CEA8));
	out[DF_SLOT_STRING] = color_from_bgr(UINT32_C(0xCE9178));
	out[DF_SLOT_PREPROCESSOR] = color_from_bgr(UINT32_C(0xC586C0));
	out[DF_SLOT_HEADING1] = color_from_bgr(UINT32_C(0x4FC1FF));
	out[DF_SLOT_HEADING2] = color_from_bgr(UINT32_C(0x569CD6));
	out[DF_SLOT_HEADING3] = color_from_bgr(UINT32_C(0x9CDCFE));
	out[DF_SLOT_BOLD] = color_from_bgr(UINT32_C(0xDCDCAA));
	out[DF_SLOT_ITALIC] = color_from_bgr(UINT32_C(0xD7BA7D));
	out[DF_SLOT_LINK] = color_from_bgr(UINT32_C(0x4FC1FF));
	out[DF_SLOT_MUTED] = color_from_bgr(UINT32_C(0x9D9D9D));
	out[DF_SLOT_BULLET] = color_from_bgr(UINT32_C(0x6796E6));
}

static df_doc_colour_slot byte_slot(uint8_t b)
{
	if (b == ' ' || b == '\t')
	{
		return DF_SLOT_BASE;
	}
	if (b < 32)
	{
		return DF_SLOT_CONTROL;
	}
	if (b >= 127)
	{
		return DF_SLOT_HIGH_BYTE;
	}
	return DF_SLOT_BASE;
}

static void dump_slots(uint8_t* slots, size_t slot_count, dd_view_u8 bytes, int32_t bytes_per_row, size_t row)
{
	const size_t dim_n = slot_count < 8 ? slot_count : 8;
	for (size_t i = 0; i < dim_n; ++i)
	{
		slots[i] = (uint8_t)DF_SLOT_DIM;
	}

	if (bytes_per_row <= 0)
	{
		return;
	}
	const size_t start = row * (size_t)bytes_per_row;
	if (start >= bytes.len)
	{
		return;
	}

	size_t limit = bytes.len - start;
	if (limit > (size_t)bytes_per_row)
	{
		limit = (size_t)bytes_per_row;
	}
	const size_t ascii = (size_t)df_document_dump_ascii_column(bytes_per_row);

	for (size_t j = 0; j < limit; ++j)
	{
		const df_doc_colour_slot slot = byte_slot(bytes.p[start + j]);
		if (slot == DF_SLOT_BASE)
		{
			continue;
		}
		const size_t hex = 10 + j * 3 + j / 8;
		const size_t chr = ascii + j + j / 8;
		if (hex + 1 < slot_count)
		{
			slots[hex] = (uint8_t)slot;
			slots[hex + 1] = (uint8_t)slot;
		}
		if (chr < slot_count)
		{
			slots[chr] = (uint8_t)slot;
		}
	}
}

static bool is_control_at(dd_string line, uint32_t at)
{
	if (at >= line.len)
	{
		return false;
	}
	const uint8_t b = line.p[at];
	if (b < 0x20)
	{
		return b != '\t';
	}
	if (b == 0x7F)
	{
		return true;
	}
	return b == 0xC2 && (size_t)at + 1 < line.len && line.p[at + 1] < 0xA0;
}

/* ---- Canvas state lifecycle ---------------------------------------------------------------------------------- */

static void release_owned_doc_and_bytes(df_document_canvas_state* self)
{
	if (self->owns_doc && self->doc != NULL)
	{
		df_document_state_free(self->doc);
		dd_free(self->alloc, self->doc, sizeof(df_document_state));
		self->doc = NULL;
		self->owns_doc = false;
	}
	if (self->owned_bytes != NULL)
	{
		dd_free(self->alloc, self->owned_bytes, self->owned_bytes_cap);
		self->owned_bytes = NULL;
		self->owned_bytes_cap = 0;
	}
}

void df_document_canvas_init(df_document_canvas_state* self, bool allow_select)
{
	memset(self, 0, sizeof *self);
	self->alloc = df_alloc();
	self->allow_select = allow_select;
}

void df_document_canvas_free(df_document_canvas_state* self)
{
	release_owned_doc_and_bytes(self);
	memset(self, 0, sizeof *self);
}

void df_document_canvas_set_borrowed(df_document_canvas_state* self, df_document_state* doc, dd_view_u8 bytes)
{
	release_owned_doc_and_bytes(self);
	self->doc = doc;
	self->bytes = bytes;
	self->owns_doc = false;
	self->scroll_y = 0.0f;
	self->tracking = false;
	self->layout_width_dip = 0.0f;
	self->generation += 1;
}

dd_status df_document_canvas_set_dump_bytes(df_document_canvas_state* self, dd_view_u8 bytes)
{
	release_owned_doc_and_bytes(self);

	uint8_t* buf = NULL;
	if (bytes.len > 0)
	{
		buf = (uint8_t*)dd_alloc(self->alloc, bytes.len);
		if (buf == NULL)
		{
			return DD_NO_MEMORY;
		}
		memcpy(buf, bytes.p, bytes.len);
	}

	df_document_state* doc = (df_document_state*)dd_alloc(self->alloc, sizeof(df_document_state));
	if (doc == NULL)
	{
		if (buf != NULL)
		{
			dd_free(self->alloc, buf, bytes.len);
		}
		return DD_NO_MEMORY;
	}

	df_document_text text;
	df_document_text_init(&text);
	const dd_status st = df_decode_document(dd_view_u8_make(buf, bytes.len), df_cs(""), false, &text);
	if (st != DD_OK)
	{
		df_document_text_free(&text);
		dd_free(self->alloc, doc, sizeof(df_document_state));
		if (buf != NULL)
		{
			dd_free(self->alloc, buf, bytes.len);
		}
		return st;
	}

	df_document_state_init(doc, &text);
	self->doc = doc;
	self->owns_doc = true;
	self->owned_bytes = buf;
	self->owned_bytes_cap = bytes.len;
	self->bytes = dd_view_u8_make(buf, bytes.len);
	self->scroll_y = 0.0f;
	self->tracking = false;
	self->layout_width_dip = 0.0f;
	self->generation += 1;
	return DD_OK;
}

/* ---- Measure & layout ---------------------------------------------------------------------------------------- */

float df_document_canvas_measure(df_document_canvas_state* self, draw_text_cache* text_cache, draw_font code_font,
                                 float scale, float width_dip)
{
	if (self->doc == NULL || text_cache == NULL || code_font == 0)
	{
		return 0.0f;
	}
	const float s = scale > 0.0f ? scale : 1.0f;
	const int32_t width_px = (int32_t)lroundf(width_dip * s);

	if (df_document_state_is_text(self->doc))
	{
		char zeros[DF_DOC_SAMPLE_CHARS];
		memset(zeros, '0', sizeof zeros);
		ld_size extent = {DF_DOC_SAMPLE_CHARS * 8, 16};
		dd_status st = draw_text_measure(text_cache, code_font, DRAW_TEXT_SINGLE_LINE,
		                                 dd_string_make((const uint8_t*)zeros, sizeof zeros), DF_DOC_SAMPLE_CHARS * 256,
		                                 0, &extent);
		(void)st; /* fallback extent initialized */

		const double cw_px = (double)extent.width / (double)DF_DOC_SAMPLE_CHARS;
		self->char_width_dip = (cw_px / (double)s) > 1.0 ? (cw_px / (double)s) : 1.0;
		self->line_height_dip = (float)(extent.height + DF_DOC_PADDING_PX) / s;

		int32_t cols = (int32_t)((double)width_dip / self->char_width_dip);
		if (cols < DF_DOC_MIN_COLUMNS)
		{
			cols = DF_DOC_MIN_COLUMNS;
		}
		st = df_document_state_layout(self->doc, cols, self->bytes.len);
		(void)st;
		self->layout_width_dip = width_dip;
		return self->line_height_dip * (float)df_document_state_row_count(self->doc);
	}

	int32_t payload_width = (int32_t)((self->bytes.len + (DF_DOC_BYTE_STEP - 1)) / DF_DOC_BYTE_STEP) * DF_DOC_BYTE_STEP;
	if (payload_width < DF_DOC_BYTE_STEP)
	{
		payload_width = DF_DOC_BYTE_STEP;
	}
	if (payload_width > DF_DOC_MAX_BYTES_PER_LINE)
	{
		payload_width = DF_DOC_MAX_BYTES_PER_LINE;
	}

	int32_t bytes_per_line = 0;
	self->dump_width_dip = 0.0f;

	for (int32_t cand = DF_DOC_BYTE_STEP; cand <= payload_width; cand += DF_DOC_BYTE_STEP)
	{
		const int32_t chars = df_document_dump_row_chars(cand);
		char zeros[256];
		const size_t n = (size_t)chars < sizeof zeros ? (size_t)chars : sizeof zeros;
		memset(zeros, '0', n);

		ld_size extent = {chars * 8, 16};
		dd_status st = draw_text_measure(text_cache, code_font, DRAW_TEXT_SINGLE_LINE,
		                                 dd_string_make((const uint8_t*)zeros, n), width_px + 200, 0, &extent);
		(void)st;

		if (extent.width > width_px && bytes_per_line > 0)
		{
			break;
		}

		bytes_per_line = cand;
		self->dump_width_dip = (float)extent.width / s;
		const double cw = (double)extent.width / ((double)s * (double)chars);
		self->char_width_dip = cw > 1.0 ? cw : 1.0;
		self->line_height_dip = (float)(extent.height + DF_DOC_PADDING_PX) / s;

		if (extent.width > width_px)
		{
			break;
		}
	}

	dd_status st = df_document_state_layout(self->doc, bytes_per_line, self->bytes.len);
	(void)st;
	self->layout_width_dip = width_dip;
	return self->line_height_dip * (float)df_document_state_row_count(self->doc);
}

static float text_left_dip(const df_document_canvas_state* self, ld_rectf bounds)
{
	if (self->doc != NULL && df_document_state_is_text(self->doc))
	{
		return bounds.x;
	}
	return bounds.x + (bounds.width - self->dump_width_dip) * 0.5f;
}

df_document_position df_document_canvas_position_from_point(const df_document_canvas_state* self, ld_rectf bounds,
                                                            ld_pointf loc, bool character)
{
	df_document_position zero = {0, 0};
	if (self->doc == NULL || self->line_height_dip <= 0.0f)
	{
		return zero;
	}
	const size_t rows = df_document_state_row_count(self->doc);
	if (rows == 0)
	{
		return zero;
	}

	const float y_rel = loc.y - bounds.y + self->scroll_y;
	if (y_rel < 0.0f)
	{
		return character ? df_document_state_character_at(self->doc, 0, 0.0, self->bytes)
		                 : df_document_state_position_at(self->doc, 0, 0.0, self->bytes);
	}

	const size_t row = (size_t)(y_rel / self->line_height_dip);
	if (row >= rows)
	{
		return character ? df_document_state_character_at(self->doc, rows - 1, DBL_MAX, self->bytes)
		                 : df_document_state_position_at(self->doc, rows - 1, DBL_MAX, self->bytes);
	}

	const double col = (double)(loc.x - text_left_dip(self, bounds)) / self->char_width_dip;
	return character ? df_document_state_character_at(self->doc, row, col, self->bytes)
	                 : df_document_state_position_at(self->doc, row, col, self->bytes);
}

/* ---- Paint --------------------------------------------------------------------------------------------------- */

static size_t lower_bound_cell(const df_document_cell* cells, size_t count, uint32_t source)
{
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (cells[mid].source < source)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

void df_document_canvas_paint(df_document_canvas_state* self, const ui_paint_event* p, const ui_theme* theme,
                              draw_font code_font, ld_rectf bounds)
{
	if (p == NULL || p->rec == NULL || p->text == NULL || p->scratch == NULL || self->doc == NULL || code_font == 0)
	{
		return;
	}

	const float w = bounds.width;
	const float h = bounds.height;
	if (w <= 0.0f || h <= 0.0f)
	{
		return;
	}
	self->viewport_h = h;

	if (fabsf(self->layout_width_dip - w) > 0.5f || self->line_height_dip <= 0.0f)
	{
		(void)df_document_canvas_measure(self, p->text, code_font, p->scale, w);
	}

	const size_t rows = df_document_state_row_count(self->doc);
	if (rows == 0 || self->line_height_dip <= 0.0f)
	{
		return;
	}

	ui_theme t;
	if (theme != NULL)
	{
		ui_theme_resolve(theme, &t);
	}
	else
	{
		ui_theme_defaults(true, &t);
	}

	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	const ld_point org = {p->pixels.left, p->pixels.top};

	size_t first_row = (size_t)(self->scroll_y / self->line_height_dip);
	if (first_row > rows)
	{
		first_row = rows;
	}
	size_t last_row = first_row + (size_t)(h / self->line_height_dip) + 2;
	if (last_row > rows)
	{
		last_row = rows;
	}

	const float left_dip = text_left_dip(self, bounds);
	draw_color palette[DF_SLOT_COUNT];
	make_palette(&t, palette);

	const draw_color sel_clr = draw_color_with_alpha(ui_color_draw(t.selection), self->doc->focused ? 0.85f : 0.40f);
	const bool has_selection = df_document_state_has_selection(self->doc);
	df_document_position sel_from = {0, 0};
	df_document_position sel_to = {0, 0};
	if (has_selection)
	{
		df_document_state_selection(self->doc, &sel_from, &sel_to);
	}

	const df_document_text* text = &self->doc->text;
	const bool use_highlight = text->language != TXT_LANG_PLAIN;

	df_array slots_arr;
	df_array_init(&slots_arr, sizeof(uint8_t));
	df_array hl_arr;
	df_array_init(&hl_arr, sizeof(draw_text_highlight));
	df_array runs_arr;
	df_array_init(&runs_arr, sizeof(txt_block));

	int32_t runs_line = -1;
	size_t run_count = 0;

	df_document_row_text row;
	df_document_row_text_init(&row);

	for (size_t i = first_row; i < last_row; ++i)
	{
		if (df_document_state_row_text(self->doc, i, self->bytes, &row) != DD_OK || row.cells.count < 2)
		{
			continue;
		}
		const df_document_cell* cells = (const df_document_cell*)row.cells.p;
		const size_t cell_count = row.cells.count;
		const size_t slot_count = cell_count - 1;
		const int32_t line = df_document_state_row_line(self->doc, i);
		const float y_dip = bounds.y + (float)i * self->line_height_dip - self->scroll_y;

		if (df_array_reserve(&slots_arr, slot_count) != DD_OK)
		{
			break;
		}
		slots_arr.count = slot_count;
		uint8_t* slots = (uint8_t*)slots_arr.p;
		memset(slots, (int)DF_SLOT_BASE, slot_count);

		if (row.is_dump)
		{
			dump_slots(slots, slot_count, self->bytes, df_document_state_columns(self->doc), i);
		}
		else
		{
			const dd_string source = df_document_text_line(text, (size_t)line);
			if (use_highlight && source.len <= DF_DOC_MAX_HIGHLIGHTED_LINE)
			{
				if (runs_line != line)
				{
					const size_t need = txt_blocks_for_line(source.len);
					if (df_array_reserve(&runs_arr, need) == DD_OK)
					{
						const uint32_t cookie = ((size_t)line < text->cookies.count)
						                            ? *(const uint32_t*)df_array_at(&text->cookies, (size_t)line)
						                            : 0u;
						(void)txt_highlight_line(text->language, cookie, source,
						                         (txt_block_slice){(txt_block*)runs_arr.p, need}, &run_count);
						runs_line = line;
					}
				}

				const txt_block* runs = (const txt_block*)runs_arr.p;
				size_t k = 0;
				for (size_t c = 0; c < slot_count; ++c)
				{
					const size_t at = (size_t)cells[c].source;
					while (k + 1 < run_count && runs[k + 1].pos <= at)
					{
						++k;
					}
					if (run_count > 0 && runs[k].pos <= at)
					{
						slots[c] = (uint8_t)slot_of_style(runs[k].style);
					}
				}
			}

			for (size_t c = 0; c < slot_count; ++c)
			{
				if (is_control_at(source, cells[c].source))
				{
					slots[c] = (uint8_t)DF_SLOT_CONTROL;
				}
			}
		}

		if (has_selection && line >= sel_from.line && line <= sel_to.line)
		{
			const df_document_position row_start = {line, (int32_t)cells[0].source};
			const df_document_position row_end = {line, (int32_t)cells[slot_count].source};
			const df_document_position from = df_document_position_cmp(sel_from, row_start) > 0 ? sel_from : row_start;
			const df_document_position to = df_document_position_cmp(sel_to, row_end) < 0 ? sel_to : row_end;

			const df_document_line_span* lspan = (const df_document_line_span*)df_array_at(&text->lines, (size_t)line);
			const bool selects_break = !row.is_dump && row_end.offset == (int32_t)lspan->length &&
			                           df_document_position_cmp(sel_from, row_end) <= 0 && sel_to.line > line;

			size_t first_c = slot_count;
			size_t last_c = slot_count;
			if (df_document_position_cmp(from, to) < 0)
			{
				first_c = lower_bound_cell(cells, cell_count, (uint32_t)from.offset);
				if (first_c > slot_count)
				{
					first_c = slot_count;
				}
				last_c = lower_bound_cell(cells, cell_count, (uint32_t)to.offset);
				if (last_c > slot_count)
				{
					last_c = slot_count;
				}
				if (first_c < last_c)
				{
					memset(slots + first_c, (int)DF_SLOT_BASE, last_c - first_c);
				}
			}

			if (first_c < last_c || selects_break)
			{
				const double c0 = (double)cells[first_c].column;
				const double c1 = (double)cells[last_c].column + (selects_break ? 1.0 : 0.0);
				const ld_rect sel_px = {
					org.x + (int32_t)lround(((double)left_dip + c0 * self->char_width_dip) * (double)s),
					org.y + (int32_t)lroundf(y_dip * s),
					org.x + (int32_t)lround(((double)left_dip + c1 * self->char_width_dip) * (double)s),
					org.y + (int32_t)lroundf((y_dip + self->line_height_dip) * s),
				};
				draw_list_fill_rect(p->rec, sel_px, sel_clr);
			}
		}

		df_array_clear(&hl_arr);
		for (size_t c = 0; c < slot_count;)
		{
			const uint8_t slot = slots[c];
			size_t d = c + 1;
			while (d < slot_count && slots[d] == slot)
			{
				++d;
			}
			if (slot != (uint8_t)DF_SLOT_BASE)
			{
				draw_text_highlight* hl = (draw_text_highlight*)df_array_push(&hl_arr);
				if (hl != NULL)
				{
					hl->offset = cells[c].display;
					hl->length = cells[d].display - cells[c].display;
					hl->colour = palette[slot];
				}
			}
			c = d;
		}

		const dd_string disp = df_document_row_text_display(&row);
		const int32_t px_x = org.x + (int32_t)lroundf(left_dip * s);
		const int32_t px_y = org.y + (int32_t)lroundf(y_dip * s);
		const int32_t px_w = org.x + (int32_t)lroundf((bounds.x + bounds.width) * s) - px_x;
		const int32_t px_h = (int32_t)lroundf(self->line_height_dip * s);

		const draw_text_layout* layout = NULL;
		if (disp.len > 0 && px_w > 0 &&
		    draw_text_layout_build(p->text, p->scratch, code_font, DRAW_TEXT_SINGLE_LINE, disp, px_w, px_h, &layout) ==
		        DD_OK &&
		    layout != NULL)
		{
			draw_list_text(p->rec, layout, (ld_point){px_x, px_y}, palette[DF_SLOT_BASE],
			               (draw_highlight_view){(const draw_text_highlight*)hl_arr.p, hl_arr.count});
		}
	}

	df_document_row_text_free(&row);
	df_array_free(&runs_arr);
	df_array_free(&hl_arr);
	df_array_free(&slots_arr);
}

/* ---- Pointer, key, copy & find ------------------------------------------------------------------------------- */

bool df_document_canvas_pointer(df_document_canvas_state* self, ld_rectf bounds, const ui_input* in,
                                bool* out_need_redraw)
{
	if (out_need_redraw != NULL)
	{
		*out_need_redraw = false;
	}
	if (self->doc == NULL || in == NULL)
	{
		return false;
	}

	if (in->kind == UI_IN_WHEEL)
	{
		const float total_h = self->line_height_dip * (float)df_document_state_row_count(self->doc);
		const float max_y = total_h > self->viewport_h ? (total_h - self->viewport_h) : 0.0f;
		float ny = self->scroll_y + in->delta.y * self->line_height_dip * 3.0f;
		if (ny < 0.0f)
		{
			ny = 0.0f;
		}
		if (ny > max_y)
		{
			ny = max_y;
		}
		if (ny != self->scroll_y)
		{
			self->scroll_y = ny;
			if (out_need_redraw != NULL)
			{
				*out_need_redraw = true;
			}
		}
		return true;
	}

	if (!self->allow_select)
	{
		return false;
	}

	if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
	{
		if (in->clicks >= 2)
		{
			const df_document_position at = df_document_canvas_position_from_point(self, bounds, in->at, true);
			df_document_state_select_word(self->doc, at, self->bytes);
			self->doc->focused = true;
			self->tracking = false;
			if (out_need_redraw != NULL)
			{
				*out_need_redraw = true;
			}
			return true;
		}

		const df_document_position at = df_document_canvas_position_from_point(self, bounds, in->at, false);
		if ((in->mods & UI_MOD_SHIFT) != 0)
		{
			self->doc->caret = at;
		}
		else
		{
			df_document_state_select(self->doc, at, at);
		}
		self->doc->focused = true;
		self->tracking = true;
		if (out_need_redraw != NULL)
		{
			*out_need_redraw = true;
		}
		return true;
	}

	if (in->kind == UI_IN_POINTER_MOVE && self->tracking)
	{
		const df_document_position at = df_document_canvas_position_from_point(self, bounds, in->at, false);
		if (!df_document_position_eq(at, self->doc->caret))
		{
			self->doc->caret = at;
			if (out_need_redraw != NULL)
			{
				*out_need_redraw = true;
			}
		}
		return true;
	}

	if (in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT && self->tracking)
	{
		const df_document_position at = df_document_canvas_position_from_point(self, bounds, in->at, false);
		self->doc->caret = at;
		self->tracking = false;
		if (out_need_redraw != NULL)
		{
			*out_need_redraw = true;
		}
		return true;
	}

	return false;
}

dd_status df_document_canvas_copy(const df_document_canvas_state* self)
{
	if (self->doc == NULL || !df_document_state_has_selection(self->doc))
	{
		return DD_NOT_FOUND;
	}
	dd_arena arena;
	dd_arena_init_growable(&arena, self->alloc, 4096);
	dd_string text = {NULL, 0};
	dd_status st = df_document_state_selected_text(self->doc, self->bytes, &arena, &text);
	if (st == DD_OK && text.len > 0)
	{
		pf_clip_data clip;
		memset(&clip, 0, sizeof clip);
		clip.text = text;
		st = pf_clipboard_set(&clip);
	}
	dd_arena_free(&arena);
	return st;
}

bool df_document_canvas_key(df_document_canvas_state* self, uint16_t key, uint16_t mods, bool* out_need_redraw)
{
	if (out_need_redraw != NULL)
	{
		*out_need_redraw = false;
	}
	if (self->doc == NULL)
	{
		return false;
	}

	if (key == UI_KEY_ESCAPE && self->tracking)
	{
		self->tracking = false;
		return true;
	}

	if (!self->allow_select)
	{
		return false;
	}

	if (key == UI_KEY_ESCAPE && df_document_state_has_selection(self->doc))
	{
		df_document_state_clear_selection(self->doc);
		if (out_need_redraw != NULL)
		{
			*out_need_redraw = true;
		}
		return true;
	}

	if ((mods & UI_MOD_CTRL) != 0 && key == 'C')
	{
		dd_status st = df_document_canvas_copy(self);
		(void)st;
		return true;
	}

	if ((mods & UI_MOD_CTRL) != 0 && key == 'A')
	{
		df_document_state_select_all(self->doc, self->bytes);
		self->doc->focused = true;
		if (out_need_redraw != NULL)
		{
			*out_need_redraw = true;
		}
		return true;
	}

	return false;
}

bool df_document_canvas_find(df_document_canvas_state* self, dd_string query, bool forward)
{
	if (self->doc == NULL || query.len == 0)
	{
		return false;
	}
	(void)df_text_copy(dd_slice_of(self->find_query, sizeof self->find_query), query);

	const size_t rows = df_document_state_row_count(self->doc);
	if (rows == 0)
	{
		return false;
	}

	size_t start_row = df_document_state_row_of(self->doc, self->doc->caret);
	if (start_row >= rows)
	{
		start_row = 0;
	}

	df_document_row_text row_text;
	df_document_row_text_init(&row_text);
	bool found = false;

	for (size_t step = 0; step < rows; ++step)
	{
		const size_t r = forward ? ((start_row + step) % rows) : ((start_row + rows - step) % rows);
		if (df_document_state_row_text(self->doc, r, self->bytes, &row_text) != DD_OK)
		{
			continue;
		}
		const dd_string disp = df_document_row_text_display(&row_text);
		size_t pos = 0;
		if (txt_ifind(disp, query, &pos))
		{
			const int32_t line = df_document_state_row_line(self->doc, r);
			const df_document_cell* cells = (const df_document_cell*)row_text.cells.p;
			size_t c_from = 0;
			size_t c_to = row_text.cells.count > 0 ? row_text.cells.count - 1 : 0;
			for (size_t c = 0; c + 1 < row_text.cells.count; ++c)
			{
				if (cells[c].display <= pos)
				{
					c_from = c;
				}
				if (cells[c].display <= pos + query.len)
				{
					c_to = c + 1;
				}
			}
			const df_document_position from = {line, (int32_t)cells[c_from].source};
			const df_document_position to = {line, (int32_t)cells[c_to].source};
			df_document_state_select(self->doc, from, to);
			self->find_at = to;

			const float target_y = (float)r * self->line_height_dip;
			if (target_y < self->scroll_y || target_y + self->line_height_dip > self->scroll_y + self->viewport_h)
			{
				self->scroll_y = target_y;
			}
			found = true;
			break;
		}
	}

	df_document_row_text_free(&row_text);
	return found;
}

dd_status df_document_canvas_snapshot(const df_document_canvas_state* self, ld_rectf bounds, ui_reply* reply)
{
	ui_access_node node;
	memset(&node, 0, sizeof node);
	node.key = 1;
	node.role = UI_ROLE_DOCUMENT;
	node.state = UI_STATE_READ_ONLY | UI_STATE_MULTILINE;
	node.bounds = bounds;
	node.parent = UINT32_MAX;
	node.name = df_cs("Document");
	if (self->doc != NULL && df_document_state_is_text(self->doc))
	{
		node.value = self->doc->text.text;
		if (node.value.len > 4096)
		{
			node.value.len = 4096;
		}
	}
	return ui_reply_node(reply, &node);
}

/* ---- Self-contained df_document_view ------------------------------------------------------------------------- */

static const ui_def df_document_view_def[] = {
	{.kind = UI_SWITCH,
     .id = DF_DOC_ID_SWITCH,
     .children = 3,
     .grow = 1,
     .state = offsetof(df_document_view, switcher)},
	{.kind = UI_CODE,
     .id = DF_DOC_ID_CODE,
     .grow = 1,
     .state = offsetof(df_document_view, code),
     .buffer = offsetof(df_document_view, find_buf),
     .capacity = sizeof(((df_document_view*)0)->find_buf),
     .flags = UI_READ_ONLY | UI_FOCUSABLE},
	{.kind = UI_MARKDOWN,
     .id = DF_DOC_ID_MARKDOWN,
     .grow = 1,
     .state = offsetof(df_document_view, markdown),
     .flags = UI_SELECTABLE | UI_FOCUSABLE},
	{.kind = UI_CANVAS,
     .id = DF_DOC_ID_CANVAS,
     .grow = 1,
     .state = offsetof(df_document_view, canvas),
     .flags = UI_FOCUSABLE},
};

dd_status df_document_view_init(df_document_view* self, dd_string name)
{
	memset(self, 0, sizeof *self);
	self->view.def = df_document_view_def;
	self->view.count = (uint32_t)(sizeof df_document_view_def / sizeof df_document_view_def[0]);
	self->view.size = (uint32_t)sizeof(df_document_view);
	self->view.name = name;
	self->canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_KEYS;

	df_document_canvas_init(&self->canvas_state, true);

	txt_buffer_config cfg = {df_alloc()};
	return txt_buffer_create(&cfg, df_alloc(), &self->buffer);
}

void df_document_view_free(df_document_view* self)
{
	df_document_canvas_free(&self->canvas_state);
	if (self->buffer != NULL)
	{
		txt_buffer_destroy(self->buffer, df_alloc());
		self->buffer = NULL;
	}
}

dd_status df_document_view_bind(df_document_view* self, df_document_state* doc, dd_view_u8 bytes)
{
	self->generation += 1;

	if (doc != NULL && df_document_state_is_text(doc))
	{
		if (doc->text.language == TXT_LANG_MARKDOWN && !doc->text.csv)
		{
			self->switcher.shown = DF_DOC_MODE_MARKDOWN;
			if (ui_view_shown(&self->view))
			{
				dd_status st = ui_bind_text(&self->view, DF_DOC_ID_MARKDOWN, doc->text.text, self->generation);
				if (st != DD_OK)
				{
					return st;
				}
				ui_update(&self->view, DF_DOC_ID_SWITCH);
			}
			return DD_OK;
		}

		if (self->buffer != NULL)
		{
			dd_status st = txt_buffer_set_text(self->buffer, doc->text.text);
			if (st != DD_OK)
			{
				return st;
			}
			self->switcher.shown = DF_DOC_MODE_CODE;
			if (ui_view_shown(&self->view))
			{
				ui_document udoc;
				memset(&udoc, 0, sizeof udoc);
				udoc.buffer = self->buffer;
				udoc.language = (uint32_t)doc->text.language;
				udoc.flags = UI_DOC_WRAP | UI_DOC_NAVIGATE;
				udoc.generation = self->generation;
				st = ui_bind_document(&self->view, DF_DOC_ID_CODE, udoc);
				if (st != DD_OK)
				{
					return st;
				}
				ui_update(&self->view, DF_DOC_ID_SWITCH);
			}
			return DD_OK;
		}
	}

	self->switcher.shown = DF_DOC_MODE_CANVAS;
	df_document_canvas_set_borrowed(&self->canvas_state, doc, bytes);
	if (ui_view_shown(&self->view))
	{
		ui_update(&self->view, DF_DOC_ID_SWITCH);
		ui_update(&self->view, DF_DOC_ID_CANVAS);
	}
	return DD_OK;
}

uint32_t df_document_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	df_document_view* self = (df_document_view*)view;

	if (e->type == UI_EV_LINK)
	{
		if (txt_str_starts(e->in.text, df_cs("https://")) || txt_str_starts(e->in.text, df_cs("http://")) ||
		    txt_str_starts(e->in.text, df_cs("mailto:")))
		{
			dd_status st = sys_open_url(e->in.text, NULL);
			(void)st;
			return UI_DONE;
		}
		return UI_DEFAULT;
	}

	if (e->type == UI_EV_COMMAND && self->switcher.shown == DF_DOC_MODE_CANVAS)
	{
		if (e->id == UI_CMD_COPY)
		{
			dd_status st = df_document_canvas_copy(&self->canvas_state);
			(void)st;
			return UI_DONE;
		}
		if (e->id == UI_CMD_SELECT_ALL && self->canvas_state.doc != NULL)
		{
			df_document_state_select_all(self->canvas_state.doc, self->canvas_state.bytes);
			self->canvas_state.doc->focused = true;
			ui_update(view, DF_DOC_ID_CANVAS);
			return UI_DONE;
		}
		return UI_DEFAULT;
	}

	if (e->id != DF_DOC_ID_CANVAS)
	{
		return UI_DEFAULT;
	}

	const ld_rectf bounds = {
		0.0f,
		0.0f,
		self->canvas.control.bounds.width,
		self->canvas.control.bounds.height,
	};

	switch (e->type)
	{
	case UI_EV_PAINT:
	{
		if (self->code_font == 0 && e->in.paint.text != NULL)
		{
			draw_font_desc desc;
			memset(&desc, 0, sizeof desc);
			desc.family = df_cs("Consolas");
			desc.size = 13.0f * (e->in.paint.scale > 0.0f ? e->in.paint.scale : 1.0f);
			dd_status st = draw_font_make(e->in.paint.text, &desc, &self->code_font);
			(void)st;
		}
		const ui_theme* theme = view->window != NULL ? ui_window_tables(view->window)->theme : NULL;
		df_document_canvas_paint(&self->canvas_state, &e->in.paint, theme, self->code_font, bounds);
		return UI_DONE;
	}
	case UI_EV_POINTER:
	{
		bool redraw = false;
		if (df_document_canvas_pointer(&self->canvas_state, bounds, &e->in.input, &redraw))
		{
			if (redraw)
			{
				ui_update(view, DF_DOC_ID_CANVAS);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;
	}
	case UI_EV_KEY:
	{
		bool redraw = false;
		if (e->in.input.kind == UI_IN_KEY_DOWN &&
		    df_document_canvas_key(&self->canvas_state, e->in.input.key, e->in.input.mods, &redraw))
		{
			if (redraw)
			{
				ui_update(view, DF_DOC_ID_CANVAS);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;
	}
	case UI_EV_COMMAND:
		if (e->id == UI_CMD_COPY)
		{
			dd_status st = df_document_canvas_copy(&self->canvas_state);
			(void)st;
			return UI_DONE;
		}
		if (e->id == UI_CMD_SELECT_ALL && self->canvas_state.doc != NULL)
		{
			df_document_state_select_all(self->canvas_state.doc, self->canvas_state.bytes);
			self->canvas_state.doc->focused = true;
			ui_update(view, DF_DOC_ID_CANVAS);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_Q_SNAPSHOT:
		if (df_document_canvas_snapshot(&self->canvas_state, bounds, reply) == DD_OK)
		{
			return UI_ANSWERED;
		}
		return UI_DEFAULT;
	default: return UI_DEFAULT;
	}
}
