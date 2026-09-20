// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Subtitles: reading ASS scripts and dialogue as FFmpeg's decoders give them, placing and
// rasterising events for the picture as it is drawn, one picture at a time from an image stream, the event
// store a playing session keeps, and the choice of track from a video's streams and sidecars.

#include "av_subtitle.h"
#include "files.h"

#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/raster.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/backend.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- String & number helpers --------------------------------------------------------------------------------- */

static size_t split_fields(dd_string s, char separator, dd_string* out, size_t max_fields)
{
	size_t count = 0;
	while (count + 1u < max_fields)
	{
		const uint8_t* sep = (const uint8_t*)memchr(s.p, (int)separator, s.len);
		if (sep == NULL)
		{
			break;
		}
		const size_t at = (size_t)(sep - s.p);
		out[count++] = dd_string_make((const uint8_t*)s.p, at);
		s.p += at + 1u;
		s.len -= at + 1u;
	}
	out[count++] = s;
	return count;
}

static bool is_ascii_digit(uint8_t c)
{
	return c >= '0' && c <= '9';
}

static int32_t subtitle_to_int(dd_string s, int32_t fallback)
{
	s = txt_str_trim(s);
	if (s.len == 0)
	{
		return fallback;
	}

	size_t i = 0;
	bool neg = false;
	if (s.p[i] == '+')
	{
		++i;
	}
	else if (s.p[i] == '-')
	{
		neg = true;
		++i;
	}

	if (i >= s.len || !is_ascii_digit(s.p[i]))
	{
		return fallback;
	}

	int64_t val = 0;
	while (i < s.len && is_ascii_digit(s.p[i]))
	{
		val = val * 10 + (int64_t)(s.p[i] - '0');
		if (val > INT32_MAX)
		{
			val = INT32_MAX;
			break;
		}
		++i;
	}
	return (int32_t)(neg ? -val : val);
}

static double subtitle_to_double(dd_string s, double fallback)
{
	s = txt_str_trim(s);
	if (s.len == 0 || s.len >= 64)
	{
		return fallback;
	}
	char buf[64];
	memcpy(buf, s.p, s.len);
	buf[s.len] = '\0';
	char* end = NULL;
	const double v = strtod(buf, &end);
	if (end == buf)
	{
		return fallback;
	}
	return v;
}

static bool parse_hex_u32(dd_string s, uint32_t* out)
{
	if (s.len == 0)
	{
		return false;
	}
	uint32_t val = 0;
	for (size_t i = 0; i < s.len; ++i)
	{
		const uint8_t c = s.p[i];
		uint32_t d = 0;
		if (c >= '0' && c <= '9')
		{
			d = (uint32_t)(c - '0');
		}
		else if (c >= 'a' && c <= 'f')
		{
			d = (uint32_t)(c - 'a' + 10);
		}
		else if (c >= 'A' && c <= 'F')
		{
			d = (uint32_t)(c - 'A' + 10);
		}
		else
		{
			return false;
		}
		val = (val << 4u) | d;
	}
	*out = val;
	return true;
}

/* &HAABBGGRR, &HBBGGRR or a decimal, with ASS's alpha where 0 is opaque, as 0xAABBGGRR straight alpha. */
static uint32_t ass_color(dd_string s, uint32_t fallback)
{
	s = txt_str_trim(s);
	while (s.len > 0 && (s.p[s.len - 1u] == '&' || s.p[s.len - 1u] == 'H' || s.p[s.len - 1u] == 'h'))
	{
		--s.len;
	}

	uint32_t value = 0;
	if (s.len >= 2u && s.p[0] == '&' && (s.p[1] == 'H' || s.p[1] == 'h'))
	{
		s.p += 2;
		s.len -= 2u;
		if (!parse_hex_u32(s, &value))
		{
			return fallback;
		}
	}
	else
	{
		if (s.len == 0 || (!is_ascii_digit(s.p[0]) && s.p[0] != '-'))
		{
			return fallback;
		}
		value = (uint32_t)subtitle_to_int(s, 0);
	}

	const uint32_t ass_alpha = value >> 24u;
	return (value & 0x00FFFFFFu) | ((255u - ass_alpha) << 24u);
}

static bool ass_bool(dd_string s)
{
	return subtitle_to_int(s, 0) != 0;
}

/* SSA's \a numbers its alignments 1-3 along the bottom, +4 for the top and +8 for the middle. */
static int32_t legacy_alignment(int32_t a)
{
	const int32_t column = ((a - 1) & 3) + 1;
	if ((a & 4) != 0)
	{
		return column + 6;
	}
	if ((a & 8) != 0)
	{
		return column + 3;
	}
	return column;
}

static bool dd_starts(dd_string s, const char* prefix)
{
	const size_t plen = strlen(prefix);
	return s.len >= plen && memcmp(s.p, prefix, plen) == 0;
}

/* ---- Styles & Script ----------------------------------------------------------------------------------------- */

df_subtitle_style df_subtitle_style_default(void)
{
	df_subtitle_style s;
	memset(&s, 0, sizeof(s));
	s.name = df_intern(df_cs("Default"));
	s.font = df_intern(df_cs("Arial"));
	s.size = 16.0;
	s.primary = 0xFFFFFFFFu;
	s.outline_color = 0xFF000000u;
	s.outline = 1.0;
	s.bold = false;
	s.italic = false;
	s.alignment = 2;
	s.margin_l = 10;
	s.margin_r = 10;
	s.margin_v = 10;
	return s;
}

void df_subtitle_script_init(df_subtitle_script* script)
{
	LD_CHECK(script != NULL);
	script->play_res_x = 384;
	script->play_res_y = 288;
	df_array_init(&script->styles, sizeof(df_subtitle_style));
}

void df_subtitle_script_free(df_subtitle_script* script)
{
	if (script != NULL)
	{
		df_array_free(&script->styles);
	}
}

dd_status df_subtitle_script_copy(df_subtitle_script* dst, const df_subtitle_script* src)
{
	LD_CHECK(dst != NULL);
	LD_CHECK(src != NULL);
	if (dst->styles.stride == 0)
	{
		df_array_init(&dst->styles, sizeof(df_subtitle_style));
	}
	const dd_status st = df_array_copy(&dst->styles, &src->styles);
	if (st == DD_OK)
	{
		dst->play_res_x = src->play_res_x;
		dst->play_res_y = src->play_res_y;
	}
	return st;
}

df_subtitle_style df_subtitle_script_style(const df_subtitle_script* script, dd_string name)
{
	if (script != NULL)
	{
		for (size_t i = 0; i < script->styles.count; ++i)
		{
			const df_subtitle_style* s = (const df_subtitle_style*)df_array_at(&script->styles, i);
			if (df_text_ieq(s->name, name))
			{
				return *s;
			}
		}
		for (size_t i = 0; i < script->styles.count; ++i)
		{
			const df_subtitle_style* s = (const df_subtitle_style*)df_array_at(&script->styles, i);
			if (df_text_ieq(s->name, df_cs("Default")))
			{
				return *s;
			}
		}
		if (script->styles.count > 0)
		{
			return *(const df_subtitle_style*)df_array_at(&script->styles, 0);
		}
	}
	return df_subtitle_style_default();
}

void df_parse_ass_header(dd_string header, df_subtitle_script* out)
{
	LD_CHECK(out != NULL);
	df_subtitle_script_free(out);
	df_subtitle_script_init(out);

	dd_string format[64];
	size_t format_count = 0;
	bool in_styles = false;
	bool legacy = false;

	size_t pos = 0;
	while (pos < header.len)
	{
		size_t end = pos;
		while (end < header.len && header.p[end] != '\n' && header.p[end] != '\r')
		{
			++end;
		}
		dd_string line = txt_str_trim(dd_string_make((const uint8_t*)(header.p + pos), end - pos));
		pos = end + 1u;

		if (line.len == 0)
		{
			continue;
		}

		if (line.p[0] == '[')
		{
			legacy = df_text_ieq(line, df_cs("[V4 Styles]"));
			in_styles = legacy || df_text_ieq(line, df_cs("[V4+ Styles]"));
			continue;
		}

		const uint8_t* colon_p = (const uint8_t*)memchr(line.p, ':', line.len);
		if (colon_p == NULL)
		{
			continue;
		}
		const size_t colon = (size_t)(colon_p - line.p);
		const dd_string key = txt_str_trim(dd_string_make((const uint8_t*)line.p, colon));
		const dd_string value = txt_str_trim(
			dd_string_make((const uint8_t*)(line.p + colon + 1u), line.len - colon - 1u));

		if (df_text_ieq(key, df_cs("PlayResX")))
		{
			out->play_res_x = df_max_i32(1, subtitle_to_int(value, 384));
		}
		else if (df_text_ieq(key, df_cs("PlayResY")))
		{
			out->play_res_y = df_max_i32(1, subtitle_to_int(value, 288));
		}
		else if (in_styles && df_text_ieq(key, df_cs("Format")))
		{
			format_count = split_fields(value, ',', format, 64);
			for (size_t i = 0; i < format_count; ++i)
			{
				format[i] = txt_str_trim(format[i]);
			}
		}
		else if (in_styles && df_text_ieq(key, df_cs("Style")))
		{
			df_subtitle_style style = df_subtitle_style_default();
			dd_string fields[64];
			const size_t max_f = format_count > 0 ? format_count : 1u;
			const size_t field_count = split_fields(value, ',', fields, max_f);

			for (size_t i = 0; i < field_count && i < format_count; ++i)
			{
				const dd_string name = format[i];
				const dd_string field = txt_str_trim(fields[i]);

				if (df_text_ieq(name, df_cs("Name")))
				{
					style.name = df_intern(field);
				}
				else if (df_text_ieq(name, df_cs("Fontname")))
				{
					style.font = df_intern(field);
				}
				else if (df_text_ieq(name, df_cs("Fontsize")))
				{
					const double sz = subtitle_to_double(field, 16.0);
					style.size = sz > 1.0 ? sz : 1.0;
				}
				else if (df_text_ieq(name, df_cs("PrimaryColour")))
				{
					style.primary = ass_color(field, style.primary);
				}
				else if (df_text_ieq(name, df_cs("OutlineColour")))
				{
					style.outline_color = ass_color(field, style.outline_color);
				}
				else if (df_text_ieq(name, df_cs("Bold")))
				{
					style.bold = ass_bool(field);
				}
				else if (df_text_ieq(name, df_cs("Italic")))
				{
					style.italic = ass_bool(field);
				}
				else if (df_text_ieq(name, df_cs("Outline")))
				{
					const double ol = subtitle_to_double(field, 1.0);
					style.outline = ol > 0.0 ? ol : 0.0;
				}
				else if (df_text_ieq(name, df_cs("Alignment")))
				{
					const int32_t a = subtitle_to_int(field, 2);
					if (legacy && a >= 1 && a <= 11)
					{
						style.alignment = legacy_alignment(a);
					}
					else if (!legacy && a >= 1 && a <= 9)
					{
						style.alignment = a;
					}
				}
				else if (df_text_ieq(name, df_cs("MarginL")))
				{
					style.margin_l = subtitle_to_int(field, 10);
				}
				else if (df_text_ieq(name, df_cs("MarginR")))
				{
					style.margin_r = subtitle_to_int(field, 10);
				}
				else if (df_text_ieq(name, df_cs("MarginV")))
				{
					style.margin_v = subtitle_to_int(field, 10);
				}
			}

			df_subtitle_style* dst = (df_subtitle_style*)df_array_push(&out->styles);
			if (dst != NULL)
			{
				*dst = style;
			}
		}
	}
}

df_ass_event_fields df_split_ass_event(dd_string ass)
{
	df_ass_event_fields result;
	memset(&result, 0, sizeof(result));

	dd_string fields[9];
	const size_t count = split_fields(ass, ',', fields, 9);
	if (count < 9)
	{
		result.text = ass;
		return result;
	}

	result.style = txt_str_trim(fields[2]);
	result.margin_l = subtitle_to_int(fields[4], 0);
	result.margin_r = subtitle_to_int(fields[5], 0);
	result.margin_v = subtitle_to_int(fields[6], 0);
	result.text = fields[8];
	return result;
}

/* ---- Dialogue text & runs ------------------------------------------------------------------------------------ */

void df_subtitle_text_init(df_subtitle_text* text)
{
	LD_CHECK(text != NULL);
	memset(text, 0, sizeof(*text));
	df_array_init(&text->runs, sizeof(df_subtitle_run));
	text->font = df_intern(df_cs("Arial"));
	text->size = 16.0;
	text->outline = 1.0;
	text->outline_color = 0xFF000000u;
	text->alignment = 2;
	text->margin_l = 10;
	text->margin_r = 10;
	text->margin_v = 10;
}

void df_subtitle_text_free(df_subtitle_text* text)
{
	if (text != NULL)
	{
		df_array_free(&text->runs);
	}
}

dd_status df_subtitle_text_copy(df_subtitle_text* dst, const df_subtitle_text* src)
{
	LD_CHECK(dst != NULL);
	LD_CHECK(src != NULL);
	if (dst->runs.stride == 0)
	{
		df_array_init(&dst->runs, sizeof(df_subtitle_run));
	}
	const dd_status st = df_array_copy(&dst->runs, &src->runs);
	if (st == DD_OK)
	{
		dst->font = src->font;
		dst->size = src->size;
		dst->outline = src->outline;
		dst->outline_color = src->outline_color;
		dst->alignment = src->alignment;
		dst->margin_l = src->margin_l;
		dst->margin_r = src->margin_r;
		dst->margin_v = src->margin_v;
		dst->has_position = src->has_position;
		dst->position = src->position;
	}
	return st;
}

dd_string df_subtitle_text_plain(const df_subtitle_text* text, dd_slice_u8 out)
{
	if (out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	out.p[0] = '\0';
	if (text == NULL)
	{
		return df_string_empty();
	}
	dd_string res = df_text_copy(out, df_string_empty());
	for (size_t i = 0; i < text->runs.count; ++i)
	{
		const df_subtitle_run* r = (const df_subtitle_run*)df_array_at(&text->runs, i);
		res = df_text_append(out, r->text);
	}
	return res;
}

static void flush_run(df_subtitle_text* result, const df_subtitle_run* current, const df_array* buf)
{
	if (buf->count == 0)
	{
		return;
	}
	const dd_string part = dd_string_make((const uint8_t*)buf->p, buf->count);
	if (result->runs.count > 0)
	{
		df_subtitle_run* last = (df_subtitle_run*)df_array_last(&result->runs);
		if (last->bold == current->bold && last->italic == current->italic && last->color == current->color)
		{
			/* Combine with previous run via temporary stack or heap buffer if needed. */
			const size_t total = last->text.len + part.len;
			const dd_allocator* alloc = df_alloc();
			uint8_t* combined = (uint8_t*)alloc->alloc(alloc->ctx, total);
			if (combined != NULL)
			{
				memcpy(combined, last->text.p, last->text.len);
				memcpy(combined + last->text.len, part.p, part.len);
				last->text = df_intern(dd_string_make((const uint8_t*)combined, total));
				alloc->free(alloc->ctx, combined, total);
			}
			return;
		}
	}

	df_subtitle_run* added = (df_subtitle_run*)df_array_push(&result->runs);
	if (added != NULL)
	{
		*added = *current;
		added->text = df_intern(part);
	}
}

static void apply_override(df_subtitle_text* result, df_subtitle_run* current, const df_subtitle_style* style,
                           bool* drawing, dd_string tag)
{
	if (dd_starts(tag, "pos("))
	{
		tag.p += 4;
		tag.len -= 4u;
		const uint8_t* close_p = (const uint8_t*)memchr(tag.p, ')', tag.len);
		const size_t inner_len = close_p != NULL ? (size_t)(close_p - tag.p) : tag.len;
		dd_string args[2];
		if (split_fields(dd_string_make((const uint8_t*)tag.p, inner_len), ',', args, 2) == 2u)
		{
			result->has_position = true;
			result->position.x = subtitle_to_double(args[0], 0.0);
			result->position.y = subtitle_to_double(args[1], 0.0);
		}
	}
	else if (dd_starts(tag, "an"))
	{
		tag.p += 2;
		tag.len -= 2u;
		const int32_t a = subtitle_to_int(tag, 0);
		if (a >= 1 && a <= 9)
		{
			result->alignment = a;
		}
	}
	else if (dd_starts(tag, "1a") || dd_starts(tag, "alpha"))
	{
		const size_t skip = dd_starts(tag, "1a") ? 2u : 5u;
		tag.p += skip;
		tag.len -= skip;
		dd_string digits = txt_str_trim(tag);
		while (digits.len > 0 && (digits.p[digits.len - 1u] == '&' || digits.p[digits.len - 1u] == 'H' ||
		                          digits.p[digits.len - 1u] == 'h'))
		{
			--digits.len;
		}
		if (digits.len >= 2u && digits.p[0] == '&' && (digits.p[1] == 'H' || digits.p[1] == 'h'))
		{
			digits.p += 2;
			digits.len -= 2u;
		}
		uint32_t v = 0;
		if (parse_hex_u32(digits, &v))
		{
			current->color = (current->color & 0x00FFFFFFu) | ((255u - (v & 0xFFu)) << 24u);
		}
	}
	else if (dd_starts(tag, "a"))
	{
		tag.p += 1;
		tag.len -= 1u;
		if (tag.len > 0 && is_ascii_digit(tag.p[0]))
		{
			const int32_t a = subtitle_to_int(tag, 0);
			if (a >= 1 && a <= 11)
			{
				result->alignment = legacy_alignment(a);
			}
		}
	}
	else if (dd_starts(tag, "1c") || dd_starts(tag, "c"))
	{
		const size_t skip = dd_starts(tag, "1c") ? 2u : 1u;
		tag.p += skip;
		tag.len -= skip;
		const uint32_t rgb = ass_color(tag, current->color) & 0x00FFFFFFu;
		current->color = (current->color & 0xFF000000u) | rgb;
	}
	else if (dd_starts(tag, "b"))
	{
		tag.p += 1;
		tag.len -= 1u;
		if (tag.len == 0)
		{
			current->bold = style->bold;
		}
		else if (is_ascii_digit(tag.p[0]))
		{
			current->bold = subtitle_to_int(tag, 0) != 0;
		}
	}
	else if (dd_starts(tag, "i"))
	{
		tag.p += 1;
		tag.len -= 1u;
		if (tag.len == 0)
		{
			current->italic = style->italic;
		}
		else if (is_ascii_digit(tag.p[0]))
		{
			current->italic = subtitle_to_int(tag, 0) != 0;
		}
	}
	else if (dd_starts(tag, "p"))
	{
		tag.p += 1;
		tag.len -= 1u;
		if (tag.len > 0 && is_ascii_digit(tag.p[0]))
		{
			*drawing = subtitle_to_int(tag, 0) != 0;
		}
	}
	else if (dd_starts(tag, "r"))
	{
		current->bold = style->bold;
		current->italic = style->italic;
		current->color = style->primary;
	}
}

void df_parse_ass_dialogue(dd_string text, const df_subtitle_style* style, df_subtitle_text* out)
{
	LD_CHECK(style != NULL);
	LD_CHECK(out != NULL);

	df_subtitle_text_free(out);
	df_subtitle_text_init(out);
	out->font = style->font;
	out->size = style->size;
	out->outline = style->outline;
	out->outline_color = style->outline_color;
	out->alignment = style->alignment;
	out->margin_l = style->margin_l;
	out->margin_r = style->margin_r;
	out->margin_v = style->margin_v;

	df_subtitle_run current;
	memset(&current, 0, sizeof(current));
	current.bold = style->bold;
	current.italic = style->italic;
	current.color = style->primary;
	bool drawing = false;

	df_array buf;
	df_array_init(&buf, 1);

	for (size_t i = 0; i < text.len;)
	{
		const uint8_t c = text.p[i];
		if (c == '{')
		{
			const uint8_t* close_p = (const uint8_t*)memchr(text.p + i + 1u, '}', text.len - i - 1u);
			if (close_p == NULL)
			{
				if (!drawing)
				{
					(void)df_array_append(&buf, dd_view_of(text.p + i, text.len - i));
				}
				break;
			}

			flush_run(out, &current, &buf);
			df_array_clear(&buf);

			const size_t close = (size_t)(close_p - text.p);
			const dd_string block = dd_string_make((const uint8_t*)(text.p + i + 1u), close - i - 1u);
			size_t at = 0;

			while (at < block.len)
			{
				const uint8_t* slash_p = (const uint8_t*)memchr(block.p + at, '\\', block.len - at);
				if (slash_p == NULL)
				{
					break;
				}
				const size_t slash = (size_t)(slash_p - block.p);
				size_t end = slash + 1u;
				int32_t depth = 0;

				while (end < block.len && (block.p[end] != '\\' || depth > 0))
				{
					if (block.p[end] == '(')
					{
						++depth;
					}
					else if (block.p[end] == ')')
					{
						--depth;
					}
					++end;
				}

				const dd_string tag = txt_str_trim(
					dd_string_make((const uint8_t*)(block.p + slash + 1u), end - slash - 1u));
				apply_override(out, &current, style, &drawing, tag);
				at = end;
			}

			i = close + 1u;
			continue;
		}

		if (c == '\\' && i + 1u < text.len)
		{
			const uint8_t next = text.p[i + 1u];
			if (next == 'N' || next == 'n')
			{
				if (!drawing)
				{
					uint8_t* ch = (uint8_t*)df_array_push(&buf);
					if (ch != NULL)
					{
						*ch = '\n';
					}
				}
				i += 2u;
				continue;
			}
			if (next == 'h')
			{
				if (!drawing)
				{
					const uint8_t nbsp[2] = {0xC2u, 0xA0u};
					(void)df_array_append(&buf, dd_view_of(nbsp, 2));
				}
				i += 2u;
				continue;
			}
		}

		if (!drawing)
		{
			uint8_t* ch = (uint8_t*)df_array_push(&buf);
			if (ch != NULL)
			{
				*ch = c;
			}
		}
		++i;
	}

	flush_run(out, &current, &buf);
	df_array_free(&buf);

	/* Trailing breaks would only add an empty line under the dialogue. */
	while (out->runs.count > 0)
	{
		df_subtitle_run* last = (df_subtitle_run*)df_array_last(&out->runs);
		size_t len = last->text.len;
		while (len > 0 && (last->text.p[len - 1u] == '\n' || last->text.p[len - 1u] == ' '))
		{
			--len;
		}
		if (len > 0)
		{
			last->text = df_intern(dd_string_make((const uint8_t*)last->text.p, len));
			break;
		}
		df_array_remove(&out->runs, out->runs.count - 1u);
	}
}

/* ---- Images & Bitmaps ---------------------------------------------------------------------------------------- */

void df_subtitle_image_init(df_subtitle_image* image)
{
	LD_CHECK(image != NULL);
	memset(image, 0, sizeof(*image));
	df_array_init(&image->indices, sizeof(uint8_t));
	df_array_init(&image->palette, sizeof(uint32_t));
}

void df_subtitle_image_free(df_subtitle_image* image)
{
	if (image != NULL)
	{
		df_array_free(&image->indices);
		df_array_free(&image->palette);
	}
}

dd_status df_subtitle_image_copy(df_subtitle_image* dst, const df_subtitle_image* src)
{
	LD_CHECK(dst != NULL);
	LD_CHECK(src != NULL);
	if (dst->indices.stride == 0)
	{
		df_array_init(&dst->indices, sizeof(uint8_t));
	}
	if (dst->palette.stride == 0)
	{
		df_array_init(&dst->palette, sizeof(uint32_t));
	}
	dd_status st = df_array_copy(&dst->indices, &src->indices);
	if (st == DD_OK)
	{
		st = df_array_copy(&dst->palette, &src->palette);
	}
	if (st == DD_OK)
	{
		dst->rect = src->rect;
	}
	return st;
}

df_image* df_subtitle_image_surface(const df_subtitle_image* image)
{
	if (image == NULL)
	{
		return NULL;
	}
	const int32_t w = image->rect.right - image->rect.left;
	const int32_t h = image->rect.bottom - image->rect.top;
	if (w <= 0 || h <= 0 || image->indices.count < (size_t)w * (size_t)h)
	{
		return NULL;
	}

	df_image* surface = df_image_create(DD_PIXEL_BGRA8, w, h);
	if (surface == NULL)
	{
		return NULL;
	}

	const uint32_t* pal = (const uint32_t*)(const void*)image->palette.p;
	for (int32_t y = 0; y < h; ++y)
	{
		uint8_t* const dst = surface->pixels.pixels + (size_t)y * (size_t)surface->pixels.stride;
		const uint8_t* const src = image->indices.p + (size_t)y * (size_t)w;

		for (int32_t x = 0; x < w; ++x)
		{
			const uint8_t index = src[x];
			const uint32_t c = index < image->palette.count ? pal[index] : 0u;
			uint8_t* const p = dst + (size_t)x * 4u;
			p[0] = (uint8_t)(c & 0xFFu);
			p[1] = (uint8_t)((c >> 8u) & 0xFFu);
			p[2] = (uint8_t)((c >> 16u) & 0xFFu);
			p[3] = (uint8_t)((c >> 24u) & 0xFFu);
		}
	}

	return surface;
}

void df_subtitle_bitmap_free(df_subtitle_bitmap* bitmap)
{
	if (bitmap != NULL)
	{
		df_image_release(bitmap->surface);
		bitmap->surface = NULL;
	}
}

void df_subtitle_event_init(df_subtitle_event* event)
{
	LD_CHECK(event != NULL);
	memset(event, 0, sizeof(*event));
	df_subtitle_text_init(&event->text);
	df_array_init(&event->images, sizeof(df_subtitle_image));
	df_array_init(&event->bitmaps, sizeof(df_subtitle_bitmap));
}

void df_subtitle_event_free(df_subtitle_event* event)
{
	if (event == NULL)
	{
		return;
	}
	df_subtitle_text_free(&event->text);
	for (size_t i = 0; i < event->images.count; ++i)
	{
		df_subtitle_image* img = (df_subtitle_image*)df_array_at(&event->images, i);
		df_subtitle_image_free(img);
	}
	df_array_free(&event->images);
	for (size_t i = 0; i < event->bitmaps.count; ++i)
	{
		df_subtitle_bitmap* bmp = (df_subtitle_bitmap*)df_array_at(&event->bitmaps, i);
		df_subtitle_bitmap_free(bmp);
	}
	df_array_free(&event->bitmaps);
}

static void clear_event_bitmaps(df_subtitle_event* event)
{
	for (size_t i = 0; i < event->bitmaps.count; ++i)
	{
		df_subtitle_bitmap* bmp = (df_subtitle_bitmap*)df_array_at(&event->bitmaps, i);
		df_subtitle_bitmap_free(bmp);
	}
	df_array_clear(&event->bitmaps);
}

/* ---- Placement & Rasterising --------------------------------------------------------------------------------- */

df_rectd df_place_subtitle(ld_size video, ld_size script_canvas, df_sized block, int32_t alignment, int32_t margin_l,
                           int32_t margin_r, int32_t margin_v, bool has_position, df_pointd position)
{
	const double sx = script_canvas.width > 0 ? (double)video.width / (double)script_canvas.width : 1.0;
	const double sy = script_canvas.height > 0 ? (double)video.height / (double)script_canvas.height : 1.0;
	const int32_t clamped_align = df_clamp_i32(alignment, 1, 9);
	const int32_t column = (clamped_align - 1) % 3;
	const int32_t row = (clamped_align - 1) / 3;

	double x = 0.0;
	double y = 0.0;

	if (has_position)
	{
		const double px = position.x * sx;
		const double py = position.y * sy;
		x = column == 0 ? px : (column == 1 ? px - block.width / 2.0 : px - block.width);
		y = row == 0 ? py - block.height : (row == 1 ? py - block.height / 2.0 : py);
	}
	else
	{
		const double left = (double)margin_l * sx;
		const double right = (double)video.width - (double)margin_r * sx;
		x = column == 0 ? left : (column == 1 ? (left + right - block.width) / 2.0 : right - block.width);
		y = row == 0 ? (double)video.height - (double)margin_v * sy - block.height
		             : (row == 1 ? ((double)video.height - block.height) / 2.0 : (double)margin_v * sy);
	}

	const double max_x = (double)video.width - block.width;
	const double max_y = (double)video.height - block.height;
	x = df_clamp_f64(x, 0.0, max_x > 0.0 ? max_x : 0.0);
	y = df_clamp_f64(y, 0.0, max_y > 0.0 ? max_y : 0.0);

	df_rectd r;
	r.x = x;
	r.y = y;
	r.width = block.width;
	r.height = block.height;
	return r;
}

static bool rectd_intersects(df_rectd a, df_rectd b)
{
	return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}

void df_place_subtitles_on_picture(const df_array* shown, ld_size video, ld_rect picture, int32_t clear_above,
                                   double raise, int32_t gap, df_array* out_placements)
{
	LD_CHECK(out_placements != NULL);
	df_array_clear(out_placements);

	const int32_t pic_w = picture.right - picture.left;
	const int32_t pic_h = picture.bottom - picture.top;
	if (shown == NULL || video.width <= 0 || video.height <= 0 || pic_w <= 0 || pic_h <= 0)
	{
		return;
	}

	typedef struct placed_item
	{
		const df_subtitle_bitmap* bitmap;
		df_rectd bounds;
		bool lower;
	} placed_item;

	df_array layout;
	df_array_init(&layout, sizeof(placed_item));
	const double middle = (double)video.height / 2.0;

	for (size_t ei = 0; ei < shown->count; ++ei)
	{
		const df_subtitle_event* e = (const df_subtitle_event*)df_array_at(shown, ei);
		const size_t first = layout.count;

		for (size_t bi = 0; bi < e->bitmaps.count; ++bi)
		{
			const df_subtitle_bitmap* b = (const df_subtitle_bitmap*)df_array_at(&e->bitmaps, bi);
			if (b->surface != NULL)
			{
				placed_item* item = (placed_item*)df_array_push(&layout);
				if (item != NULL)
				{
					item->bitmap = b;
					item->bounds = b->bounds;
					item->lower = b->bounds.y + b->bounds.height / 2.0 >= middle;
				}
			}
		}

		for (size_t i = first; i < layout.count; ++i)
		{
			placed_item* p = (placed_item*)df_array_at(&layout, i);
			for (int32_t attempt = 0; attempt < 8; ++attempt)
			{
				const placed_item* hit = NULL;
				for (size_t j = 0; j < first; ++j)
				{
					const placed_item* earlier = (const placed_item*)df_array_at(&layout, j);
					if (rectd_intersects(earlier->bounds, p->bounds))
					{
						hit = earlier;
						break;
					}
				}
				if (hit == NULL)
				{
					break;
				}
				p->bounds.y = p->lower ? hit->bounds.y - p->bounds.height : hit->bounds.y + hit->bounds.height;
			}
		}
	}

	const double sx = (double)pic_w / (double)video.width;
	const double sy = (double)pic_h / (double)video.height;
	double lift = 0.0;

	if (clear_above > 0 && raise > 0.0)
	{
		double lowest = 0.0;
		for (size_t i = 0; i < layout.count; ++i)
		{
			const placed_item* p = (const placed_item*)df_array_at(&layout, i);
			if (p->lower)
			{
				const double bottom = (double)picture.top + (p->bounds.y + p->bounds.height) * sy;
				if (bottom > lowest)
				{
					lowest = bottom;
				}
			}
		}
		const double excess = lowest + (double)gap - (double)clear_above;
		if (excess > 0.0)
		{
			lift = excess * (raise < 1.0 ? raise : 1.0);
		}
	}

	for (size_t i = 0; i < layout.count; ++i)
	{
		const placed_item* p = (const placed_item*)df_array_at(&layout, i);
		const double vx = (double)picture.left + p->bounds.x * sx;
		const double vy = (double)picture.top + p->bounds.y * sy - (p->lower ? lift : 0.0);
		const double vw = p->bounds.width * sx;
		const double vh = p->bounds.height * sy;

		df_subtitle_placement* pl = (df_subtitle_placement*)df_array_push(out_placements);
		if (pl != NULL)
		{
			pl->bitmap = p->bitmap;
			pl->bounds.left = (int32_t)llround(vx);
			pl->bounds.top = (int32_t)llround(vy);
			pl->bounds.right = (int32_t)llround(vx + vw);
			pl->bounds.bottom = (int32_t)llround(vy + vh);
		}
	}

	df_array_free(&layout);
}

void df_render_subtitle_text(const df_subtitle_text* text, const df_subtitle_script* script, ld_size video,
                             df_array* out_bitmaps)
{
	LD_CHECK(out_bitmaps != NULL);
	if (text == NULL || script == NULL || text->runs.count == 0 || video.width <= 0 || video.height <= 0)
	{
		return;
	}

	const double sx = (double)video.width / (double)script->play_res_x;
	const double sy = (double)video.height / (double)script->play_res_y;
	const int32_t column = (df_clamp_i32(text->alignment, 1, 9) - 1) % 3;

	df_styled_text_spec spec;
	memset(&spec, 0, sizeof(spec));
	spec.runs = (const df_subtitle_run*)(const void*)text->runs.p;
	spec.run_count = text->runs.count;
	spec.font_family = text->font;
	spec.font_px = (float)(text->size * sy);
	spec.outline_px = (float)(text->outline * sy > 1.0 ? text->outline * sy : 1.0);
	spec.outline_color = text->outline_color;
	spec.alignment = column;
	spec.wrap_width = df_max_i32(1, (int32_t)((double)video.width - (double)(text->margin_l + text->margin_r) * sx));

	df_image* surface = df_render_styled_text(&spec);
	if (surface == NULL)
	{
		return;
	}

	df_sized block;
	block.width = (double)surface->pixels.width;
	block.height = (double)surface->pixels.height;
	ld_size canvas;
	canvas.width = script->play_res_x;
	canvas.height = script->play_res_y;

	df_subtitle_bitmap* bmp = (df_subtitle_bitmap*)df_array_push(out_bitmaps);
	if (bmp != NULL)
	{
		bmp->surface = surface;
		bmp->bounds = df_place_subtitle(video, canvas, block, text->alignment, text->margin_l, text->margin_r,
		                                text->margin_v, text->has_position, text->position);
	}
	else
	{
		df_image_release(surface);
	}
}

void df_render_subtitle_images(const df_array* images, ld_size canvas, ld_size video, df_array* out_bitmaps)
{
	LD_CHECK(out_bitmaps != NULL);
	if (images == NULL || video.width <= 0 || video.height <= 0)
	{
		return;
	}

	const ld_size from = (canvas.width > 0 && canvas.height > 0) ? canvas : video;
	const double sx = (double)video.width / (double)from.width;
	const double sy = (double)video.height / (double)from.height;

	for (size_t i = 0; i < images->count; ++i)
	{
		const df_subtitle_image* image = (const df_subtitle_image*)df_array_at(images, i);
		df_image* surface = df_subtitle_image_surface(image);
		if (surface != NULL)
		{
			df_subtitle_bitmap* bmp = (df_subtitle_bitmap*)df_array_push(out_bitmaps);
			if (bmp != NULL)
			{
				bmp->surface = surface;
				bmp->bounds.x = (double)image->rect.left * sx;
				bmp->bounds.y = (double)image->rect.top * sy;
				bmp->bounds.width = (double)(image->rect.right - image->rect.left) * sx;
				bmp->bounds.height = (double)(image->rect.bottom - image->rect.top) * sy;
			}
			else
			{
				df_image_release(surface);
			}
		}
	}
}

/* ---- Event Store --------------------------------------------------------------------------------------------- */

void df_subtitle_events_init(df_subtitle_events* se)
{
	LD_CHECK(se != NULL);
	memset(se, 0, sizeof(*se));
	df_array_init(&se->events, sizeof(df_subtitle_event));
	df_subtitle_script_init(&se->script);
	se->next_id = 1u;
}

void df_subtitle_events_free(df_subtitle_events* se)
{
	if (se == NULL)
	{
		return;
	}
	for (size_t i = 0; i < se->events.count; ++i)
	{
		df_subtitle_event* e = (df_subtitle_event*)df_array_at(&se->events, i);
		df_subtitle_event_free(e);
	}
	df_array_free(&se->events);
	df_subtitle_script_free(&se->script);
}

void df_subtitle_events_reset(df_subtitle_events* se, const df_subtitle_script* script, ld_size video)
{
	LD_CHECK(se != NULL);
	sys_mutex_lock_exclusive(&se->mutex);
	for (size_t i = 0; i < se->events.count; ++i)
	{
		df_subtitle_event* e = (df_subtitle_event*)df_array_at(&se->events, i);
		df_subtitle_event_free(e);
	}
	df_array_clear(&se->events);
	if (script != NULL)
	{
		(void)df_subtitle_script_copy(&se->script, script);
	}
	else
	{
		df_subtitle_script_free(&se->script);
		df_subtitle_script_init(&se->script);
	}
	se->video = video;
	sys_mutex_unlock_exclusive(&se->mutex);
}

static bool same_subtitle_text_plain(const df_subtitle_text* a, const df_subtitle_text* b)
{
	if (a->runs.count != b->runs.count)
	{
		return false;
	}
	char buf_a[1024];
	char buf_b[1024];
	const dd_string pa = df_subtitle_text_plain(a, dd_slice_of((uint8_t*)buf_a, sizeof(buf_a)));
	const dd_string pb = df_subtitle_text_plain(b, dd_slice_of((uint8_t*)buf_b, sizeof(buf_b)));
	return dd_string_eq(pa, pb);
}

void df_subtitle_events_add(df_subtitle_events* se, df_subtitle_event* e)
{
	LD_CHECK(se != NULL);
	LD_CHECK(e != NULL);

	sys_mutex_lock_exclusive(&se->mutex);
	e->id = se->next_id++;

	for (size_t i = 0; i < se->events.count; ++i)
	{
		const df_subtitle_event* existing = (const df_subtitle_event*)df_array_at(&se->events, i);
		if (existing->gen == e->gen && fabs(existing->start - e->start) < 1e-6 && existing->has_text == e->has_text &&
		    (!e->has_text || same_subtitle_text_plain(&existing->text, &e->text)) &&
		    existing->images.count == e->images.count)
		{
			df_subtitle_event_free(e);
			sys_mutex_unlock_exclusive(&se->mutex);
			return;
		}
	}

	if (e->images.count > 0)
	{
		for (size_t i = 0; i < se->events.count; ++i)
		{
			df_subtitle_event* existing = (df_subtitle_event*)df_array_at(&se->events, i);
			if (existing->images.count == 0)
			{
				continue;
			}
			if (existing->start < e->start && existing->end > e->start)
			{
				existing->end = e->start;
			}
			else if (existing->start > e->start && existing->start < e->end)
			{
				e->end = existing->start;
			}
		}
	}

	size_t lo = 0;
	size_t hi = se->events.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		const df_subtitle_event* cur = (const df_subtitle_event*)df_array_at(&se->events, mid);
		if (cur->start <= e->start)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}

	df_subtitle_event* slot = (df_subtitle_event*)df_array_insert(&se->events, lo);
	if (slot != NULL)
	{
		*slot = *e;
		memset(e, 0, sizeof(*e));
	}
	else
	{
		df_subtitle_event_free(e);
	}
	sys_mutex_unlock_exclusive(&se->mutex);
}

static int32_t cmp_event_start(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_subtitle_event* ea = (const df_subtitle_event*)a;
	const df_subtitle_event* eb = (const df_subtitle_event*)b;
	if (ea->start < eb->start)
	{
		return -1;
	}
	if (ea->start > eb->start)
	{
		return 1;
	}
	return 0;
}

void df_subtitle_events_add_all(df_subtitle_events* se, df_array* events)
{
	LD_CHECK(se != NULL);
	LD_CHECK(events != NULL);

	sys_mutex_lock_exclusive(&se->mutex);
	for (size_t i = 0; i < events->count; ++i)
	{
		df_subtitle_event* e = (df_subtitle_event*)df_array_at(events, i);
		e->id = se->next_id++;
		df_subtitle_event* dst = (df_subtitle_event*)df_array_push(&se->events);
		if (dst != NULL)
		{
			*dst = *e;
		}
		else
		{
			df_subtitle_event_free(e);
		}
	}
	df_array_clear(events);
	(void)df_array_sort(&se->events, cmp_event_start, NULL);
	sys_mutex_unlock_exclusive(&se->mutex);
}

void df_subtitle_events_drop_older_than(df_subtitle_events* se, int32_t gen)
{
	LD_CHECK(se != NULL);
	sys_mutex_lock_exclusive(&se->mutex);
	size_t i = 0;
	while (i < se->events.count)
	{
		df_subtitle_event* e = (df_subtitle_event*)df_array_at(&se->events, i);
		if (e->gen != 0 && e->gen < gen)
		{
			df_subtitle_event_free(e);
			df_array_remove(&se->events, i);
		}
		else
		{
			++i;
		}
	}
	sys_mutex_unlock_exclusive(&se->mutex);
}

void df_subtitle_events_set_layout(df_subtitle_events* se, ld_size video)
{
	LD_CHECK(se != NULL);
	sys_mutex_lock_exclusive(&se->mutex);
	if (se->video.width == video.width && se->video.height == video.height)
	{
		sys_mutex_unlock_exclusive(&se->mutex);
		return;
	}
	se->video = video;
	for (size_t i = 0; i < se->events.count; ++i)
	{
		df_subtitle_event* e = (df_subtitle_event*)df_array_at(&se->events, i);
		clear_event_bitmaps(e);
	}
	sys_mutex_unlock_exclusive(&se->mutex);
}

ld_size df_subtitle_events_layout(df_subtitle_events* se)
{
	LD_CHECK(se != NULL);
	sys_mutex_lock_shared(&se->mutex);
	const ld_size v = se->video;
	sys_mutex_unlock_shared(&se->mutex);
	return v;
}

void df_subtitle_events_end_open(df_subtitle_events* se, double t)
{
	LD_CHECK(se != NULL);
	sys_mutex_lock_exclusive(&se->mutex);
	for (size_t i = 0; i < se->events.count; ++i)
	{
		df_subtitle_event* e = (df_subtitle_event*)df_array_at(&se->events, i);
		if (e->images.count > 0 && e->start < t && e->end > t)
		{
			e->end = t;
		}
	}
	sys_mutex_unlock_exclusive(&se->mutex);
}

void df_subtitle_events_prepare(df_subtitle_events* se, double pos)
{
	LD_CHECK(se != NULL);
	const double ahead = 8.0;
	const double behind = 2.0;

	typedef struct prep_work
	{
		uint64_t id;
		bool has_text;
		df_subtitle_text text;
		df_array images;
		ld_size canvas;
		df_array bitmaps;
	} prep_work;

	df_array todo;
	df_array_init(&todo, sizeof(prep_work));
	df_subtitle_script script;
	df_subtitle_script_init(&script);
	ld_size video;
	memset(&video, 0, sizeof(video));

	sys_mutex_lock_exclusive(&se->mutex);
	(void)df_subtitle_script_copy(&script, &se->script);
	video = se->video;

	size_t i = 0;
	while (i < se->events.count)
	{
		df_subtitle_event* e = (df_subtitle_event*)df_array_at(&se->events, i);
		const bool near = e->start <= pos + ahead && e->end >= pos - behind;

		if (!near)
		{
			clear_event_bitmaps(e);
		}
		else if (e->bitmaps.count == 0)
		{
			prep_work* w = (prep_work*)df_array_push(&todo);
			if (w != NULL)
			{
				w->id = e->id;
				w->has_text = e->has_text;
				df_subtitle_text_init(&w->text);
				if (e->has_text)
				{
					(void)df_subtitle_text_copy(&w->text, &e->text);
				}
				df_array_init(&w->images, sizeof(df_subtitle_image));
				for (size_t j = 0; j < e->images.count; ++j)
				{
					df_subtitle_image* dst_img = (df_subtitle_image*)df_array_push(&w->images);
					if (dst_img != NULL)
					{
						df_subtitle_image_init(dst_img);
						(void)df_subtitle_image_copy(dst_img, (const df_subtitle_image*)df_array_at(&e->images, j));
					}
				}
				w->canvas = e->canvas;
				df_array_init(&w->bitmaps, sizeof(df_subtitle_bitmap));
			}
		}

		if (e->gen != 0 && e->end < pos - 60.0)
		{
			df_subtitle_event_free(e);
			df_array_remove(&se->events, i);
		}
		else
		{
			++i;
		}
	}
	sys_mutex_unlock_exclusive(&se->mutex);

	if (todo.count > 0)
	{
		for (size_t k = 0; k < todo.count; ++k)
		{
			prep_work* w = (prep_work*)df_array_at(&todo, k);
			if (w->has_text)
			{
				df_render_subtitle_text(&w->text, &script, video, &w->bitmaps);
			}
			else
			{
				df_render_subtitle_images(&w->images, w->canvas, video, &w->bitmaps);
			}
		}

		sys_mutex_lock_exclusive(&se->mutex);
		if (se->video.width == video.width && se->video.height == video.height)
		{
			for (size_t k = 0; k < todo.count; ++k)
			{
				prep_work* w = (prep_work*)df_array_at(&todo, k);
				for (size_t ei = 0; ei < se->events.count; ++ei)
				{
					df_subtitle_event* e = (df_subtitle_event*)df_array_at(&se->events, ei);
					if (e->id == w->id && e->bitmaps.count == 0)
					{
						df_array_free(&e->bitmaps);
						e->bitmaps = w->bitmaps;
						df_array_init(&w->bitmaps, sizeof(df_subtitle_bitmap));
						break;
					}
				}
			}
		}
		sys_mutex_unlock_exclusive(&se->mutex);
	}

	for (size_t k = 0; k < todo.count; ++k)
	{
		prep_work* w = (prep_work*)df_array_at(&todo, k);
		df_subtitle_text_free(&w->text);
		for (size_t j = 0; j < w->images.count; ++j)
		{
			df_subtitle_image_free((df_subtitle_image*)df_array_at(&w->images, j));
		}
		df_array_free(&w->images);
		for (size_t j = 0; j < w->bitmaps.count; ++j)
		{
			df_subtitle_bitmap_free((df_subtitle_bitmap*)df_array_at(&w->bitmaps, j));
		}
		df_array_free(&w->bitmaps);
	}
	df_array_free(&todo);
	df_subtitle_script_free(&script);
}

void df_subtitle_events_at(df_subtitle_events* se, double pos, int32_t gen, bool forced_only, df_array* out_shown)
{
	LD_CHECK(se != NULL);
	LD_CHECK(out_shown != NULL);
	df_array_clear(out_shown);

	sys_mutex_lock_shared(&se->mutex);
	for (size_t i = 0; i < se->events.count; ++i)
	{
		const df_subtitle_event* e = (const df_subtitle_event*)df_array_at(&se->events, i);
		if (e->start > pos)
		{
			break;
		}
		if (pos >= e->end || e->bitmaps.count == 0)
		{
			continue;
		}
		if (e->gen != 0 && e->gen != gen)
		{
			continue;
		}
		if (forced_only && !e->forced)
		{
			continue;
		}

		df_subtitle_event* shown = (df_subtitle_event*)df_array_push(out_shown);
		if (shown != NULL)
		{
			df_subtitle_event_init(shown);
			shown->start = e->start;
			shown->end = e->end;
			shown->id = e->id;
			shown->forced = e->forced;
			for (size_t bi = 0; bi < e->bitmaps.count; ++bi)
			{
				const df_subtitle_bitmap* src_b = (const df_subtitle_bitmap*)df_array_at(&e->bitmaps, bi);
				df_subtitle_bitmap* dst_b = (df_subtitle_bitmap*)df_array_push(&shown->bitmaps);
				if (dst_b != NULL)
				{
					dst_b->surface = df_image_retain(src_b->surface);
					dst_b->bounds = src_b->bounds;
				}
			}
		}
	}
	sys_mutex_unlock_shared(&se->mutex);
}

static uint64_t combine_shown_key(uint64_t key, uint64_t id)
{
	return (key * UINT64_C(0x100000001B3)) ^ id;
}

uint64_t df_subtitle_events_shown_key(df_subtitle_events* se, double pos, int32_t gen, bool forced_only)
{
	LD_CHECK(se != NULL);
	uint64_t key = 0;
	sys_mutex_lock_shared(&se->mutex);
	for (size_t i = 0; i < se->events.count; ++i)
	{
		const df_subtitle_event* e = (const df_subtitle_event*)df_array_at(&se->events, i);
		if (e->start > pos)
		{
			break;
		}
		if (pos >= e->end || e->bitmaps.count == 0)
		{
			continue;
		}
		if (e->gen != 0 && e->gen != gen)
		{
			continue;
		}
		if (forced_only && !e->forced)
		{
			continue;
		}
		key = combine_shown_key(key, e->id);
	}
	sys_mutex_unlock_shared(&se->mutex);
	return key;
}

uint64_t df_subtitle_shown_key(const df_array* shown)
{
	uint64_t key = 0;
	if (shown != NULL)
	{
		for (size_t i = 0; i < shown->count; ++i)
		{
			const df_subtitle_event* e = (const df_subtitle_event*)df_array_at(shown, i);
			key = combine_shown_key(key, e->id);
		}
	}
	return key;
}

static draw_color ass_color_to_draw(uint32_t c)
{
	const uint8_t r = (uint8_t)(c & 0xffu);
	const uint8_t g = (uint8_t)((c >> 8) & 0xffu);
	const uint8_t b = (uint8_t)((c >> 16) & 0xffu);
	const uint8_t a = (uint8_t)((c >> 24) & 0xffu);
	return draw_color_rgba8(r, g, b, a);
}

df_image* df_render_styled_text(const df_styled_text_spec* spec)
{
	if (spec == NULL || spec->runs == NULL || spec->run_count == 0 || spec->font_px <= 0.0f)
	{
		return NULL;
	}

	size_t total_len = 0;
	for (size_t i = 0; i < spec->run_count; ++i)
	{
		if (!dd_add_size(total_len, spec->runs[i].text.len, &total_len))
		{
			return NULL;
		}
	}
	if (total_len == 0)
	{
		return NULL;
	}

	const dd_allocator* alloc = df_alloc();
	draw_text_host host = {0};
	if (pf_native_text_host(&host) != DD_OK)
	{
		return NULL;
	}

	draw_text_cache* tc = NULL;
	const draw_text_cache_config tc_cfg = {.fonts = 16,
	                                       .entries = 64,
	                                       .arena_bytes = 64 * 1024,
	                                       .scratch_glyphs = 16384,
	                                       .scratch_lines = 1024};
	if (draw_text_cache_create(&host, &tc_cfg, alloc, &tc) != DD_OK)
	{
		pf_native_text_host_free(&host);
		return NULL;
	}

	draw_atlas* atlas = NULL;
	const draw_atlas_config atlas_cfg = {.initial_side = 512,
	                                     .max_side = 1024,
	                                     .colour_max_side = 0,
	                                     .max_glyph_side = 512,
	                                     .entries = 1024};
	if (draw_atlas_create(&host, &atlas_cfg, alloc, &atlas) != DD_OK)
	{
		draw_text_cache_destroy(tc, alloc);
		pf_native_text_host_free(&host);
		return NULL;
	}

	dd_arena scratch = {0};
	dd_arena_init_growable(&scratch, alloc, 128 * 1024);

	df_image* surface = NULL;
	uint8_t* text_buf = (uint8_t*)dd_arena_alloc(&scratch, total_len, 1);
	draw_text_run* text_runs = (draw_text_run*)dd_arena_alloc(&scratch, spec->run_count * sizeof(draw_text_run),
	                                                          _Alignof(draw_text_run));
	draw_text_highlight* highlights = (draw_text_highlight*)
		dd_arena_alloc(&scratch, spec->run_count * sizeof(draw_text_highlight), _Alignof(draw_text_highlight));

	if (text_buf != NULL && text_runs != NULL && highlights != NULL)
	{
		size_t pos = 0;
		bool fonts_ok = true;
		const dd_string family = spec->font_family.len > 0 ? spec->font_family : df_cs("Arial");

		for (size_t i = 0; i < spec->run_count; ++i)
		{
			const df_subtitle_run* r = &spec->runs[i];
			if (r->text.len > 0)
			{
				memcpy(text_buf + pos, r->text.p, r->text.len);
			}
			draw_font font = 0;
			const draw_font_desc desc = {
				.family = family,
				.size = spec->font_px,
				.weight = r->bold ? 700 : 400,
				.italic = r->italic,
			};
			if (draw_font_make(tc, &desc, &font) != DD_OK)
			{
				fonts_ok = false;
				break;
			}
			text_runs[i].begin = (uint32_t)pos;
			text_runs[i].end = (uint32_t)(pos + r->text.len);
			text_runs[i].font = font;

			highlights[i].offset = (uint32_t)pos;
			highlights[i].length = (uint32_t)r->text.len;
			highlights[i].colour = ass_color_to_draw(r->color);
			pos += r->text.len;
		}

		if (fonts_ok)
		{
			const draw_text_style style = (spec->alignment == 1) ? DRAW_TEXT_MULTILINE_CENTRE : DRAW_TEXT_MULTILINE;

			const int32_t wrap_w = spec->wrap_width > 0 ? spec->wrap_width : INT32_MAX;
			const draw_text_layout* layout = NULL;
			const draw_text_run_view run_view = {text_runs, spec->run_count};
			if (draw_text_layout_build_runs(tc, &scratch, run_view, style, dd_string_make(text_buf, pos), wrap_w, 0,
			                                &layout) == DD_OK &&
			    layout != NULL && layout->extent.width > 0 && layout->extent.height > 0)
			{
				const int32_t pad = spec->outline_px > 0.0f ? (int32_t)ceilf(spec->outline_px) : 0;
				// Centred glyphs are positioned in the wrapping box, not in the cropped bitmap.
				const int32_t origin_x = style == DRAW_TEXT_MULTILINE_CENTRE && wrap_w != INT32_MAX
				                             ? pad - (wrap_w - layout->extent.width) / 2
				                             : pad;
				const int32_t img_w = layout->extent.width + pad * 2;
				const int32_t img_h = layout->extent.height + pad * 2;
				surface = df_image_create(DD_PIXEL_BGRA8, img_w, img_h);
				if (surface != NULL)
				{
					draw_list list = {0};
					draw_recorder rec = draw_list_begin(&list, &scratch);
					draw_list_clear(&rec, (ld_rect){0, 0, img_w, img_h}, draw_color_rgba8(0, 0, 0, 0));

					if (pad > 0)
					{
						const draw_color outline = ass_color_to_draw(spec->outline_color);
						const draw_highlight_view no_hl = {NULL, 0};
						static const int32_t dx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
						static const int32_t dy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
						for (int32_t k = 0; k < 8; ++k)
						{
							draw_list_text(&rec, layout, (ld_point){origin_x + dx[k] * pad, pad + dy[k] * pad}, outline,
							               no_hl);
						}
					}

					const draw_highlight_view hl_view = {highlights, spec->run_count};
					draw_list_text(&rec, layout, (ld_point){origin_x, pad}, ass_color_to_draw(spec->runs[0].color),
					               hl_view);
					draw_list_end(&rec);

					draw_atlas_frame_begin(atlas);
					const draw_frame df = {
						.target = surface->pixels,
						.damage = {0, 0, img_w, img_h},
						.list = &list,
						.atlas = atlas,
					};
					if (draw_raster(&df, &scratch, NULL) != DD_OK)
					{
						df_image_release(surface);
						surface = NULL;
					}
				}
			}
		}
	}

	dd_arena_free(&scratch);
	draw_atlas_destroy(atlas, alloc);
	draw_text_cache_destroy(tc, alloc);
	pf_native_text_host_free(&host);
	return surface;
}

void df_end_replaced_pictures(df_array* events)
{
	LD_CHECK(events != NULL);
	(void)df_array_sort(events, cmp_event_start, NULL);

	df_subtitle_event* on_show = NULL;
	for (size_t i = 0; i < events->count; ++i)
	{
		df_subtitle_event* e = (df_subtitle_event*)df_array_at(events, i);
		if (e->has_text)
		{
			continue;
		}
		if (on_show != NULL && on_show->end > e->start)
		{
			on_show->end = e->start;
		}
		on_show = e->images.count == 0 ? NULL : e;
	}

	size_t i = 0;
	while (i < events->count)
	{
		df_subtitle_event* e = (df_subtitle_event*)df_array_at(events, i);
		if (!e->has_text && e->images.count == 0)
		{
			df_subtitle_event_free(e);
			df_array_remove(events, i);
		}
		else
		{
			++i;
		}
	}
}

size_t df_subtitle_events_size(df_subtitle_events* se)
{
	LD_CHECK(se != NULL);
	sys_mutex_lock_shared(&se->mutex);
	const size_t n = se->events.count;
	sys_mutex_unlock_shared(&se->mutex);
	return n;
}

/* ---- Languages & Sidecars ------------------------------------------------------------------------------------ */

typedef struct language_names
{
	const char* iso1;
	const char* iso2b;
	const char* iso2t;
	const char* name;
} language_names;

static const language_names g_languages[] = {
	{"en", "eng", "eng", "english"},    {"de", "ger", "deu", "german"},     {"fr", "fre", "fra", "french"},
	{"es", "spa", "spa", "spanish"},    {"it", "ita", "ita", "italian"},    {"pt", "por", "por", "portuguese"},
	{"nl", "dut", "nld", "dutch"},      {"sv", "swe", "swe", "swedish"},    {"da", "dan", "dan", "danish"},
	{"no", "nor", "nor", "norwegian"},  {"nb", "nob", "nob", "bokmal"},     {"fi", "fin", "fin", "finnish"},
	{"pl", "pol", "pol", "polish"},     {"cs", "cze", "ces", "czech"},      {"sk", "slo", "slk", "slovak"},
	{"ru", "rus", "rus", "russian"},    {"uk", "ukr", "ukr", "ukrainian"},  {"hu", "hun", "hun", "hungarian"},
	{"tr", "tur", "tur", "turkish"},    {"el", "gre", "ell", "greek"},      {"he", "heb", "heb", "hebrew"},
	{"ar", "ara", "ara", "arabic"},     {"hi", "hin", "hin", "hindi"},      {"ja", "jpn", "jpn", "japanese"},
	{"ko", "kor", "kor", "korean"},     {"zh", "chi", "zho", "chinese"},    {"th", "tha", "tha", "thai"},
	{"vi", "vie", "vie", "vietnamese"}, {"id", "ind", "ind", "indonesian"}, {"ms", "may", "msa", "malay"},
	{"ro", "rum", "ron", "romanian"},   {"bg", "bul", "bul", "bulgarian"},  {"hr", "hrv", "hrv", "croatian"},
	{"sr", "srp", "srp", "serbian"},    {"sl", "slv", "slv", "slovenian"},  {"et", "est", "est", "estonian"},
	{"lv", "lav", "lav", "latvian"},    {"lt", "lit", "lit", "lithuanian"}, {"is", "ice", "isl", "icelandic"},
	{"ca", "cat", "cat", "catalan"},    {"eu", "baq", "eus", "basque"},     {"gl", "glg", "glg", "galician"},
	{"fa", "per", "fas", "persian"},    {"bn", "ben", "ben", "bengali"},    {"ta", "tam", "tam", "tamil"},
};

static dd_string primary_subtag(dd_string s)
{
	s = txt_str_trim(s);
	for (size_t i = 0; i < s.len; ++i)
	{
		if (s.p[i] == '-' || s.p[i] == '_')
		{
			return dd_string_make((const uint8_t*)s.p, i);
		}
	}
	return s;
}

static const language_names* find_language(dd_string s)
{
	const dd_string code = primary_subtag(s);
	if (code.len == 0)
	{
		return NULL;
	}
	const size_t count = sizeof(g_languages) / sizeof(g_languages[0]);
	for (size_t i = 0; i < count; ++i)
	{
		const language_names* l = &g_languages[i];
		if (df_text_ieq(code, df_cs(l->iso1)) || df_text_ieq(code, df_cs(l->iso2b)) ||
		    df_text_ieq(code, df_cs(l->iso2t)) || df_text_ieq(code, df_cs(l->name)))
		{
			return l;
		}
	}
	return NULL;
}

bool df_same_language(dd_string a, dd_string b)
{
	const language_names* la = find_language(a);
	const language_names* lb = find_language(b);
	if (la != NULL && lb != NULL)
	{
		return la == lb;
	}
	const dd_string pa = primary_subtag(a);
	return pa.len > 0 && df_text_ieq(pa, primary_subtag(b));
}

bool df_is_language_word(dd_string word)
{
	return find_language(word) != NULL;
}

static dd_string strip_ext(dd_string name)
{
	const dd_string ext = sys_path_extension(name);
	return dd_string_make((const uint8_t*)name.p, name.len - ext.len);
}

df_sidecar_subtitle_name df_read_sidecar_subtitle_name(dd_string sidecar_name, dd_string video_name)
{
	df_sidecar_subtitle_name result;
	memset(&result, 0, sizeof(result));

	const dd_string stem = strip_ext(sidecar_name);
	const dd_string video_stem = strip_ext(video_name);
	if (stem.len < video_stem.len || !df_text_ieq(dd_string_make((const uint8_t*)stem.p, video_stem.len), video_stem))
	{
		return result;
	}

	const dd_string rest = dd_string_make((const uint8_t*)(stem.p + video_stem.len), stem.len - video_stem.len);
	size_t pos = 0;
	while (pos < rest.len)
	{
		while (pos < rest.len && (rest.p[pos] == '.' || rest.p[pos] == ' ' || rest.p[pos] == '_'))
		{
			++pos;
		}
		if (pos >= rest.len)
		{
			break;
		}
		size_t end = pos;
		while (end < rest.len && rest.p[end] != '.' && rest.p[end] != ' ' && rest.p[end] != '_')
		{
			++end;
		}
		const dd_string word = dd_string_make((const uint8_t*)(rest.p + pos), end - pos);
		if (df_text_ieq(word, df_cs("forced")))
		{
			result.forced = true;
		}
		else if (result.language.len == 0 && find_language(word) != NULL)
		{
			result.language = word;
		}
		pos = end;
	}

	return result;
}

static bool pick_offer(const df_array* offers, dd_string language, bool forced, df_subtitle_choice* out)
{
	for (size_t i = 0; i < offers->count; ++i)
	{
		const df_subtitle_offer* o = (const df_subtitle_offer*)df_array_at(offers, i);
		if (o->forced == forced && df_same_language(o->language, language))
		{
			*out = o->choice;
			return true;
		}
	}
	return false;
}

df_subtitle_choice df_choose_subtitles(const df_array* offers, df_subtitle_mode mode, dd_string preferred_language,
                                       dd_string audio_language)
{
	if (offers == NULL)
	{
		return df_subtitle_choice_none();
	}

	const bool speech_is_foreign = audio_language.len > 0 && !df_text_ieq(audio_language, df_cs("und")) &&
	                               !df_same_language(audio_language, preferred_language);
	const bool wanted = (mode == DF_SUBTITLE_MODE_ALWAYS) || (mode == DF_SUBTITLE_MODE_FOREIGN && speech_is_foreign);

	df_subtitle_choice picked;
	if (wanted)
	{
		if (pick_offer(offers, preferred_language, false, &picked))
		{
			return picked;
		}
		if (offers->count == 1u)
		{
			const df_subtitle_offer* first = (const df_subtitle_offer*)df_array_at(offers, 0);
			if (first->language.len == 0 && !first->forced)
			{
				return first->choice;
			}
		}
	}

	if (pick_offer(offers, preferred_language, true, &picked))
	{
		return picked;
	}

	return df_subtitle_choice_none();
}

void df_sidecar_subtitle_offers(dd_string video_path, dd_string sidecars, df_array* out_offers)
{
	LD_CHECK(out_offers != NULL);
	if (sidecars.len == 0)
	{
		return;
	}

	const dd_string video_name = sys_path_file_name(video_path);
	const dd_string video_folder = sys_path_folder(video_path);

	dd_string stack[128];
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	dd_view_string parts;
	const dd_status st = df_text_split_grow(sidecars, true, NULL, (dd_slice_string){stack, 128}, &scratch, &parts);
	if (st != DD_OK)
	{
		dd_arena_free(&scratch);
		df_log_once(df_cs("subtitle sidecars"), dd_status_name(st));
		return;
	}
	const size_t count = parts.len < 128u ? parts.len : 128u;

	for (size_t i = 0; i < count; ++i)
	{
		const dd_string name = parts.p[i];
		const dd_string ext = sys_path_extension(name);
		if (!df_is_subtitle_extension(ext))
		{
			continue;
		}

		if (df_text_ieq(ext, df_cs(".sub")))
		{
			char idx_buf[DF_NAME_CAP];
			const dd_string stem = dd_string_make((const uint8_t*)name.p, name.len - ext.len);
			dd_string idx_name = df_text_copy(dd_slice_of((uint8_t*)idx_buf, sizeof(idx_buf)), stem);
			idx_name = df_text_append(dd_slice_of((uint8_t*)idx_buf, sizeof(idx_buf)), df_cs(".idx"));

			bool has_idx = false;
			for (size_t j = 0; j < count; ++j)
			{
				if (df_text_ieq(parts.p[j], idx_name))
				{
					has_idx = true;
					break;
				}
			}
			if (has_idx)
			{
				continue;
			}
		}

		const df_sidecar_subtitle_name read = df_read_sidecar_subtitle_name(name, video_name);
		char path_buf[DF_PATH_CAP];
		dd_string full_path = df_path_combine(video_folder, name, dd_slice_of((uint8_t*)path_buf, sizeof(path_buf)));
		if (full_path.len == 0)
		{
			full_path = name;
		}

		df_subtitle_offer* offer = (df_subtitle_offer*)df_array_push(out_offers);
		if (offer != NULL)
		{
			memset(offer, 0, sizeof(*offer));
			offer->choice.stream = -1;
			offer->choice.sidecar = df_intern(full_path);
			offer->language = df_intern(read.language);
			offer->forced = read.forced;
			offer->title = df_intern(name);
		}
	}
	dd_arena_free(&scratch);
}
