// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Search query tokenizer implementation.

#include "model_tokenizer.h"

#include "app_text.h"
#include "model_property.h"

typedef enum tok_parse_state
{
	TOK_SCANNING,
	TOK_TEXT,
	TOK_QUOTED_TEXT
} tok_parse_state;

typedef struct tok_text_span
{
	size_t start;
	size_t len;
	bool has_escaped_quote;
	uint8_t quote_char;
} tok_text_span;

typedef struct tok_sink
{
	df_array* arr;
	df_search_part* fixed;
	size_t cap;
	size_t count;
	bool overflow;
} tok_sink;

static bool is_ascii_digit(const uint8_t c)
{
	return c >= '0' && c <= '9';
}

static bool is_ascii_space(const uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static bool is_ascii_alpha(const uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_num_str(const dd_string s)
{
	if (s.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < s.len; ++i)
	{
		if (!is_ascii_digit(s.p[i]))
		{
			return false;
		}
	}
	return true;
}

static bool is_path_str(const dd_string s)
{
	if (s.len >= 2 && is_ascii_alpha(s.p[0]) && s.p[1] == ':')
	{
		return true;
	}
	if (s.len >= 2 && s.p[0] == '\\' && s.p[1] == '\\')
	{
		return true;
	}
	if (s.len >= 1 && s.p[0] == '/')
	{
		return true;
	}
	return false;
}

static dd_string span_view(const dd_string text, const tok_text_span* span)
{
	if (span->len == 0)
	{
		return df_string_empty();
	}
	return dd_string_make(text.p + span->start, span->len);
}

static dd_status span_materialize(const dd_string text, const tok_text_span* span, dd_arena* scratch, dd_string* out)
{
	const dd_string raw = span_view(text, span);
	if (!span->has_escaped_quote || scratch == NULL)
	{
		*out = raw;
		return DD_OK;
	}

	uint8_t* const dst = dd_arena_alloc_uninit(scratch, raw.len, 1);
	if (dst == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t out_len = 0;
	for (size_t i = 0; i < raw.len; ++i)
	{
		dst[out_len++] = raw.p[i];
		if (raw.p[i] == span->quote_char && i + 1 < raw.len && raw.p[i + 1] == span->quote_char)
		{
			++i;
		}
	}
	*out = dd_string_make(dst, out_len);
	return DD_OK;
}

static const df_search_part* sink_last(const tok_sink* sink)
{
	if (sink->arr != NULL)
	{
		return (const df_search_part*)df_array_last(sink->arr);
	}
	if (sink->count > 0 && sink->count <= sink->cap)
	{
		return &sink->fixed[sink->count - 1];
	}
	return NULL;
}

static dd_status sink_push(tok_sink* sink, const df_search_part* part)
{
	if (sink->arr != NULL)
	{
		df_search_part* const slot = df_array_push(sink->arr);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = *part;
		++sink->count;
		return DD_OK;
	}
	++sink->count;
	if (sink->count > sink->cap)
	{
		sink->overflow = true;
		return DD_OK;
	}
	sink->fixed[sink->count - 1] = *part;
	return DD_OK;
}

static bool is_coordinate_component(const df_search_part* part)
{
	if (part == NULL)
	{
		return false;
	}
	const df_location_scope* const scope = df_find_location_scope(part->scope);
	if (scope == NULL || !scope->takes_centre)
	{
		return false;
	}

	const dd_string s = part->term;
	size_t i = 0;
	size_t digits = 0;
	size_t points = 0;

	if (i < s.len && (s.p[i] == '-' || s.p[i] == '+'))
	{
		++i;
	}
	for (; i < s.len; ++i)
	{
		if (is_ascii_digit(s.p[i]))
		{
			++digits;
		}
		else if (s.p[i] != '.' || ++points > 1)
		{
			return false;
		}
	}
	return digits > 0;
}

static dd_status append_current_term(const dd_string text, df_search_part* current_term, tok_text_span* current_text,
                                     bool* pending_comma, tok_sink* sink, dd_arena* scratch, const bool finish)
{
	if (current_text->len > 0)
	{
		dd_string mat = df_string_empty();
		const dd_status st = span_materialize(text, current_text, scratch, &mat);
		if (st != DD_OK)
		{
			return st;
		}

		if (current_term->scope.len == 0 && !current_term->literal && !current_term->confirmed_person)
		{
			if (df_text_ieq(mat, df_cs("or")) || df_text_ieq(mat, df_tt(DF_T_QUERY_OR)))
			{
				current_term->modifier.logical_op = DF_SEARCH_BOOL_OR;
				current_text->len = 0;
				current_text->has_escaped_quote = false;
				return DD_OK;
			}
			if (df_text_ieq(mat, df_cs("and")) || df_text_ieq(mat, df_tt(DF_T_QUERY_AND)))
			{
				current_term->modifier.logical_op = DF_SEARCH_BOOL_AND;
				current_text->len = 0;
				current_text->has_escaped_quote = false;
				return DD_OK;
			}
		}

		current_term->term = mat;
		current_text->len = 0;
		current_text->has_escaped_quote = false;
	}

	if (current_term->term.len > 0 || (finish && current_term->scope.len > 0))
	{
		current_term->after_comma = *pending_comma;
		*pending_comma = false;
		const dd_status st = sink_push(sink, current_term);
		df_search_part_clear(current_term);
		return st;
	}

	return DD_OK;
}

static dd_status tokenize_impl(const dd_string text, tok_sink* sink, dd_arena* scratch)
{
	df_search_part current_term;
	df_search_part_clear(&current_term);
	tok_text_span current_text = {0};
	bool pending_comma = false;
	tok_parse_state st = TOK_SCANNING;
	uint8_t quote_char = '"';

	for (size_t pos = 0; pos < text.len; ++pos)
	{
		const uint8_t c = text.p[pos];

		if (c == '!' && current_text.len > 0 &&
		    (st == TOK_TEXT || (st == TOK_SCANNING && pos > 0 && text.p[pos - 1] == quote_char)) &&
		    (pos + 1 == text.len || is_ascii_space(text.p[pos + 1]) ||
		     df_tokenizer_is_delimiter_char(text.p[pos + 1])) &&
		    (current_term.scope.len == 0 ||
		     df_prop_from_prefix(current_term.scope) == df_prop_key_of(DF_PROP_PERSON)) &&
		    !is_path_str(span_view(text, &current_text)))
		{
			current_term.confirmed_person = true;
			st = TOK_SCANNING;
			continue;
		}

		if (st == TOK_TEXT)
		{
			if (c == ':' && (is_num_str(span_view(text, &current_text)) || current_text.len == 1))
			{
				++current_text.len;
			}
			else if (df_tokenizer_is_delimiter_char(c))
			{
				st = TOK_SCANNING;
			}
			else if (current_text.len == 0 && is_ascii_space(c))
			{
				/* skip over */
			}
			else if (current_text.len > 0 && is_ascii_space(c))
			{
				st = TOK_SCANNING;
			}
			else if (c == '\'' || c == '"')
			{
				st = TOK_QUOTED_TEXT;
				quote_char = c;
				current_term.literal = true;
				current_text.quote_char = c;
			}
			else
			{
				if (current_text.len == 0)
				{
					current_text.start = pos;
				}
				++current_text.len;
			}
		}
		else if (st == TOK_QUOTED_TEXT)
		{
			if (c == quote_char)
			{
				if (pos + 1 < text.len && text.p[pos + 1] == quote_char)
				{
					if (current_text.len == 0)
					{
						current_text.start = pos;
					}
					current_text.len += 2;
					current_text.has_escaped_quote = true;
					current_text.quote_char = quote_char;
					++pos;
				}
				else
				{
					st = TOK_SCANNING;
				}
			}
			else
			{
				if (current_text.len == 0)
				{
					current_text.start = pos;
				}
				++current_text.len;
			}
			continue;
		}

		if (st == TOK_SCANNING)
		{
			dd_status err = DD_OK;
			if (c == '!')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				current_term.modifier.positive = false;
			}
			else if (c == '-' && (current_term.scope.len == 0 || current_text.len > 0) &&
			         !(pending_comma && current_text.len == 0 && pos + 1 < text.len &&
			           is_ascii_digit(text.p[pos + 1]) && is_coordinate_component(sink_last(sink))))
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				current_term.modifier.positive = false;
			}
			else if (c == '|')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				current_term.modifier.logical_op = DF_SEARCH_BOOL_OR;
			}
			else if (c == '&')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				current_term.modifier.logical_op = DF_SEARCH_BOOL_AND;
			}
			else if (c == '(')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				current_term.modifier.begin_group += 1;
			}
			else if (c == ')')
			{
				current_term.modifier.end_group += 1;
			}
			else if (c == '<')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				current_term.modifier.less_than = true;
			}
			else if (c == '>')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				current_term.modifier.greater_than = true;
			}
			else if (c == '=')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				current_term.modifier.equals = true;
			}
			else if (c == '#')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				current_term.scope = df_cs("tag");
			}
			else if (c == '@')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				current_term.scope = df_cs("@");
			}
			else if (c == ':')
			{
				if (current_term.scope.len == 0)
				{
					if (current_text.len > 0)
					{
						err = span_materialize(text, &current_text, scratch, &current_term.scope);
					}
					current_text.len = 0;
					current_text.has_escaped_quote = false;
				}
				else
				{
					if (current_text.len == 0)
					{
						current_text.start = pos;
					}
					++current_text.len;
					st = TOK_TEXT;
				}
			}
			else if (c == ',')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				pending_comma = true;
			}
			else if (c == '\'' || c == '"')
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				st = TOK_QUOTED_TEXT;
				quote_char = c;
				current_term.literal = true;
				current_text.quote_char = c;
			}
			else if (!is_ascii_space(c))
			{
				err = append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, false);
				st = TOK_TEXT;
				current_text.start = pos;
				current_text.len = 1;
				current_text.has_escaped_quote = false;
			}
			if (err != DD_OK)
			{
				return err;
			}
		}
	}

	return append_current_term(text, &current_term, &current_text, &pending_comma, sink, scratch, true);
}

dd_status df_search_tokenize(const dd_string text, df_array* const out_parts, dd_arena* const scratch)
{
	df_array_clear(out_parts);
	tok_sink sink = {0};
	sink.arr = out_parts;
	return tokenize_impl(text, &sink, scratch);
}

dd_status df_search_tokenize_fixed(const dd_string text, const df_search_part_slice out_parts, size_t* const out_count,
                                   dd_arena* const scratch)
{
	tok_sink sink = {0};
	sink.fixed = out_parts.p;
	sink.cap = out_parts.len;
	const dd_status st = tokenize_impl(text, &sink, scratch);
	*out_count = sink.count;
	if (st != DD_OK)
	{
		return st;
	}
	return sink.overflow ? DD_TOO_SMALL : DD_OK;
}
