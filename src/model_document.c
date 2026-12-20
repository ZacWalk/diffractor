// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Decodes, lays out and selects the read-only document model_document.h describes: which
// encoding the head of a file reads in, its lines and highlighter states, rows wrapped at word
// boundaries or cut from a hex dump, the position under a column, and the text a copy takes.

#include "model_document.h"

#include "df_async.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/utf.h"

/* A head read from a longer file can end inside a UTF-8 sequence. */
static const size_t UTF8_CUT_SHORT = SIZE_MAX;

/* The length of the UTF-8 sequence at p[i]: 0 when it is not one, UTF8_CUT_SHORT when the end of the
   bytes comes first. RFC 3629: no overlong forms, no surrogates, nothing past U+10FFFF. */
static size_t utf8_sequence(const uint8_t* p, size_t i, size_t n)
{
	const uint8_t c = p[i];
	if (c < 0x80)
	{
		return 1;
	}

	size_t extra = 0;
	uint8_t lo = 0x80;
	uint8_t hi = 0xBF;

	if (c >= 0xC2 && c <= 0xDF)
	{
		extra = 1;
	}
	else if (c == 0xE0)
	{
		extra = 2;
		lo = 0xA0;
	}
	else if (c >= 0xE1 && c <= 0xEC)
	{
		extra = 2;
	}
	else if (c == 0xED)
	{
		extra = 2;
		hi = 0x9F;
	}
	else if (c >= 0xEE && c <= 0xEF)
	{
		extra = 2;
	}
	else if (c == 0xF0)
	{
		extra = 3;
		lo = 0x90;
	}
	else if (c >= 0xF1 && c <= 0xF3)
	{
		extra = 3;
	}
	else if (c == 0xF4)
	{
		extra = 3;
		hi = 0x8F;
	}
	else
	{
		return 0;
	}

	for (size_t k = 1; k <= extra; ++k)
	{
		if (i + k >= n)
		{
			return UTF8_CUT_SHORT;
		}
		const uint8_t b = p[i + k];
		if (b < (k == 1 ? lo : 0x80) || b > (k == 1 ? hi : 0xBF))
		{
			return 0;
		}
	}

	return extra + 1;
}

static bool is_valid_utf8(const uint8_t* p, size_t n)
{
	for (size_t i = 0; i < n;)
	{
		const size_t len = utf8_sequence(p, i, n);
		if (len == UTF8_CUT_SHORT)
		{
			return true;
		}
		if (len == 0)
		{
			return false;
		}
		i += len;
	}
	return true;
}

static dd_status array_append_bytes(df_array* arr, dd_view_u8 bytes)
{
	return df_array_append(arr, bytes);
}

/* Copies UTF-8, dropping a sequence the end cuts short and replacing a byte that begins none with
   U+FFFD - which only a byte order mark can ask of bytes that are not valid. */
static dd_status append_utf8(df_array* out, const uint8_t* p, size_t n)
{
	static const uint8_t replacement[3] = {0xEF, 0xBF, 0xBD};

	for (size_t i = 0; i < n;)
	{
		const size_t len = utf8_sequence(p, i, n);
		if (len == UTF8_CUT_SHORT)
		{
			break;
		}

		if (len == 0)
		{
			const dd_status st = array_append_bytes(out, dd_view_u8_make(replacement, 3));
			if (st != DD_OK)
			{
				return st;
			}
			++i;
		}
		else
		{
			const dd_status st = array_append_bytes(out, dd_view_u8_make(p + i, len));
			if (st != DD_OK)
			{
				return st;
			}
			i += len;
		}
	}
	return DD_OK;
}

static dd_status append_utf16(df_array* out, const uint8_t* p, size_t n, bool big_endian)
{
	df_array units;
	df_array_init(&units, sizeof(uint16_t));

	if (n / 2 > 0)
	{
		const dd_status st = df_array_reserve(&units, n / 2);
		if (st != DD_OK)
		{
			return st;
		}
	}

	for (size_t i = 0; i + 1 < n; i += 2)
	{
		uint16_t* u = (uint16_t*)df_array_push(&units);
		if (u == NULL)
		{
			df_array_free(&units);
			return DD_NO_MEMORY;
		}
		*u = big_endian ? (uint16_t)(((uint32_t)p[i] << 8) | (uint32_t)p[i + 1])
		                : (uint16_t)((uint32_t)p[i] | ((uint32_t)p[i + 1] << 8));
	}

	/* A lead surrogate the end of the head separated from its trail is not a character. */
	if (units.count > 0)
	{
		const uint16_t last = *(const uint16_t*)df_array_last(&units);
		if (last >= 0xD800 && last <= 0xDBFF)
		{
			df_array_remove(&units, units.count - 1);
		}
	}

	const dd_view_u16 u16_view = dd_view_u16_make((const uint16_t*)units.p, units.count);
	const size_t utf8_len = txt_utf16_to_utf8_size(u16_view);

	if (utf8_len > 0)
	{
		const dd_status st = df_array_reserve(out, out->count + utf8_len);
		if (st != DD_OK)
		{
			df_array_free(&units);
			return st;
		}
		size_t written = 0;
		const dd_status conv_st = txt_utf16_to_utf8(u16_view, dd_slice_u8_make(out->p + out->count, utf8_len),
		                                            &written);
		if (conv_st != DD_OK)
		{
			df_array_free(&units);
			return conv_st;
		}
		out->count += written;
	}

	df_array_free(&units);
	return DD_OK;
}

/* The 0x80 to 0x9F row of Windows-1252. The five bytes it leaves undefined stay the C1 controls
   they name in Latin-1, as Windows decodes them. */
static const uint16_t WINDOWS_1252_ROW8[32] = {
	// clang-format off
	0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
	0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
	0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
	0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
	// clang-format on
};

static dd_status append_windows_1252(df_array* out, const uint8_t* p, size_t n)
{
	for (size_t i = 0; i < n; ++i)
	{
		const uint8_t c = p[i];
		const uint32_t cp = (c >= 0x80 && c < 0xA0) ? (uint32_t)WINDOWS_1252_ROW8[c - 0x80] : (uint32_t)c;
		uint8_t buf[4];
		const size_t len = txt_utf8_encode(cp, dd_slice_u8_make(buf, sizeof buf));
		const dd_status st = array_append_bytes(out, dd_view_u8_make(buf, len));
		if (st != DD_OK)
		{
			return st;
		}
	}
	return DD_OK;
}

/* Text holds tab, the line breaks, vertical tab and form feed, backspace from overstruck manual
   pages, escape from terminal colour in logs, and DOS's end-of-file mark. More than one byte in a
   hundred of any other control says the bytes are not text. Only text read by its byte order mark
   can hold a NUL here, and it is one more control: a log padded with a few is still a log. */
static bool reads_as_text(dd_string text)
{
	size_t controls = 0;

	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c < 0x20 || c == 0x7F)
		{
			if (c != '\t' && c != '\n' && c != '\r' && c != 0x0B && c != 0x0C && c != 0x08 && c != 0x1A && c != 0x1B)
			{
				++controls;
			}
		}
	}

	return controls * 100 <= text.len;
}

static dd_string strip_leading_dot(dd_string ext)
{
	if (ext.len > 0 && ext.p[0] == '.')
	{
		return dd_string_make(ext.p + 1, ext.len - 1);
	}
	return ext;
}

static txt_language language_of(dd_string extension)
{
	const dd_string ext = strip_leading_dot(extension);
	if (txt_icmp(ext, df_cs("md")) == 0 || txt_icmp(ext, df_cs("markdown")) == 0)
	{
		return TXT_LANG_MARKDOWN;
	}
	return txt_language_from_extension(ext);
}

static dd_status split_lines(df_document_text* doc)
{
	const dd_string text = doc->text;
	uint32_t start = 0;

	for (uint32_t i = 0; i < (uint32_t)text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c == '\n' || c == '\r')
		{
			df_document_line_span* span = (df_document_line_span*)df_array_push(&doc->lines);
			if (span == NULL)
			{
				return DD_NO_MEMORY;
			}
			span->start = start;
			span->length = i - start;
			if (c == '\r' && i + 1 < (uint32_t)text.len && text.p[i + 1] == '\n')
			{
				++i;
			}
			start = i + 1;
		}
	}

	df_document_line_span* last = (df_document_line_span*)df_array_push(&doc->lines);
	if (last == NULL)
	{
		return DD_NO_MEMORY;
	}
	last->start = start;
	last->length = (uint32_t)text.len - start;
	return DD_OK;
}

/* Runs the highlighter down the document once, with no room for runs, for the state each line
   starts in: a block comment opened above a line colours it. */
static dd_status record_cookies(df_document_text* doc)
{
	if (doc->language == TXT_LANG_PLAIN || doc->language == TXT_LANG_MARKDOWN)
	{
		return DD_OK;
	}

	const dd_status st = df_array_reserve(&doc->cookies, doc->lines.count);
	if (st != DD_OK)
	{
		return st;
	}

	uint32_t cookie = 0;
	bool carried = false;
	size_t count = 0;

	for (size_t i = 0; i < doc->lines.count; ++i)
	{
		uint32_t* slot = (uint32_t*)df_array_push(&doc->cookies);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = cookie;
		carried = carried || (cookie != 0);
		cookie = txt_highlight_line(doc->language, cookie, df_document_text_line(doc, i), (txt_block_slice){NULL, 0},
		                            &count);
	}

	if (!carried)
	{
		df_array_free(&doc->cookies);
	}
	return DD_OK;
}

static bool is_word_byte(uint8_t c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}

static bool is_control(uint32_t cp)
{
	return cp < 0x20 || (cp >= 0x7F && cp < 0xA0);
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

void df_document_text_init(df_document_text* self)
{
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof *self);
	df_array_init(&self->lines, sizeof(df_document_line_span));
	df_array_init(&self->cookies, sizeof(uint32_t));
}

void df_document_text_free(df_document_text* self)
{
	LD_CHECK(self != NULL);
	if (self->text_buf != NULL && self->alloc != NULL)
	{
		self->alloc->free(self->alloc->ctx, self->text_buf, self->text_cap);
	}
	self->text_buf = NULL;
	self->text_cap = 0;
	self->alloc = NULL;
	self->text = dd_string_make(NULL, 0);
	df_array_free(&self->lines);
	df_array_free(&self->cookies);
	self->encoding = DF_DOC_ENC_BINARY;
}

dd_status df_decode_document(dd_view_u8 bytes, dd_string extension, bool text_allowed, df_document_text* out)
{
	LD_CHECK(out != NULL);
	df_document_text_init(out);

	if (!text_allowed || bytes.len == 0)
	{
		return DD_OK;
	}

	const uint8_t* p = bytes.p;
	const size_t n = bytes.len;
	df_document_encoding encoding = DF_DOC_ENC_BINARY;

	df_array text_arr;
	df_array_init(&text_arr, sizeof(uint8_t));
	dd_status st = DD_OK;

	if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF)
	{
		encoding = DF_DOC_ENC_UTF8;
		st = append_utf8(&text_arr, p + 3, n - 3);
	}
	else if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE)
	{
		/* UTF-32 has the same mark, and reads here as UTF-16 full of NULs, which is not text. */
		encoding = DF_DOC_ENC_UTF16LE;
		st = append_utf16(&text_arr, p + 2, n - 2, false);
	}
	else if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF)
	{
		encoding = DF_DOC_ENC_UTF16BE;
		st = append_utf16(&text_arr, p + 2, n - 2, true);
	}
	else
	{
		/* Without a byte order mark a NUL is enough: no text file holds one, and every binary format
		   has them early. */
		if (memchr(p, 0, n) != NULL)
		{
			return DD_OK;
		}

		if (is_valid_utf8(p, n))
		{
			encoding = DF_DOC_ENC_UTF8;
			st = append_utf8(&text_arr, p, n);
		}
		else
		{
			encoding = DF_DOC_ENC_WINDOWS_1252;
			st = append_windows_1252(&text_arr, p, n);
		}
	}

	if (st != DD_OK)
	{
		df_array_free(&text_arr);
		return st;
	}

	const dd_string decoded = dd_string_make(text_arr.p, text_arr.count);
	if (!reads_as_text(decoded))
	{
		df_array_free(&text_arr);
		return DD_OK;
	}

	out->encoding = encoding;
	out->language = language_of(extension);
	const dd_string fmt_ext = strip_leading_dot(extension);
	out->csv = txt_icmp(fmt_ext, df_cs("csv")) == 0;
	out->text_buf = text_arr.p;
	out->text_cap = text_arr.capacity;
	out->alloc = text_arr.alloc;
	out->text = decoded;

	st = split_lines(out);
	if (st != DD_OK)
	{
		df_document_text_free(out);
		return st;
	}

	st = record_cookies(out);
	if (st != DD_OK)
	{
		df_document_text_free(out);
		return st;
	}

	return DD_OK;
}

int32_t df_document_column_width(uint32_t cp)
{
	/* Combining marks, zero-width spaces and joiners, variation selectors and the byte order mark
	   draw on what precedes them. */
	if ((cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) || (cp >= 0x1DC0 && cp <= 0x1DFF) ||
	    (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x20D0 && cp <= 0x20FF) || (cp >= 0xFE00 && cp <= 0xFE0F) ||
	    (cp >= 0xFE20 && cp <= 0xFE2F) || cp == 0xFEFF)
	{
		return 0;
	}

	if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0x303E) || (cp >= 0x3041 && cp <= 0x33FF) ||
	    (cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xA000 && cp <= 0xA4CF) ||
	    (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) ||
	    (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1F64F) ||
	    (cp >= 0x1F900 && cp <= 0x1F9FF) || (cp >= 0x20000 && cp <= 0x3FFFD))
	{
		return 2;
	}

	return 1;
}

void df_document_row_text_init(df_document_row_text* self)
{
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof *self);
	df_array_init(&self->display, sizeof(uint8_t));
	df_array_init(&self->cells, sizeof(df_document_cell));
}

void df_document_row_text_free(df_document_row_text* self)
{
	LD_CHECK(self != NULL);
	df_array_free(&self->display);
	df_array_free(&self->cells);
	self->is_dump = false;
}

void df_document_state_init(df_document_state* self, df_document_text* text)
{
	LD_CHECK(df_is_ui_thread());
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof *self);
	if (text != NULL)
	{
		self->text = *text;
		df_document_text_init(text);
	}
	else
	{
		df_document_text_init(&self->text);
	}
	df_array_init(&self->rows, sizeof(df_document_text_row));
}

void df_document_state_free(df_document_state* self)
{
	LD_CHECK(self != NULL);
	df_document_text_free(&self->text);
	df_array_free(&self->rows);
	self->columns = 0;
	self->byte_count = 0;
	df_document_state_clear_selection(self);
	self->focused = false;
}

dd_status df_document_state_layout(df_document_state* self, int32_t columns, size_t byte_count)
{
	LD_CHECK(df_is_ui_thread());
	LD_CHECK(self != NULL);
	const int32_t c = df_max_i32(1, columns);

	if (!df_document_state_is_text(self))
	{
		if (c != self->columns && self->columns != 0)
		{
			df_document_state_clear_selection(self);
		}
		self->columns = c;
		self->byte_count = byte_count;
		return DD_OK;
	}

	if (c == self->columns)
	{
		return DD_OK;
	}

	self->columns = c;
	df_array_clear(&self->rows);

	/* Characters that take no column - combining marks, joiners - would otherwise put any number of
	   themselves in one row, and a row is drawn and hit tested whole. */
	const uint32_t max_row_chars = (uint32_t)c * 4 + 64;

	for (uint32_t li = 0; li < (uint32_t)self->text.lines.count; ++li)
	{
		const dd_string s = df_document_text_line(&self->text, li);
		const uint32_t n = (uint32_t)s.len;
		uint32_t begin = 0;

		do
		{
			uint32_t i = begin;
			int32_t col = 0;
			uint32_t chars = 0;
			uint32_t space_end = 0;

			while (i < n)
			{
				if (chars >= max_row_chars && i > begin)
				{
					break;
				}

				size_t pos = i;
				const uint32_t cp = txt_utf8_pop(s, &pos);
				const uint32_t next = (uint32_t)pos;
				const int32_t w = cp == '\t' ? DF_DOC_TAB_SIZE - (col % DF_DOC_TAB_SIZE) : df_document_column_width(cp);

				if (col + w > c && i > begin)
				{
					/* Spaces that reach the edge hang past it, so the next row starts with a word - but
					   no more of them than a row holds, or a line of nothing else is one row of any size. */
					if (cp == ' ' || cp == '\t')
					{
						const uint32_t hang_end = (uint32_t)df_min_size(n, (size_t)i + (size_t)c);
						i = next;
						while (i < hang_end && (s.p[i] == ' ' || s.p[i] == '\t'))
						{
							++i;
						}
						space_end = i;
					}
					break;
				}

				col += w;
				i = next;
				++chars;
				if (cp == ' ' || cp == '\t')
				{
					space_end = i;
				}
			}

			const uint32_t end = (i < n && space_end > begin) ? space_end : i;
			df_document_text_row* row = (df_document_text_row*)df_array_push(&self->rows);
			if (row == NULL)
			{
				return DD_NO_MEMORY;
			}
			row->line = li;
			row->begin = begin;
			row->end = end;
			begin = end;
		} while (begin < n);
	}

	return DD_OK;
}

size_t df_document_state_row_count(const df_document_state* self)
{
	LD_CHECK(self != NULL);
	if (df_document_state_is_text(self))
	{
		return self->rows.count;
	}
	return self->columns > 0 ? (self->byte_count + (size_t)self->columns - 1) / (size_t)self->columns : 0;
}

int32_t df_document_state_row_line(const df_document_state* self, size_t row)
{
	LD_CHECK(self != NULL);
	if (df_document_state_is_text(self))
	{
		const df_document_text_row* r = (const df_document_text_row*)df_array_at(&self->rows, row);
		return (int32_t)r->line;
	}
	return (int32_t)row;
}

size_t df_document_state_row_of(const df_document_state* self, df_document_position pos)
{
	LD_CHECK(self != NULL);
	const size_t count = df_document_state_row_count(self);
	if (count == 0)
	{
		return 0;
	}

	if (!df_document_state_is_text(self))
	{
		const size_t line = pos.line > 0 ? (size_t)pos.line : 0;
		return line < count ? line : count - 1;
	}

	/* The last row starting at or before the position: one at a wrap belongs to the row it starts. */
	size_t lo = 0;
	size_t hi = self->rows.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const df_document_text_row* r = (const df_document_text_row*)df_array_at(&self->rows, mid);
		const bool after = pos.line < (int32_t)r->line ||
		                   (pos.line == (int32_t)r->line && pos.offset < (int32_t)r->begin);
		if (after)
		{
			hi = mid;
		}
		else
		{
			lo = mid + 1;
		}
	}

	return lo == 0 ? 0 : lo - 1;
}

int32_t df_document_dump_ascii_column(int32_t bytes_per_row)
{
	return 10 + bytes_per_row * 3 + bytes_per_row / 8;
}

int32_t df_document_dump_row_chars(int32_t bytes_per_row)
{
	return (int32_t)sizeof(uint32_t) * 2 + 2 + bytes_per_row * 4 + (bytes_per_row / 8) * 2;
}

dd_status df_document_dump_row(dd_view_u8 bytes, int32_t bytes_per_row, size_t row, dd_slice_u8 out,
                               dd_string* out_line)
{
	static const uint8_t HEX_CHARS[16] = {'0', '1', '2', '3', '4', '5', '6', '7',
	                                      '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};

	const int32_t needed = df_document_dump_row_chars(bytes_per_row);
	if (needed < 0 || out.len < (size_t)needed)
	{
		return DD_TOO_SMALL;
	}

	memset(out.p, ' ', (size_t)needed);
	*out_line = dd_string_make(out.p, (size_t)needed);

	if (bytes_per_row <= 0)
	{
		return DD_OK;
	}
	const size_t start = row * (size_t)bytes_per_row;
	if (start >= bytes.len)
	{
		return DD_OK;
	}

	const size_t limit = df_min_size((size_t)bytes_per_row, bytes.len - start);
	const uint32_t address = (uint32_t)start;
	size_t x = 0;

	for (int32_t shift = 28; shift >= 0; shift -= 4)
	{
		out.p[x++] = HEX_CHARS[(address >> (uint32_t)shift) & 0xFu];
	}

	x += 2;

	for (size_t j = 0; j < limit; ++j)
	{
		const uint8_t b = bytes.p[start + j];
		out.p[x] = HEX_CHARS[b >> 4];
		out.p[x + 1] = HEX_CHARS[b & 0xFu];
		x += (j % 8 == 7) ? 4 : 3;
	}

	x = (size_t)df_document_dump_ascii_column(bytes_per_row);

	for (size_t j = 0; j < limit; ++j)
	{
		const uint8_t b = bytes.p[start + j];
		out.p[x] = b == '\t' ? ' ' : (b < 32 || b >= 127 ? '.' : b);
		x += (j % 8 == 7) ? 2 : 1;
	}

	return DD_OK;
}

dd_status df_document_state_row_text(const df_document_state* self, size_t row, dd_view_u8 bytes,
                                     df_document_row_text* out)
{
	LD_CHECK(self != NULL && out != NULL);
	df_array_clear(&out->display);
	df_array_clear(&out->cells);

	if (!df_document_state_is_text(self))
	{
		out->is_dump = true;
		const int32_t needed = df_document_dump_row_chars(self->columns);
		if (needed > 0)
		{
			const dd_status st = df_array_reserve(&out->display, (size_t)needed);
			if (st != DD_OK)
			{
				return st;
			}
			out->display.count = (size_t)needed;
			dd_string line;
			const dd_status dump_st = df_document_dump_row(bytes, self->columns, row,
			                                               dd_slice_u8_make(out->display.p, (size_t)needed), &line);
			if (dump_st != DD_OK)
			{
				return dump_st;
			}
		}

		const dd_status st = df_array_reserve(&out->cells, out->display.count + 1);
		if (st != DD_OK)
		{
			return st;
		}
		for (uint32_t k = 0; k <= (uint32_t)out->display.count; ++k)
		{
			df_document_cell* cell = (df_document_cell*)df_array_push(&out->cells);
			if (cell == NULL)
			{
				return DD_NO_MEMORY;
			}
			cell->source = k;
			cell->display = k;
			cell->column = (int32_t)k;
		}
		return DD_OK;
	}

	out->is_dump = false;
	const df_document_text_row* r = (const df_document_text_row*)df_array_at(&self->rows, row);
	const dd_string s = df_document_text_line(&self->text, r->line);
	int32_t col = 0;
	uint32_t i = r->begin;

	while (i < r->end)
	{
		size_t pos = i;
		const uint32_t cp = txt_utf8_pop(s, &pos);
		const uint32_t next = (uint32_t)pos;

		df_document_cell* cell = (df_document_cell*)df_array_push(&out->cells);
		if (cell == NULL)
		{
			return DD_NO_MEMORY;
		}
		cell->source = i;
		cell->display = (uint32_t)out->display.count;
		cell->column = col;

		if (cp == '\t')
		{
			const int32_t w = DF_DOC_TAB_SIZE - (col % DF_DOC_TAB_SIZE);
			for (int32_t k = 0; k < w; ++k)
			{
				uint8_t* ch = (uint8_t*)df_array_push(&out->display);
				if (ch == NULL)
				{
					return DD_NO_MEMORY;
				}
				*ch = ' ';
			}
			col += w;
		}
		else if (is_control(cp))
		{
			/* A middle dot stands in for a control character, which no font draws. */
			static const uint8_t middle_dot[2] = {0xC2, 0xB7};
			const dd_status st = array_append_bytes(&out->display, dd_view_u8_make(middle_dot, 2));
			if (st != DD_OK)
			{
				return st;
			}
			col += 1;
		}
		else
		{
			const dd_status st = array_append_bytes(&out->display, dd_view_u8_make(s.p + i, next - i));
			if (st != DD_OK)
			{
				return st;
			}
			col += df_document_column_width(cp);
		}

		i = next;
	}

	df_document_cell* end_cell = (df_document_cell*)df_array_push(&out->cells);
	if (end_cell == NULL)
	{
		return DD_NO_MEMORY;
	}
	end_cell->source = r->end;
	end_cell->display = (uint32_t)out->display.count;
	end_cell->column = col;
	return DD_OK;
}

df_document_position df_document_state_position_at(const df_document_state* self, size_t row, double column,
                                                   dd_view_u8 bytes)
{
	LD_CHECK(self != NULL);
	df_document_position zero = {0, 0};
	if (row >= df_document_state_row_count(self))
	{
		return zero;
	}

	df_document_row_text t;
	df_document_row_text_init(&t);
	if (df_document_state_row_text(self, row, bytes, &t) != DD_OK || t.cells.count == 0)
	{
		df_document_row_text_free(&t);
		return zero;
	}

	const int32_t line = df_document_state_row_line(self, row);
	df_document_position result = {line, 0};

	for (size_t k = 0; k + 1 < t.cells.count; ++k)
	{
		const df_document_cell* c0 = (const df_document_cell*)df_array_at(&t.cells, k);
		const df_document_cell* c1 = (const df_document_cell*)df_array_at(&t.cells, k + 1);
		if (column < (double)(c0->column + c1->column) / 2.0)
		{
			result.offset = (int32_t)c0->source;
			df_document_row_text_free(&t);
			return result;
		}
	}

	const df_document_cell* back = (const df_document_cell*)df_array_last(&t.cells);
	result.offset = (int32_t)back->source;
	df_document_row_text_free(&t);
	return result;
}

df_document_position df_document_state_character_at(const df_document_state* self, size_t row, double column,
                                                    dd_view_u8 bytes)
{
	LD_CHECK(self != NULL);
	df_document_position zero = {0, 0};
	if (row >= df_document_state_row_count(self))
	{
		return zero;
	}

	df_document_row_text t;
	df_document_row_text_init(&t);
	if (df_document_state_row_text(self, row, bytes, &t) != DD_OK || t.cells.count == 0)
	{
		df_document_row_text_free(&t);
		return zero;
	}

	const int32_t line = df_document_state_row_line(self, row);
	/* The row's last character; an empty row has only its end. */
	const size_t last = t.cells.count > 1 ? t.cells.count - 2 : 0;
	df_document_position result = {line, 0};

	for (size_t k = 0; k < last; ++k)
	{
		const df_document_cell* c0 = (const df_document_cell*)df_array_at(&t.cells, k);
		const df_document_cell* c1 = (const df_document_cell*)df_array_at(&t.cells, k + 1);
		if (column < (double)c1->column)
		{
			result.offset = (int32_t)c0->source;
			df_document_row_text_free(&t);
			return result;
		}
	}

	const df_document_cell* last_cell = (const df_document_cell*)df_array_at(&t.cells, last);
	result.offset = (int32_t)last_cell->source;
	df_document_row_text_free(&t);
	return result;
}

static int32_t doc_line_count(const df_document_state* self)
{
	return df_document_state_is_text(self) ? (int32_t)self->text.lines.count
	                                       : (int32_t)df_document_state_row_count(self);
}

static dd_string doc_line_text(const df_document_state* self, int32_t line, dd_view_u8 bytes, df_array* dump_buf)
{
	if (df_document_state_is_text(self))
	{
		return df_document_text_line(&self->text, (size_t)line);
	}
	df_array_clear(dump_buf);
	const int32_t needed = df_document_dump_row_chars(self->columns);
	if (needed > 0 && df_array_reserve(dump_buf, (size_t)needed) == DD_OK)
	{
		dump_buf->count = (size_t)needed;
		dd_string out_line;
		if (df_document_dump_row(bytes, self->columns, (size_t)line, dd_slice_u8_make(dump_buf->p, (size_t)needed),
		                         &out_line) == DD_OK)
		{
			return out_line;
		}
	}
	return dd_string_make(NULL, 0);
}

void df_document_state_select_all(df_document_state* self, dd_view_u8 bytes)
{
	LD_CHECK(df_is_ui_thread());
	LD_CHECK(self != NULL);
	const int32_t lines = doc_line_count(self);
	if (lines == 0)
	{
		return;
	}

	df_array dump;
	df_array_init(&dump, sizeof(uint8_t));
	const dd_string last = doc_line_text(self, lines - 1, bytes, &dump);
	const df_document_position from = {0, 0};
	const df_document_position to = {lines - 1, (int32_t)last.len};
	df_document_state_select(self, from, to);
	df_array_free(&dump);
}

void df_document_state_select_word(df_document_state* self, df_document_position at, dd_view_u8 bytes)
{
	LD_CHECK(df_is_ui_thread());
	LD_CHECK(self != NULL);
	if (at.line < 0 || at.line >= doc_line_count(self))
	{
		return;
	}

	df_array dump;
	df_array_init(&dump, sizeof(uint8_t));
	const dd_string s = doc_line_text(self, at.line, bytes, &dump);
	const int32_t size = (int32_t)s.len;
	const bool dump_text = !df_document_state_is_text(self);

	int32_t begin = df_clamp_i32(at.offset, 0, size);
	int32_t end = begin;

	if (end < size && (dump_text ? s.p[end] != ' ' : is_word_byte(s.p[end])))
	{
		while (begin > 0 && (dump_text ? s.p[begin - 1] != ' ' : is_word_byte(s.p[begin - 1])))
		{
			--begin;
		}
		while (end < size && (dump_text ? s.p[end] != ' ' : is_word_byte(s.p[end])))
		{
			++end;
		}
	}
	else if (end < size)
	{
		/* Only ASCII is outside a word, so the character is one byte. */
		++end;
	}

	const df_document_position from = {at.line, begin};
	const df_document_position to = {at.line, end};
	df_document_state_select(self, from, to);
	df_array_free(&dump);
}

dd_status df_document_state_selected_text(const df_document_state* self, dd_view_u8 bytes, dd_arena* arena,
                                          dd_string* out)
{
	LD_CHECK(self != NULL && arena != NULL && out != NULL);
	*out = dd_string_make(NULL, 0);
	if (!df_document_state_has_selection(self))
	{
		return DD_OK;
	}

	df_document_position from;
	df_document_position to;
	df_document_state_selection(self, &from, &to);
	const int32_t lines = doc_line_count(self);

	df_array buf;
	df_array_init(&buf, sizeof(uint8_t));
	df_array dump;
	df_array_init(&dump, sizeof(uint8_t));

	for (int32_t line = df_max_i32(0, from.line); line <= to.line && line < lines; ++line)
	{
		const dd_string s = doc_line_text(self, line, bytes, &dump);
		const size_t begin = line == from.line ? df_min_size((size_t)df_max_i32(0, from.offset), s.len) : 0;
		const size_t end = line == to.line ? df_min_size((size_t)df_max_i32(0, to.offset), s.len) : s.len;
		size_t part_len = end > begin ? end - begin : 0;

		/* A dump's rows are padded to one width; the padding is not part of what was selected. */
		if (!df_document_state_is_text(self))
		{
			while (part_len > 0 && s.p[begin + part_len - 1] == ' ')
			{
				--part_len;
			}
		}

		if (line != from.line)
		{
			static const uint8_t crlf[2] = {'\r', '\n'};
			const dd_status st = array_append_bytes(&buf, dd_view_u8_make(crlf, 2));
			if (st != DD_OK)
			{
				df_array_free(&buf);
				df_array_free(&dump);
				return st;
			}
		}

		if (part_len > 0)
		{
			const dd_status st = array_append_bytes(&buf, dd_view_u8_make(s.p + begin, part_len));
			if (st != DD_OK)
			{
				df_array_free(&buf);
				df_array_free(&dump);
				return st;
			}
		}
	}

	df_array_free(&dump);

	if (buf.count > 0)
	{
		const dd_string copied = dd_arena_string(arena, dd_string_make(buf.p, buf.count));
		if (copied.p == NULL)
		{
			df_array_free(&buf);
			return DD_NO_MEMORY;
		}
		*out = copied;
	}

	df_array_free(&buf);
	return DD_OK;
}
