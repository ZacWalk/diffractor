// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tagging workflow view. Previews the resulting tags for every selected item and
// applies the add/remove actions using the shared run and progress model, completing each tag typed from the tags the
// collection holds, which the tag review's new name is completed from too.

#include "view_tags.h"
#include "app.h"
#include "app_command_ids.h"
#include "app_commands.h"
#include "app_settings.h"
#include "app_text.h"
#include "files.h"
#include "model.h"
#include "model_index.h"
#include "model_tokenizer.h"
#include "util_top.h"
#include "view_tag_review.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/controls.h"

#include <stdio.h>

enum
{
	DF_TAGS_MAX_WORDS = 32,
	DF_TAGS_RECOMMENDED_LIMIT = 20,
	DF_TAGS_MAX_COMPLETIONS = 20,
	ID_TAGS_SPLIT = 1,
	ID_TAGS_SCROLL,
	ID_TAGS_INFO,
	ID_TAGS_SELECTED_INFO,
	ID_TAGS_EDIT,
	ID_TAGS_FAV_TITLE,
	ID_TAGS_FAV_REPEAT,
	ID_TAGS_FAV_BTN,
	ID_TAGS_FAV_CONFIG,
	ID_TAGS_COMMON_TITLE,
	ID_TAGS_COMMON_REPEAT,
	ID_TAGS_COMMON_BTN,
	ID_TAGS_EXISTING_TITLE,
	ID_TAGS_EXISTING_REPEAT,
	ID_TAGS_EXISTING_BTN,
	ID_TAGS_TABLE,
	ID_TAGS_ICON
};

typedef struct df_tag_word_chip
{
	ui_button_state btn;
	char label[DF_NAME_CAP];
} df_tag_word_chip;

typedef struct df_tags_view_block
{
	ui_view view;
	ui_split_state split;
	ui_box_state header;
	ui_canvas_state info_icon;
	ui_label_state info_title;
	ui_scroll_state scroll;
	ui_label_state info;
	ui_label_state selected_info;
	char selected_info_buf[DF_LINE_CAP];
	ui_label_state add_remove_label;
	ui_edit_state edit;
	char tags_buf[DF_TAGS_TEXT_CAP];
	char tags_undo[DF_TAGS_TEXT_CAP];
	ui_label_state add_remove_help;
	ui_label_state fav_title;
	ui_repeat_state fav_repeat;
	df_tag_word_chip fav_chips[DF_TAGS_MAX_WORDS];
	ui_button_state fav_config;
	ui_label_state common_title;
	ui_repeat_state common_repeat;
	df_tag_word_chip common_chips[DF_TAGS_MAX_WORDS];
	ui_label_state existing_title;
	ui_repeat_state existing_repeat;
	df_tag_word_chip existing_chips[DF_TAGS_MAX_WORDS];
	ui_separator_state sep1;
	ui_separator_state sep2;
	ui_label_state help_1;
	ui_label_state help_2;
	ui_table_state table;
} df_tags_view_block;

static const ui_def tags_view_def[] = {
	{.kind = UI_SPLIT,
     .children = 2,
     .id = ID_TAGS_SPLIT,
     .state = offsetof(df_tags_view_block, split),
     .style = UI_SPLIT_ROW,
     .flags = UI_SPLIT_RATIO,
     .min = 260.0},
	{.kind = UI_TABLE,
     .id = ID_TAGS_TABLE,
     .grow = 1,
     .flags = UI_SCROLL_SPLIT_RAIL,
     .state = offsetof(df_tags_view_block, table)},
	{.kind = UI_SCROLL,
     .children = 1,
     .id = ID_TAGS_SCROLL,
     .state = offsetof(df_tags_view_block, scroll),
     .style = UI_SCROLL_VERTICAL},
	{.kind = UI_COLUMN, .children = 16, .pad = 8, .gap = DF_GAP_CONTROL},
	{.kind = UI_COLUMN,
     .children = 2,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_tags_view_block, header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = ID_TAGS_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_TAG,
     .state = offsetof(df_tags_view_block, info_icon)},
	{.kind = UI_LABEL,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_TAGS_TITLE,
     .state = offsetof(df_tags_view_block, info_title)},
	{.kind = UI_LABEL,
     .id = ID_TAGS_INFO,
     .label = DF_T_TAG_INFO,
     .flags = UI_WRAP,
     .state = offsetof(df_tags_view_block, info)},
	{.kind = UI_LABEL,
     .id = ID_TAGS_SELECTED_INFO,
     .state = offsetof(df_tags_view_block, selected_info),
     .buffer = offsetof(df_tags_view_block, selected_info_buf),
     .capacity = sizeof(((df_tags_view_block*)0)->selected_info_buf),
     .flags = UI_WRAP},
	{.kind = UI_SEPARATOR, .state = offsetof(df_tags_view_block, sep1)},
	{.kind = UI_LABEL,
     .label = DF_T_TAG_ADD_OR_REMOVE_LABEL,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_tags_view_block, add_remove_label)},
	{.kind = UI_EDIT,
     .id = ID_TAGS_EDIT,
     .style = UI_EDIT_MULTILINE,
     .height = 110,
     .state = offsetof(df_tags_view_block, edit),
     .buffer = offsetof(df_tags_view_block, tags_buf),
     .capacity = sizeof(((df_tags_view_block*)0)->tags_buf),
     .extra = offsetof(df_tags_view_block, tags_undo),
     .extra_capacity = sizeof(((df_tags_view_block*)0)->tags_undo)},
	{.kind = UI_LABEL,
     .label = DF_T_HELP_TAG_ADD_REMOVE,
     .flags = UI_WRAP,
     .state = offsetof(df_tags_view_block, add_remove_help)},
	{.kind = UI_LABEL,
     .id = ID_TAGS_FAV_TITLE,
     .label = DF_T_TAGS_FAVORITE_LABEL,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_tags_view_block, fav_title)},
	{.kind = UI_REPEAT,
     .children = 1,
     .id = ID_TAGS_FAV_REPEAT,
     .state = offsetof(df_tags_view_block, fav_repeat),
     .extra = offsetof(df_tags_view_block, fav_chips),
     .extra_capacity = sizeof(((df_tags_view_block*)0)->fav_chips),
     .stride = sizeof(df_tag_word_chip),
     .style = UI_REPEAT_ROW,
     .flags = UI_WRAP,
     .gap = 4},
	{.kind = UI_BUTTON,
     .id = ID_TAGS_FAV_BTN,
     .state = offsetof(df_tags_view_block, fav_chips) + offsetof(df_tag_word_chip, btn),
     .buffer = offsetof(df_tags_view_block, fav_chips) + offsetof(df_tag_word_chip, label),
     .capacity = sizeof(((df_tag_word_chip*)0)->label),
     .style = UI_BUTTON_TOGGLE},
	{.kind = UI_BUTTON,
     .id = ID_TAGS_FAV_CONFIG,
     .label = DF_T_CONFIGURE_FAVORITE_TAGS,
     .command = DF_CMD_FAVORITE_TAGS,
     .state = offsetof(df_tags_view_block, fav_config),
     .style = UI_BUTTON_LINK},
	{.kind = UI_LABEL,
     .id = ID_TAGS_COMMON_TITLE,
     .label = DF_T_TAGS_COMMON_LABEL,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_tags_view_block, common_title)},
	{.kind = UI_REPEAT,
     .children = 1,
     .id = ID_TAGS_COMMON_REPEAT,
     .state = offsetof(df_tags_view_block, common_repeat),
     .extra = offsetof(df_tags_view_block, common_chips),
     .extra_capacity = sizeof(((df_tags_view_block*)0)->common_chips),
     .stride = sizeof(df_tag_word_chip),
     .style = UI_REPEAT_ROW,
     .flags = UI_WRAP,
     .gap = 4},
	{.kind = UI_BUTTON,
     .id = ID_TAGS_COMMON_BTN,
     .state = offsetof(df_tags_view_block, common_chips) + offsetof(df_tag_word_chip, btn),
     .buffer = offsetof(df_tags_view_block, common_chips) + offsetof(df_tag_word_chip, label),
     .capacity = sizeof(((df_tag_word_chip*)0)->label),
     .style = UI_BUTTON_TOGGLE},
	{.kind = UI_LABEL,
     .id = ID_TAGS_EXISTING_TITLE,
     .label = DF_T_TAGS_REMOVE_LABEL,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_tags_view_block, existing_title)},
	{.kind = UI_REPEAT,
     .children = 1,
     .id = ID_TAGS_EXISTING_REPEAT,
     .state = offsetof(df_tags_view_block, existing_repeat),
     .extra = offsetof(df_tags_view_block, existing_chips),
     .extra_capacity = sizeof(((df_tags_view_block*)0)->existing_chips),
     .stride = sizeof(df_tag_word_chip),
     .style = UI_REPEAT_ROW,
     .flags = UI_WRAP,
     .gap = 4},
	{.kind = UI_BUTTON,
     .id = ID_TAGS_EXISTING_BTN,
     .state = offsetof(df_tags_view_block, existing_chips) + offsetof(df_tag_word_chip, btn),
     .buffer = offsetof(df_tags_view_block, existing_chips) + offsetof(df_tag_word_chip, label),
     .capacity = sizeof(((df_tag_word_chip*)0)->label),
     .style = UI_BUTTON_TOGGLE},
	{.kind = UI_SEPARATOR, .state = offsetof(df_tags_view_block, sep2)},
	{.kind = UI_LABEL, .label = DF_T_HELP_TAG1, .flags = UI_WRAP, .state = offsetof(df_tags_view_block, help_1)},
	{.kind = UI_LABEL, .label = DF_T_HELP_TAG2, .flags = UI_WRAP, .state = offsetof(df_tags_view_block, help_2)},
};

typedef struct df_tags_state
{
	df_tags_view_block block;
	df_view_list list;
	df_array adds;    /* dd_string (interned) */
	df_array removes; /* dd_string (interned) */
	df_array vocab;   /* df_tag_vocab_entry */
	char title[DF_LINE_CAP];
	df_view_bars bars;
	df_view_menu context_menu;
} df_tags_state;

static df_tags_state state = {
	.block = {.view = {.def = tags_view_def,
                       .count = (uint32_t)(sizeof tags_view_def / sizeof tags_view_def[0]),
                       .size = sizeof(df_tags_view_block),
                       .name = DD_STR("tags")}},
};

static bool state_initialized = false;

static void ensure_init(void)
{
	if (state_initialized)
	{
		return;
	}
	state_initialized = true;
	df_view_list_init(&state.list, &state.block.view, ID_TAGS_TABLE, 3);
	static const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_TAGS_COLUMN_ITEM, DF_TEXT_EMPTY, DF_T_TAGS_COLUMN_RESULT,
	                                                    DF_TEXT_EMPTY, DF_TEXT_EMPTY};
	df_view_list_set_columns(&state.list, titles, NULL, DF_T_TAGS_VIEW_EMPTY_MESSAGE);
	df_array_init(&state.adds, sizeof(dd_string));
	df_array_init(&state.removes, sizeof(dd_string));
	df_array_init(&state.vocab, sizeof(df_tag_vocab_entry));
}

/* ---- Tag action parsing, serializing & completion ------------------------------------------------------------ */

static bool is_tag_sep(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' || c == ';';
}

dd_status df_parse_tag_actions(dd_string text, df_array* out_actions)
{
	size_t pos = 0;
	char tag_buf[DF_NAME_CAP];

	while (pos < text.len)
	{
		while (pos < text.len && is_tag_sep(text.p[pos]))
		{
			++pos;
		}
		if (pos >= text.len)
		{
			break;
		}

		bool positive = true;
		if (text.p[pos] == '-' || text.p[pos] == '!')
		{
			positive = false;
			++pos;
			while (pos < text.len && is_tag_sep(text.p[pos]))
			{
				++pos;
			}
		}

		if (pos < text.len && text.p[pos] == '#')
		{
			++pos;
		}

		size_t tag_len = 0;
		if (pos < text.len && (text.p[pos] == '"' || text.p[pos] == '\''))
		{
			uint8_t quote_char = text.p[pos++];
			while (pos < text.len)
			{
				uint8_t c = text.p[pos++];
				if (c == quote_char)
				{
					if (pos < text.len && text.p[pos] == quote_char)
					{
						if (tag_len + 1 < sizeof tag_buf)
						{
							tag_buf[tag_len++] = (char)c;
						}
						++pos;
					}
					else
					{
						break;
					}
				}
				else
				{
					if (tag_len + 1 < sizeof tag_buf)
					{
						tag_buf[tag_len++] = (char)c;
					}
				}
			}
		}
		else
		{
			while (pos < text.len && !is_tag_sep(text.p[pos]))
			{
				if (tag_len + 1 < sizeof tag_buf)
				{
					tag_buf[tag_len++] = (char)text.p[pos];
				}
				++pos;
			}
		}

		if (tag_len == 0)
		{
			continue;
		}

		dd_string tag = df_intern((dd_string){(const uint8_t*)tag_buf, tag_len});
		bool updated = false;
		for (size_t i = 0; i < out_actions->count; ++i)
		{
			df_tag_action* existing = (df_tag_action*)df_array_at(out_actions, i);
			if (txt_icmp(existing->tag, tag) == 0)
			{
				existing->positive = positive;
				updated = true;
				break;
			}
		}
		if (!updated)
		{
			df_tag_action* added = (df_tag_action*)df_array_push(out_actions);
			if (added == NULL)
			{
				return DD_NO_MEMORY;
			}
			added->tag = tag;
			added->positive = positive;
		}
	}

	return DD_OK;
}

static bool tag_action_needs_quote(dd_string tag)
{
	if (tag.len == 0)
	{
		return true;
	}
	if (tag.p[0] == '-' || tag.p[0] == '!')
	{
		return true;
	}
	if (txt_icmp(tag, df_cs("and")) == 0 || txt_icmp(tag, df_cs("or")) == 0 ||
	    txt_icmp(tag, df_tt(DF_T_QUERY_AND)) == 0 || txt_icmp(tag, df_tt(DF_T_QUERY_OR)) == 0)
	{
		return true;
	}

	for (size_t i = 0; i < tag.len; ++i)
	{
		uint8_t c = tag.p[i];
		if (is_tag_sep(c) || c == '\'' || c == '"' || df_tokenizer_is_delimiter_char(c))
		{
			return true;
		}
	}
	return false;
}

static dd_string quote_tag_action_literal(dd_string tag, dd_slice_u8 out)
{
	if (!tag_action_needs_quote(tag))
	{
		return df_text_copy(out, tag);
	}

	bool has_double = false;
	for (size_t i = 0; i < tag.len; ++i)
	{
		if (tag.p[i] == '"')
		{
			has_double = true;
			break;
		}
	}
	uint8_t quote_char = has_double ? '\'' : '"';

	size_t w = 0;
	if (w + 1 < out.len)
	{
		out.p[w++] = quote_char;
	}
	for (size_t i = 0; i < tag.len; ++i)
	{
		uint8_t c = tag.p[i];
		if (w + 1 < out.len)
		{
			out.p[w++] = c;
		}
		if (c == quote_char && w + 1 < out.len)
		{
			out.p[w++] = c;
		}
	}
	if (w + 1 < out.len)
	{
		out.p[w++] = quote_char;
	}
	if (out.len > 0)
	{
		out.p[w < out.len ? w : out.len - 1] = 0;
	}
	return df_text_of((dd_view_u8){out.p, out.len});
}

dd_string df_serialize_tag_actions(df_tag_action_view actions, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return (dd_string){NULL, 0};
	}
	out.p[0] = 0;

	char lit_buf[DF_NAME_CAP];
	for (size_t i = 0; i < actions.len; ++i)
	{
		if (i > 0)
		{
			(void)df_text_append(out, df_cs(" "));
		}
		if (!actions.p[i].positive)
		{
			(void)df_text_append(out, df_cs("-"));
		}
		dd_string lit = quote_tag_action_literal(actions.p[i].tag, dd_slice_of(lit_buf, sizeof lit_buf));
		(void)df_text_append(out, lit);
	}

	return df_text_of((dd_view_u8){out.p, out.len});
}

static dd_status add_vocab_entry(df_array* out_vocab, df_hash* map, dd_string leave_out, dd_string tag, uint64_t count)
{
	dd_string name = txt_str_trim(tag);
	if (name.len == 0 || (leave_out.len > 0 && df_same_tag(name, leave_out)))
	{
		return DD_OK;
	}
	dd_string interned = df_intern(name);
	uint64_t key = df_hash_string_nocase(interned);
	uint64_t idx_plus_one = 0;
	if (df_hash_get(map, key, &idx_plus_one) && idx_plus_one > 0)
	{
		df_tag_vocab_entry* entry = (df_tag_vocab_entry*)df_array_at(out_vocab, (size_t)(idx_plus_one - 1));
		entry->count += count;
		return DD_OK;
	}
	df_tag_vocab_entry* entry = (df_tag_vocab_entry*)df_array_push(out_vocab);
	if (entry == NULL)
	{
		return DD_NO_MEMORY;
	}
	entry->tag = interned;
	entry->count = count;
	return df_hash_put(map, key, (uint64_t)out_vocab->count);
}

static void add_split_tags_to_vocab(df_array* out_vocab, df_hash* map, dd_string leave_out, dd_string text)
{
	size_t i = 0;
	while (i < text.len)
	{
		while (i < text.len && is_tag_sep(text.p[i]))
		{
			++i;
		}
		size_t start = i;
		while (i < text.len && !is_tag_sep(text.p[i]))
		{
			++i;
		}
		if (i > start)
		{
			(void)add_vocab_entry(out_vocab, map, leave_out, (dd_string){text.p + start, i - start}, 0);
		}
	}
}

dd_status df_collection_tag_vocabulary(const df_view_state* s, dd_string leave_out, df_array* out_vocab)
{
	df_hash map;
	df_hash_init(&map);

	df_array distinct;
	df_array_init(&distinct, sizeof(df_prop_text_summary_entry));
	dd_status st = df_index_state_distinct_tags(s->item_index, &distinct);
	if (st == DD_OK)
	{
		for (size_t i = 0; i < distinct.count; ++i)
		{
			const df_prop_text_summary_entry* e = (const df_prop_text_summary_entry*)df_array_at(&distinct, i);
			st = add_vocab_entry(out_vocab, &map, leave_out, e->text,
			                     (uint64_t)df_file_group_histogram_total_items(&e->counts).count);
			if (st != DD_OK)
			{
				break;
			}
		}
	}
	df_array_free(&distinct);

	if (st == DD_OK)
	{
		add_split_tags_to_vocab(out_vocab, &map, leave_out, df_cs(df_setting()->favorite_tags));
		for (size_t i = 0; i < s->recent_tags.count; ++i)
		{
			dd_string tag = s->recent_tags.items[i];
			st = add_vocab_entry(out_vocab, &map, leave_out, tag, 0);
			if (st != DD_OK)
			{
				break;
			}
		}
	}

	df_hash_free(&map);
	return st;
}

static int32_t cmp_vocab_most_held(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_tag_vocab_entry* ea = *(const df_tag_vocab_entry* const*)a;
	const df_tag_vocab_entry* eb = *(const df_tag_vocab_entry* const*)b;
	if (ea->count != eb->count)
	{
		return ea->count > eb->count ? -1 : 1;
	}
	return txt_icmp(ea->tag, eb->tag);
}

static bool starts_with_nocase(dd_string text, dd_string prefix)
{
	if (prefix.len > text.len)
	{
		return false;
	}
	return txt_icmp((dd_string){text.p, prefix.len}, prefix) == 0;
}

dd_status df_tags_completing(dd_string typed, df_tag_vocab_view known, df_array* out_offers)
{
	if (typed.len == 0)
	{
		return DD_OK;
	}

	df_array leading;
	df_array later;
	df_array_init(&leading, sizeof(const df_tag_vocab_entry*));
	df_array_init(&later, sizeof(const df_tag_vocab_entry*));

	for (size_t i = 0; i < known.len; ++i)
	{
		const df_tag_vocab_entry* entry = &known.p[i];
		if (dd_string_eq(entry->tag, typed))
		{
			continue;
		}
		if (starts_with_nocase(entry->tag, typed))
		{
			const df_tag_vocab_entry** slot = (const df_tag_vocab_entry**)df_array_push(&leading);
			if (slot != NULL)
			{
				*slot = entry;
			}
			continue;
		}

		for (size_t j = 0; j < entry->tag.len; ++j)
		{
			if (entry->tag.p[j] == ' ' && j + 1 < entry->tag.len &&
			    starts_with_nocase((dd_string){entry->tag.p + j + 1, entry->tag.len - j - 1}, typed))
			{
				const df_tag_vocab_entry** slot = (const df_tag_vocab_entry**)df_array_push(&later);
				if (slot != NULL)
				{
					*slot = entry;
				}
				break;
			}
		}
	}

	(void)df_array_sort(&leading, cmp_vocab_most_held, NULL);
	(void)df_array_sort(&later, cmp_vocab_most_held, NULL);

	for (size_t i = 0; i < leading.count && out_offers->count < DF_TAGS_MAX_COMPLETIONS; ++i)
	{
		const df_tag_vocab_entry* e = *(const df_tag_vocab_entry* const*)df_array_at(&leading, i);
		dd_string* slot = (dd_string*)df_array_push(out_offers);
		if (slot != NULL)
		{
			*slot = e->tag;
		}
	}
	for (size_t i = 0; i < later.count && out_offers->count < DF_TAGS_MAX_COMPLETIONS; ++i)
	{
		const df_tag_vocab_entry* e = *(const df_tag_vocab_entry* const*)df_array_at(&later, i);
		dd_string* slot = (dd_string*)df_array_push(out_offers);
		if (slot != NULL)
		{
			*slot = e->tag;
		}
	}

	df_array_free(&leading);
	df_array_free(&later);
	return DD_OK;
}

dd_status df_complete_tag_at(dd_string text, size_t caret, df_tag_vocab_view known, size_t* out_start,
                             df_array* out_offers)
{
	*out_start = 0;
	if (caret > text.len)
	{
		return DD_OK;
	}

	size_t pos = 0;
	while (pos < caret)
	{
		while (pos < text.len && is_tag_sep(text.p[pos]))
		{
			++pos;
		}
		if (pos >= caret)
		{
			return DD_OK;
		}

		if (text.p[pos] == '-' || text.p[pos] == '!')
		{
			++pos;
			while (pos < text.len && is_tag_sep(text.p[pos]))
			{
				++pos;
			}
		}

		if (pos < text.len && text.p[pos] == '#')
		{
			++pos;
		}

		size_t start = pos;
		bool quoted = false;
		bool closed = false;

		if (pos < text.len && (text.p[pos] == '"' || text.p[pos] == '\''))
		{
			uint8_t quote = text.p[pos++];
			quoted = true;
			while (pos < text.len && !closed)
			{
				uint8_t c = text.p[pos++];
				if (c != quote)
				{
					continue;
				}
				if (pos < text.len && text.p[pos] == quote)
				{
					++pos;
				}
				else
				{
					closed = true;
				}
			}
		}
		else
		{
			while (pos < text.len && !is_tag_sep(text.p[pos]))
			{
				++pos;
			}
		}

		if (start <= caret && caret <= pos)
		{
			if (caret != pos || closed)
			{
				return DD_OK;
			}
			size_t word_start = quoted ? start + 1 : start;
			*out_start = start;

			df_array raw_offers;
			df_array_init(&raw_offers, sizeof(dd_string));
			dd_status st = df_tags_completing((dd_string){text.p + word_start, caret - word_start}, known, &raw_offers);
			if (st == DD_OK)
			{
				char qbuf[DF_NAME_CAP];
				for (size_t i = 0; i < raw_offers.count; ++i)
				{
					dd_string raw = *(const dd_string*)df_array_at(&raw_offers, i);
					dd_string lit = quote_tag_action_literal(raw, dd_slice_of(qbuf, sizeof qbuf));
					dd_string* slot = (dd_string*)df_array_push(out_offers);
					if (slot != NULL)
					{
						*slot = df_intern(lit);
					}
				}
			}
			df_array_free(&raw_offers);
			return st;
		}
	}

	return DD_OK;
}

/* ---- Tags View Logic ----------------------------------------------------------------------------------------- */

static void tags_parse_actions(void)
{
	df_array_clear(&state.adds);
	df_array_clear(&state.removes);

	df_array actions;
	df_array_init(&actions, sizeof(df_tag_action));
	(void)df_parse_tag_actions(df_cs(state.block.tags_buf), &actions);

	for (size_t i = 0; i < actions.count; ++i)
	{
		const df_tag_action* a = (const df_tag_action*)df_array_at(&actions, i);
		dd_string* slot = (dd_string*)df_array_push(a->positive ? &state.adds : &state.removes);
		if (slot != NULL)
		{
			*slot = a->tag;
		}
	}

	df_array_free(&actions);
}

static bool tags_contains_action(dd_string tag, bool positive)
{
	const df_array* list = positive ? &state.adds : &state.removes;
	for (size_t i = 0; i < list->count; ++i)
	{
		dd_string t = *(const dd_string*)df_array_at(list, i);
		if (txt_icmp(t, tag) == 0)
		{
			return true;
		}
	}
	return false;
}

static void tags_sync_word_chips(void)
{
	for (uint32_t i = 0; i < state.block.fav_repeat.count; ++i)
	{
		state.block.fav_chips[i].btn.checked = tags_contains_action(df_cs(state.block.fav_chips[i].label), true) ? 1
		                                                                                                         : 0;
	}
	for (uint32_t i = 0; i < state.block.common_repeat.count; ++i)
	{
		state.block.common_chips[i].btn.checked = tags_contains_action(df_cs(state.block.common_chips[i].label), true)
		                                              ? 1
		                                              : 0;
	}
	for (uint32_t i = 0; i < state.block.existing_repeat.count; ++i)
	{
		state.block.existing_chips[i].btn.checked = tags_contains_action(df_cs(state.block.existing_chips[i].label),
		                                                                 false)
		                                                ? 1
		                                                : 0;
	}
}

static void tags_populate_words(df_view_state* s)
{
	/* Favorite tags */
	state.block.fav_repeat.count = 0;
	dd_string favs = df_cs(df_setting()->favorite_tags);
	size_t i = 0;
	while (i < favs.len && state.block.fav_repeat.count < DF_TAGS_MAX_WORDS)
	{
		while (i < favs.len && is_tag_sep(favs.p[i]))
		{
			++i;
		}
		size_t start = i;
		while (i < favs.len && !is_tag_sep(favs.p[i]))
		{
			++i;
		}
		if (i > start)
		{
			dd_string part = df_intern((dd_string){favs.p + start, i - start});
			df_tag_word_chip* chip = &state.block.fav_chips[state.block.fav_repeat.count++];
			(void)df_text_copy(dd_slice_of(chip->label, sizeof chip->label), part);
		}
	}
	ui_show(&state.block.view, ID_TAGS_FAV_TITLE, state.block.fav_repeat.count > 0);
	ui_show(&state.block.view, ID_TAGS_FAV_REPEAT, state.block.fav_repeat.count > 0);

	/* Common tags */
	df_text_word_counts common_counts;
	df_text_word_counts_init(&common_counts);
	df_array distinct;
	df_array_init(&distinct, sizeof(df_prop_text_summary_entry));
	(void)df_index_state_distinct_tags(s->item_index, &distinct);
	for (size_t j = 0; j < distinct.count; ++j)
	{
		const df_prop_text_summary_entry* e = (const df_prop_text_summary_entry*)df_array_at(&distinct, j);
		(void)df_text_count_ranges(&common_counts, e->text);
	}
	df_array_free(&distinct);
	(void)df_recent_state_count_strings(&s->recent_tags, &common_counts.entries, 1000000, df_string_empty());

	df_array common_top;
	df_array_init(&common_top, sizeof(dd_string));
	(void)df_top_strings(&common_counts, DF_TAGS_RECOMMENDED_LIMIT, &common_top);
	state.block.common_repeat.count = 0;
	for (size_t j = 0; j < common_top.count && state.block.common_repeat.count < DF_TAGS_MAX_WORDS; ++j)
	{
		dd_string w = *(const dd_string*)df_array_at(&common_top, j);
		bool is_fav = false;
		for (uint32_t k = 0; k < state.block.fav_repeat.count; ++k)
		{
			if (txt_icmp(w, df_cs(state.block.fav_chips[k].label)) == 0)
			{
				is_fav = true;
				break;
			}
		}
		if (!is_fav)
		{
			df_tag_word_chip* chip = &state.block.common_chips[state.block.common_repeat.count++];
			(void)df_text_copy(dd_slice_of(chip->label, sizeof chip->label), w);
		}
	}
	df_array_free(&common_top);
	df_text_word_counts_free(&common_counts);
	ui_show(&state.block.view, ID_TAGS_COMMON_TITLE, state.block.common_repeat.count > 0);
	ui_show(&state.block.view, ID_TAGS_COMMON_REPEAT, state.block.common_repeat.count > 0);

	/* Existing tags on selection */
	df_array existing_counts;
	df_array_init(&existing_counts, sizeof(df_text_word_count));
	(void)df_view_state_selected_tags(s, &existing_counts);
	state.block.existing_repeat.count = 0;
	for (size_t j = 0; j < existing_counts.count && state.block.existing_repeat.count < DF_TAGS_MAX_WORDS &&
	                   state.block.existing_repeat.count < DF_TAGS_RECOMMENDED_LIMIT;
	     ++j)
	{
		const df_text_word_count* wc = (const df_text_word_count*)df_array_at(&existing_counts, j);
		df_tag_word_chip* chip = &state.block.existing_chips[state.block.existing_repeat.count++];
		(void)df_text_copy(dd_slice_of(chip->label, sizeof chip->label), wc->word);
	}
	df_array_free(&existing_counts);
	ui_show(&state.block.view, ID_TAGS_EXISTING_TITLE, state.block.existing_repeat.count > 0);
	ui_show(&state.block.view, ID_TAGS_EXISTING_REPEAT, state.block.existing_repeat.count > 0);

	tags_sync_word_chips();
}

static void tags_refresh_inner(df_view_state* s)
{
	ensure_init();
	if (state.list.processing_active)
	{
		return;
	}
	state.list.showing_results = false;

	tags_parse_actions();

	df_tag_set add_tags;
	df_tag_set remove_tags;
	df_tag_set_init(&add_tags);
	df_tag_set_init(&remove_tags);
	(void)df_tag_set_append(&add_tags, (dd_view_string){(const dd_string*)state.adds.p, state.adds.count});
	(void)df_tag_set_append(&remove_tags, (dd_view_string){(const dd_string*)state.removes.p, state.removes.count});

	static const uint32_t unchanged_color = UINT32_C(0xFF888888);
	static const uint32_t changed_color = UINT32_C(0xFFD47800);

	const df_item_set* items = &s->selected;
	df_array rows;
	df_array_init(&rows, sizeof(df_list_row));
	(void)df_array_reserve(&rows, items->items.count);

	int32_t count = 0;
	int32_t changes = 0;
	char before_buf[DF_TAGS_TEXT_CAP];
	char after_buf[DF_TAGS_TEXT_CAP];

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		const df_item_metadata* md = df_item_metadata_of(item);

		df_tag_set result;
		df_tag_set_init(&result);
		if (md != NULL && md->tags.len > 0)
		{
			(void)df_tag_set_parse(&result, md->tags);
		}
		dd_string before = df_tag_set_to_string(&result, df_cs(" "), false, dd_slice_of(before_buf, sizeof before_buf));

		(void)df_tag_set_remove(&result, &remove_tags);
		(void)df_tag_set_add(&result, &add_tags);
		(void)df_tag_set_make_unique(&result);

		dd_string after = df_tag_set_to_string(&result, df_cs(" "), false, dd_slice_of(after_buf, sizeof after_buf));
		bool changed = !dd_string_eq(before, after);

		df_list_row* row = (df_list_row*)df_array_push(&rows);
		if (row != NULL)
		{
			memset(row, 0, sizeof *row);
			(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), item->name);
			(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]),
			                   changed ? after : df_tt(DF_T_TAGS_UNCHANGED));
			row->text_color[2] = changed ? changed_color : unchanged_color;
			if (changed)
			{
				row->icons[1] = DF_ICON_NEXT;
			}
			row->work_index = count++;
		}

		df_tag_set_free(&result);
		if (changed)
		{
			++changes;
		}
	}

	df_tag_set_free(&add_tags);
	df_tag_set_free(&remove_tags);

	(void)df_view_list_review_rows(&state.list, (df_list_row_view){(const df_list_row*)rows.p, rows.count});
	df_array_free(&rows);

	if (state.adds.count == 0 && state.removes.count == 0)
	{
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_TAGS_NOTHING_TO_DO));
	}
	else
	{
		dd_string ch = df_tt(DF_T_CHANGES);
		snprintf(state.list.status, sizeof state.list.status, "%" PRId32 " %.*s", changes, (int)ch.len,
		         (const char*)ch.p);
	}

	(void)df_format_plural_named(DF_P_TAG_INFO_FMT, df_item_set_first_name(items), (int64_t)items->items.count, 0, 0,
	                             dd_slice_of(state.block.selected_info_buf, sizeof state.block.selected_info_buf));
	tags_sync_word_chips();
	ui_update_view(&state.block.view);

	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_STATUS |
	                         DF_VIEW_INVALID_COMMAND_STATE);
}

static void tags_toggle_action(df_view_state* s, dd_string tag, bool positive)
{
	df_array actions;
	df_array_init(&actions, sizeof(df_tag_action));
	(void)df_parse_tag_actions(df_cs(state.block.tags_buf), &actions);

	size_t found_idx = actions.count;
	for (size_t i = 0; i < actions.count; ++i)
	{
		const df_tag_action* a = (const df_tag_action*)df_array_at(&actions, i);
		if (txt_icmp(a->tag, tag) == 0)
		{
			found_idx = i;
			break;
		}
	}

	if (found_idx == actions.count)
	{
		df_tag_action* a = (df_tag_action*)df_array_push(&actions);
		if (a != NULL)
		{
			a->tag = df_intern(tag);
			a->positive = positive;
		}
	}
	else
	{
		df_tag_action* a = (df_tag_action*)df_array_at(&actions, found_idx);
		if (a->positive == positive)
		{
			df_array_remove(&actions, found_idx);
		}
		else
		{
			a->positive = positive;
		}
	}

	(void)df_serialize_tag_actions((df_tag_action_view){(const df_tag_action*)actions.p, actions.count},
	                               dd_slice_of(state.block.tags_buf, sizeof state.block.tags_buf));
	df_array_free(&actions);

	ui_update(&state.block.view, ID_TAGS_EDIT);
	tags_refresh_inner(s);
}

bool df_tags_can_run(void)
{
	if (df_tag_review_is_open())
	{
		return df_tag_review_can_run();
	}
	return !state.list.showing_results && state.list.rows.count > 0 &&
	       (state.adds.count > 0 || state.removes.count > 0);
}

void df_tags_run(df_view_state* s)
{
	if (df_tag_review_is_open())
	{
		df_tag_review_run(s);
		return;
	}
	if (!df_tags_can_run() || state.list.processing_active)
	{
		return;
	}

	const dd_allocator* alloc = df_alloc();
	df_metadata_edits* edits = dd_alloc(alloc, sizeof *edits);
	if (edits == NULL)
	{
		df_log(df_cs("Tags"), df_cs("could not allocate metadata edits"));
		return;
	}

	const df_item_set* items = &s->selected;
	df_view_list_begin_processing(&state.list, items->items.count);
	(void)df_text_copy(dd_slice_of(state.list.review_status, sizeof state.list.review_status),
	                   df_cs(state.list.status));
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_PROCESSING));

	df_view_command_status* run_status = df_view_list_make_run_status(&state.list, state.list.processing_generation,
	                                                                  NULL, NULL);

	df_metadata_edits_init(edits);
	(void)df_tag_set_append(&edits->add_tags, (dd_view_string){(const dd_string*)state.adds.p, state.adds.count});
	(void)df_tag_set_append(&edits->remove_tags,
	                        (dd_view_string){(const dd_string*)state.removes.p, state.removes.count});

	const df_results results = df_view_command_status_results(run_status);
	df_view_state_modify_items(s, &results, DF_ICON_TAG, df_tt(DF_T_TAG_ADD_REMOVE), items, edits);
	df_view_command_status_release(run_status);
	df_metadata_edits_free(edits);
	dd_free(alloc, edits, sizeof *edits);

	for (size_t i = 0; i < state.adds.count; ++i)
	{
		dd_string tag = *(const dd_string*)df_array_at(&state.adds, i);
		df_recent_state_add(&s->recent_tags, tag);
	}
}

/* ---- View Callbacks & Ops (delegating to tag_review when open) ----------------------------------------------- */

static uint32_t tags_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (df_tag_review_is_open())
	{
		return df_tag_review_fn(app, view, e, reply);
	}
	if (df_frame_task_event(view, e, DF_VIEW_TYPE_TAGS))
	{
		return UI_DONE;
	}

	df_view_state* s = (df_view_state*)app;

	switch (e->type)
	{
	case UI_EV_OPENED:
		ensure_init();
		df_array_clear(&state.vocab);
		(void)df_collection_tag_vocabulary(s, (dd_string){NULL, 0}, &state.vocab);
		tags_populate_words(s);
		tags_refresh_inner(s);
		(void)ui_focus(view, ID_TAGS_EDIT);
		return UI_DONE;

	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
		if (e->id == ID_TAGS_EDIT)
		{
			tags_refresh_inner(s);
			return UI_DONE;
		}
		break;

	case UI_EV_TOGGLE:
		if (e->id == ID_TAGS_FAV_BTN && e->item < state.block.fav_repeat.count)
		{
			tags_toggle_action(s, df_cs(state.block.fav_chips[e->item].label), true);
			return UI_DONE;
		}
		if (e->id == ID_TAGS_COMMON_BTN && e->item < state.block.common_repeat.count)
		{
			tags_toggle_action(s, df_cs(state.block.common_chips[e->item].label), true);
			return UI_DONE;
		}
		if (e->id == ID_TAGS_EXISTING_BTN && e->item < state.block.existing_repeat.count)
		{
			tags_toggle_action(s, df_cs(state.block.existing_chips[e->item].label), false);
			return UI_DONE;
		}
		break;

	case UI_Q_COMPLETIONS:
		if (e->id == ID_TAGS_EDIT)
		{
			size_t start = 0;
			df_array offers;
			df_array_init(&offers, sizeof(dd_string));
			size_t caret = state.block.edit.line.caret;
			if (caret > e->in.text.len)
			{
				caret = e->in.text.len;
			}
			(void)df_complete_tag_at(e->in.text, caret,
			                         (df_tag_vocab_view){(const df_tag_vocab_entry*)state.vocab.p, state.vocab.count},
			                         &start, &offers);
			for (size_t i = 0; i < offers.count; ++i)
			{
				ui_choice c = {.text = *(const dd_string*)df_array_at(&offers, i), .item = i + 1};
				(void)ui_reply_choice(reply, &c);
			}
			df_array_free(&offers);
			return UI_ANSWERED;
		}
		break;

	default: break;
	}

	return df_view_list_handle_event(&state.list, e, reply);
}

static ui_view* tags_view_get(void)
{
	if (df_tag_review_is_open())
	{
		return df_tag_review_view();
	}
	return &state.block.view;
}

static void tags_activate(df_view_state* s, ld_size extent)
{
	(void)extent;
	if (df_tag_review_is_open())
	{
		df_tag_review_activate(s, extent);
		return;
	}
	ensure_init();
	df_view_list_activate(&state.list);
	tags_populate_words(s);
	tags_refresh_inner(s);
}

static void tags_deactivate(df_view_state* s)
{
	if (df_tag_review_is_open())
	{
		df_tag_review_deactivate(s);
		return;
	}
	(void)s;
	df_view_list_abandon_processing(&state.list);
	(void)df_view_list_review_rows(&state.list, (df_list_row_view){NULL, 0});
	df_array_clear(&state.adds);
	df_array_clear(&state.removes);
	state.list.status[0] = 0;
}

static void tags_refresh(df_view_state* s)
{
	if (df_tag_review_is_open())
	{
		df_tag_review_refresh(s);
		return;
	}
	tags_refresh_inner(s);
}

static void tags_refresh_from_source(df_view_state* s)
{
	if (df_tag_review_is_open())
	{
		df_tag_review_refresh(s);
		return;
	}
	if (df_view_list_should_refresh_from_source(&state.list))
	{
		tags_refresh_inner(s);
	}
}

static bool tags_can_exit(df_view_state* s)
{
	(void)s;
	if (df_tag_review_is_open())
	{
		return df_tag_review_can_exit();
	}
	return !state.list.processing_active;
}

static void on_tags_confirm_exit_done(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button == DF_DIALOG_OK)
	{
		(void)df_view_list_cancel_processing(&state.list);
		df_view_state_set_view_mode(df_view_state_instance(), DF_VIEW_TYPE_ITEMS);
	}
}

static bool tags_confirm_exit(df_view_state* s)
{
	(void)s;
	if (df_tag_review_is_open())
	{
		return df_tag_review_confirm_exit();
	}
	if (!state.list.processing_active)
	{
		return true;
	}
	df_view_list_confirm_exit_while_processing(&state.list, df_tt(DF_T_TAG_ADD_REMOVE), on_tags_confirm_exit_done,
	                                           NULL);
	return false;
}

static void tags_exit(df_view_state* s)
{
	if (df_tag_review_is_open())
	{
		df_tag_review_exit(s);
		return;
	}
	if (!tags_confirm_exit(s))
	{
		return;
	}
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
}

static void tags_cancel_operation(df_view_state* s)
{
	(void)s;
	if (df_tag_review_is_open())
	{
		df_tag_review_cancel_operation();
		return;
	}
	(void)df_view_list_cancel_processing(&state.list);
}

static dd_string tags_operation_name(df_view_state* s)
{
	(void)s;
	if (df_tag_review_is_open())
	{
		return df_tag_review_operation_name();
	}
	return df_tt(DF_T_TAG_ADD_REMOVE);
}

static dd_string tags_title(df_view_state* s)
{
	(void)s;
	if (df_tag_review_is_open())
	{
		return df_tag_review_title();
	}
	const dd_string cmd = df_tt(DF_T_TAG_ADD_REMOVE);
	const int n = snprintf(state.title, sizeof state.title, "Diffractor: %.*s", (int)cmd.len, (const char*)cmd.p);
	return n > 0 ? dd_string_make((const uint8_t*)state.title, (size_t)n) : cmd;
}

static dd_string tags_status(df_view_state* s)
{
	(void)s;
	if (df_tag_review_is_open())
	{
		return df_tag_review_status();
	}
	return df_cs(state.list.status);
}

static df_view_progress tags_progress(df_view_state* s)
{
	(void)s;
	if (df_tag_review_is_open())
	{
		return df_tag_review_progress();
	}
	return df_view_list_progress(&state.list);
}

static bool tags_reviewing(df_view_state* s)
{
	(void)s;
	if (df_tag_review_is_open())
	{
		return df_tag_review_reviewing();
	}
	return false;
}

static const df_view_bars* tags_bars(df_view_state* s)
{
	if (df_tag_review_is_open())
	{
		return df_tag_review_bars(s);
	}
	const df_bar_entry bottom[1] = {df_bar_cmd(DF_CMD_TAGS_RUN)};
	state.bars = df_task_view_bars((df_bar_entry_view){bottom, 1});
	return &state.bars;
}

static const df_view_menu* tags_context_menu(df_view_state* s, ld_pointf at)
{
	(void)at;
	state.context_menu = df_view_default_context_menu(tags_bars(s));
	return &state.context_menu;
}

const df_view_ops df_view_tags_ops = {
	.type = DF_VIEW_TYPE_TAGS,
	.view = tags_view_get,
	.fn = tags_view_fn,
	.activate = tags_activate,
	.deactivate = tags_deactivate,
	.refresh = tags_refresh,
	.refresh_from_source = tags_refresh_from_source,
	.can_exit = tags_can_exit,
	.confirm_exit = tags_confirm_exit,
	.exit = tags_exit,
	.cancel_operation = tags_cancel_operation,
	.operation_name = tags_operation_name,
	.title = tags_title,
	.status = tags_status,
	.progress = tags_progress,
	.reviewing = tags_reviewing,
	.bars = tags_bars,
	.context_menu = tags_context_menu,
};

void df_tags_reset(void)
{
	df_array_free(&state.adds);
	df_array_init(&state.adds, sizeof(dd_string));
	df_array_free(&state.removes);
	df_array_init(&state.removes, sizeof(dd_string));
	df_array_free(&state.vocab);
	df_array_init(&state.vocab, sizeof(df_tag_vocab_entry));
	df_view_list_free(&state.list);
	state_initialized = false;
	state.block.tags_buf[0] = 0;
	state.block.tags_undo[0] = 0;
	state.title[0] = 0;
	df_tag_review_reset();
}

bool df_tags_showing_results(void)
{
	return state.list.showing_results;
}
