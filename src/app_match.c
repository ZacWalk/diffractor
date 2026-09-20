// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Auto-complete matching logic for search. Implements folder, text, and fuzzy matching
// with highlight support for the search box dropdown suggestions, and builds ui_choice rows
// with formatted item counts.

#include "app_match.h"

#include "files.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/text/wildcard.h"
#include "model_property.h"
#include "model_search.h"

static size_t find_last_slash(dd_string text)
{
	size_t i = text.len;
	while (i > 0)
	{
		--i;
		if (txt_str_is_slash(text.p[i]))
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static int32_t cmp_span_offset(void* ctx, const void* a, const void* b)
{
	const txt_fuzzy_span* sa = (const txt_fuzzy_span*)a;
	const txt_fuzzy_span* sb = (const txt_fuzzy_span*)b;
	(void)ctx;
	if (sa->offset < sb->offset)
	{
		return -1;
	}
	if (sa->offset > sb->offset)
	{
		return 1;
	}
	return 0;
}

bool df_find_auto_complete(dd_view_string queries, dd_string text, bool is_path, df_match_highlights* out_match)
{
	txt_fuzzy_span found[DF_MATCH_MAX_SPANS];
	size_t found_count = 0;
	size_t expected_count = 0;

	if (out_match != NULL)
	{
		out_match->count = 0;
	}

	/* Every non-empty part has to be found: the result test below counts one hit per query part, so a part
	   that matches must move on to the next part rather than ending the walk. */
	for (size_t i = 0; i < queries.len; ++i)
	{
		dd_string q = queries.p[i];
		if (q.len == 0)
		{
			continue;
		}
		++expected_count;

		if (q.len == 1)
		{
			size_t match_pos = 0;
			if (is_path)
			{
				size_t last_slash = find_last_slash(text);
				if (last_slash != SIZE_MAX && last_slash < text.len)
				{
					match_pos = last_slash + 1;
					if (match_pos >= text.len)
					{
						match_pos = 0;
					}
				}
			}

			if (match_pos < text.len)
			{
				size_t text_pos = match_pos;
				size_t query_pos = 0;
				uint32_t tc = txt_utf8_pop(text, &text_pos);
				uint32_t qc = txt_utf8_pop(q, &query_pos);

				if (txt_normalize_for_compare(tc) == txt_normalize_for_compare(qc))
				{
					if (found_count < DF_MATCH_MAX_SPANS)
					{
						size_t len = txt_matched_text_byte_length(text, match_pos, q);
						found[found_count].offset = (uint32_t)match_pos;
						found[found_count].length = (uint32_t)len;
					}
					++found_count;
				}
			}
		}
		else
		{
			size_t at = 0;
			if (txt_ifind(text, q, &at))
			{
				if (found_count < DF_MATCH_MAX_SPANS)
				{
					size_t len = txt_matched_text_byte_length(text, at, q);
					found[found_count].offset = (uint32_t)at;
					found[found_count].length = (uint32_t)len;
				}
				++found_count;
			}
		}
	}

	if (expected_count != found_count)
	{
		return false;
	}

	if (out_match != NULL)
	{
		size_t copy_count = found_count < DF_MATCH_MAX_SPANS ? found_count : DF_MATCH_MAX_SPANS;
		/* Renderers walk the string forwards and consume highlights in order; sort by text offset. */
		for (size_t i = 1; i < copy_count; ++i)
		{
			txt_fuzzy_span key = found[i];
			size_t j = i;
			while (j > 0 && cmp_span_offset(NULL, &found[j - 1], &key) > 0)
			{
				found[j] = found[j - 1];
				--j;
			}
			found[j] = key;
		}
		if (copy_count > 0)
		{
			memcpy(out_match->spans, found, copy_count * sizeof(txt_fuzzy_span));
		}
		out_match->count = copy_count;
	}

	return true;
}

bool df_find_fuzzy_auto_complete(const txt_fuzzy_query* query, dd_string label, dd_string description,
                                 uint8_t separator, dd_arena* scratch, int32_t* out_score,
                                 df_match_highlights* out_label_match, df_match_highlights* out_desc_match)
{
	int32_t score = 0;
	txt_fuzzy_item_spans spans = {0};
	txt_fuzzy_item_spans* spans_ptr = NULL;
	dd_status st;

	if (out_score != NULL)
	{
		*out_score = 0;
	}
	if (out_label_match != NULL)
	{
		out_label_match->count = 0;
	}
	if (out_desc_match != NULL)
	{
		out_desc_match->count = 0;
	}
	if (query == NULL)
	{
		return false;
	}

	if (out_label_match != NULL || out_desc_match != NULL)
	{
		if (out_label_match != NULL)
		{
			spans.label.p = out_label_match->spans;
			spans.label.len = DF_MATCH_MAX_SPANS;
		}
		if (out_desc_match != NULL)
		{
			spans.description.p = out_desc_match->spans;
			spans.description.len = DF_MATCH_MAX_SPANS;
		}
		spans_ptr = &spans;
	}

	st = txt_fuzzy_score_item(query, label, description, separator, scratch, &score, spans_ptr);
	if (st == DD_TOO_SMALL && spans_ptr != NULL)
	{
		/* Retry without spans if there were more than DF_MATCH_MAX_SPANS spans. */
		st = txt_fuzzy_score_item(query, label, description, separator, scratch, &score, NULL);
		spans.label_count = 0;
		spans.description_count = 0;
	}

	if (st != DD_OK || score <= 0)
	{
		return false;
	}

	if (out_score != NULL)
	{
		*out_score = score;
	}
	if (out_label_match != NULL)
	{
		out_label_match->count = spans.label_count < DF_MATCH_MAX_SPANS ? spans.label_count : DF_MATCH_MAX_SPANS;
	}
	if (out_desc_match != NULL)
	{
		out_desc_match->count = spans.description_count < DF_MATCH_MAX_SPANS ? spans.description_count
		                                                                     : DF_MATCH_MAX_SPANS;
	}
	return true;
}

dd_string df_auto_complete_lead(dd_string lead, dd_slice_u8 out)
{
	dd_string copied = df_text_copy(out, lead);
	if (copied.len > 0 && !txt_str_is_white_space(copied.p[copied.len - 1]))
	{
		copied = df_text_append(out, df_cs(" "));
	}
	return copied;
}

dd_string df_auto_complete_edit_text(dd_string lead, dd_string text, bool is_folder, bool raw_edit_text,
                                     dd_slice_u8 out)
{
	if (is_folder && raw_edit_text)
	{
		return df_text_copy(out, text);
	}

	dd_string result = df_auto_complete_lead(lead, out);
	if (is_folder)
	{
		char quoted_buf[DF_PATH_CAP];
		dd_string quoted = df_quote_path_term(text, dd_slice_of(quoted_buf, sizeof quoted_buf));
		result = df_text_append(out, quoted);
	}
	else
	{
		result = df_text_append(out, text);
	}
	return result;
}

dd_string df_format_match_count(uint64_t count, bool has_count, dd_slice_u8 out)
{
	if (!has_count || count == 0)
	{
		if (out.len > 0 && out.p != NULL)
		{
			out.p[0] = 0;
		}
		return (dd_string){NULL, 0};
	}

	df_fmt_arg arg = df_arg_count((int64_t)count);
	return df_format(df_cs("{}"), (df_fmt_args){&arg, 1}, out);
}

df_icon df_search_icon(dd_string text)
{
	dd_string trimmed = txt_str_trim(text);
	if (df_is_probably_selector(trimmed))
	{
		return DF_ICON_FOLDER;
	}

	df_search search;
	df_search_init(&search);
	if (df_search_parse_without_probing(trimmed, &search) != DD_OK)
	{
		return DF_ICON_SEARCH;
	}

	if (df_search_has_recursive_selector(&search))
	{
		return DF_ICON_RECURSIVE;
	}
	if (df_search_has_selector(&search))
	{
		return DF_ICON_FOLDER;
	}

	for (size_t i = 0; i < search.term_count; ++i)
	{
		const df_search_term* term = &search.terms[i];
		if ((term->type == DF_SEARCH_TERM_VALUE || term->type == DF_SEARCH_TERM_HAS_TYPE) && term->key != DF_PROP_NONE)
		{
			return df_prop_key_of(term->key)->icon;
		}
		if (term->type == DF_SEARCH_TERM_DATE)
		{
			return DF_ICON_TIME;
		}
		if (term->type == DF_SEARCH_TERM_LOCATION || term->type == DF_SEARCH_TERM_AREA ||
		    term->type == DF_SEARCH_TERM_REMOTE)
		{
			return DF_ICON_LOCATION;
		}
		if (term->type == DF_SEARCH_TERM_MEDIA_TYPE && term->fg_val != NULL)
		{
			return term->fg_val->icon;
		}
		if (term->type == DF_SEARCH_TERM_DUPLICATE)
		{
			return DF_ICON_COMPARE;
		}
		if (term->type == DF_SEARCH_TERM_PANORAMA)
		{
			return DF_ICON_WORLD;
		}
		if (term->type == DF_SEARCH_TERM_FILM || term->type == DF_SEARCH_TERM_EPISODE)
		{
			return DF_ICON_MOVIES;
		}
		if (term->type == DF_SEARCH_TERM_IN_PROGRESS)
		{
			return DF_ICON_PAUSE;
		}
		if (term->type == DF_SEARCH_TERM_FEATURE)
		{
			switch (df_search_term_feature(term))
			{
			case DF_ITEM_FEATURE_RAW: return DF_ICON_CAMERA;
			case DF_ITEM_FEATURE_HDR: return DF_ICON_LIGHTBULB;
			case DF_ITEM_FEATURE_ANIMATED: return DF_ICON_PLAY;
			case DF_ITEM_FEATURE_TRANSPARENT: return DF_ICON_IMAGE_VECTOR;
			case DF_ITEM_FEATURE_PORTRAIT:
			case DF_ITEM_FEATURE_LANDSCAPE: return DF_ICON_ORIENTATION;
			case DF_ITEM_FEATURE_SQUARE: return DF_ICON_FIT;
			case DF_ITEM_FEATURE_WIDE: return DF_ICON_WORLD;
			case DF_ITEM_FEATURE_SLOW_MOTION: return DF_ICON_VIDEO;
			}
		}
	}

	return DF_ICON_SEARCH;
}

size_t df_make_highlights(const df_match_highlights* match, draw_color highlight_clr, size_t offset,
                          df_highlight_slice out)
{
	if (match == NULL || out.p == NULL || out.len == 0)
	{
		return 0;
	}

	size_t n = match->count < out.len ? match->count : out.len;
	for (size_t i = 0; i < n; ++i)
	{
		out.p[i].offset = (uint32_t)(offset + match->spans[i].offset);
		out.p[i].length = match->spans[i].length;
		out.p[i].colour = highlight_clr;
	}
	return n;
}

dd_status df_match_reply_choice(ui_reply* reply, const df_match_candidate* candidate, uint64_t item_id,
                                dd_slice_u8 text_buf, dd_slice_u8 detail_buf)
{
	if (reply == NULL || candidate == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	ui_choice choice;
	memset(&choice, 0, sizeof choice);

	if (candidate->label.len > 0)
	{
		choice.text = df_text_copy(text_buf, candidate->label);
	}
	else
	{
		dd_string value = candidate->is_folder ? candidate->folder : candidate->text;
		choice.text = df_auto_complete_edit_text(candidate->lead, value, candidate->is_folder, candidate->raw_edit_text,
		                                         text_buf);
	}

	choice.detail = df_format_match_count(candidate->count, candidate->has_count, detail_buf);
	choice.item = item_id;
	choice.icon = (uint32_t)(candidate->is_folder ? DF_ICON_FOLDER : candidate->icon);
	/* A bare folder completion completes on in UI_EDIT_PATH; other completions are whole terms. */
	choice.flags = (candidate->is_folder && txt_str_is_empty(candidate->lead)) ? 0u : UI_CHOICE_WHOLE;

	return ui_reply_choice(reply, &choice);
}
