// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Dialog management and layout over libdesktop's ui_dialog_show.

#include "ui_dialog.h"

#include "app.h"
#include "app_text.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/paint.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/theme.h"

#include <stdio.h>
#include <string.h>

/* ---- Control IDs --------------------------------------------------------------------------------------------- */

enum
{
	DF_DLG_ID_ICON = 1,
	DF_DLG_ID_TITLE,
	DF_DLG_ID_TOP_SEP,
	DF_DLG_ID_BODY_SCROLL,
	DF_DLG_ID_TEXT,
	DF_DLG_ID_INPUT,
	DF_DLG_ID_EXTRA_CANVAS,
	DF_DLG_ID_BOTTOM_SEP,
	DF_DLG_ID_BTN_0,
	DF_DLG_ID_BTN_1,
	DF_DLG_ID_BTN_2,
	DF_DLG_ID_BTN_3,
	DF_DLG_ID_CLOSE,
	DF_DLG_ID_SUGGESTIONS,
	DF_DLG_ID_WORDS,
	DF_DLG_ID_WORD,
	DF_DLG_ID_CAPTIONS
};

enum
{
	DF_STATUS_ID_ICON = 1,
	DF_STATUS_ID_TEXT,
	DF_STATUS_ID_PROGRESS,
	DF_STATUS_ID_CANCEL,
	DF_STATUS_ID_CLOSE
};

enum
{
	DF_DIALOG_STACK_MAX = 8,
	DF_DIALOG_EXTRA_MAX = 4,
	DF_DIALOG_FORM_BUF_CAP = DF_PATH_CAP
};

/* ---- View blocks --------------------------------------------------------------------------------------------- */

typedef struct df_dialog_word
{
	ui_button_state button;
	char text[128];
} df_dialog_word;

typedef struct df_generic_dialog_block
{
	ui_view view;
	ui_box_state root;
	ui_icon_state icon;
	ui_label_state title;
	char title_buf[DF_LINE_CAP];
	ui_separator_state top_sep;
	ui_scroll_state body_scroll;
	ui_markdown_state text;
	char text_buf[DF_MESSAGE_CAP];
	ui_form_state form;
	ui_edit_state area;
	char form_edit_buf[DF_DIALOG_FORM_BUF_CAP];
	char form_undo_buf[DF_DIALOG_FORM_BUF_CAP];
	ui_canvas_state extra_canvas;
	ui_box_state suggestions;
	uint32_t button_tip[4];
	ui_label_state suggestions_title;
	ui_repeat_state words;
	df_dialog_word word[48];
	ui_box_state captions;
	ui_label_state before;
	ui_label_state after;
	ui_separator_state bottom_sep;
	ui_button_state btn[4];
	char btn_buf[4][DF_NAME_CAP];
	ui_button_state close_btn;
} df_generic_dialog_block;

typedef struct df_status_dialog_block
{
	ui_view view;
	ui_box_state root;
	ui_icon_state icon;
	ui_label_state text;
	char text_buf[DF_MESSAGE_CAP];
	ui_progress_state progress;
	ui_button_state cancel_btn;
	char cancel_buf[DF_NAME_CAP];
	ui_button_state close_btn;
} df_status_dialog_block;

static const ui_def df_generic_dialog_def[] = {
	{.kind = UI_DOCK,
     .children = 2,
     .pad = 20,
     .gap = DF_GAP_GROUP,
     .flags = UI_CAPTION,
     .state = offsetof(df_generic_dialog_block, root)},
	DF_DIALOG_CONTENT(4, DF_GAP_GROUP),
	{.kind = UI_SEPARATOR, .id = DF_DLG_ID_TOP_SEP, .state = (uint32_t)offsetof(df_generic_dialog_block, top_sep)},
	{.kind = UI_SCROLL,
     .id = DF_DLG_ID_BODY_SCROLL,
     .children = 1,
     .max_height = 520,
     .grow = 1,
     .state = (uint32_t)offsetof(df_generic_dialog_block, body_scroll)},
	{.kind = UI_ROW, .children = 2, .gap = 12, .align = UI_ALIGN_START},
	{.kind = UI_ICON,
     .id = DF_DLG_ID_ICON,
     .width = 24,
     .height = 24,
     .state = (uint32_t)offsetof(df_generic_dialog_block, icon)},
	{.kind = UI_COLUMN, .children = 5, .grow = 1, .gap = DF_GAP_CONTROL},
	{.kind = UI_MARKDOWN,
     .id = DF_DLG_ID_TEXT,
     .state = (uint32_t)offsetof(df_generic_dialog_block, text),
     .buffer = (uint32_t)offsetof(df_generic_dialog_block, text_buf),
     .capacity = (uint32_t)sizeof(((df_generic_dialog_block*)0)->text_buf),
     .flags = UI_WRAP | UI_NO_FOCUS},
	{.kind = UI_FORM,
     .id = DF_DLG_ID_INPUT,
     .gap = DF_GAP_CONTROL,
     .state = (uint32_t)offsetof(df_generic_dialog_block, form),
     .buffer = (uint32_t)offsetof(df_generic_dialog_block, form_edit_buf),
     .capacity = (uint32_t)sizeof(((df_generic_dialog_block*)0)->form_edit_buf),
     .extra = (uint32_t)offsetof(df_generic_dialog_block, form_undo_buf),
     .extra_capacity = (uint32_t)sizeof(((df_generic_dialog_block*)0)->form_undo_buf)},
	{.kind = UI_COLUMN,
     .id = DF_DLG_ID_SUGGESTIONS,
     .children = 2,
     .gap = 4,
     .flags = UI_HIDDEN,
     .state = offsetof(df_generic_dialog_block, suggestions)},
	{.kind = UI_LABEL, .style = UI_TEXT_STRONG, .state = offsetof(df_generic_dialog_block, suggestions_title)},
	{.kind = UI_REPEAT,
     .children = 1,
     .id = DF_DLG_ID_WORDS,
     .style = UI_REPEAT_ROW,
     .flags = UI_WRAP,
     .gap = 4,
     .state = offsetof(df_generic_dialog_block, words),
     .extra = offsetof(df_generic_dialog_block, word),
     .extra_capacity = sizeof(((df_generic_dialog_block*)0)->word),
     .stride = sizeof(df_dialog_word)},
	{.kind = UI_BUTTON,
     .id = DF_DLG_ID_WORD,
     .style = UI_BUTTON_TOGGLE,
     .state = (uint32_t)offsetof(df_generic_dialog_block, word[0].button),
     .buffer = (uint32_t)offsetof(df_generic_dialog_block, word[0].text),
     .capacity = sizeof(((df_dialog_word*)0)->text)},
	{.kind = UI_ROW,
     .id = DF_DLG_ID_CAPTIONS,
     .children = 2,
     .flags = UI_HIDDEN,
     .state = offsetof(df_generic_dialog_block, captions)},
	{.kind = UI_LABEL,
     .label = DF_T_BEFORE,
     .grow = 1,
     .align = UI_JUSTIFY_CENTRE,
     .state = offsetof(df_generic_dialog_block, before)},
	{.kind = UI_LABEL,
     .label = DF_T_AFTER,
     .grow = 1,
     .align = UI_JUSTIFY_CENTRE,
     .state = offsetof(df_generic_dialog_block, after)},
	{.kind = UI_CANVAS,
     .id = DF_DLG_ID_EXTRA_CANVAS,
     .height = 120,
     .state = (uint32_t)offsetof(df_generic_dialog_block, extra_canvas)},
	{.kind = UI_SEPARATOR,
     .id = DF_DLG_ID_BOTTOM_SEP,
     .state = (uint32_t)offsetof(df_generic_dialog_block, bottom_sep)},
	{.kind = UI_ROW, .children = 4, .gap = 8, .align = UI_JUSTIFY_CENTRE},
	{.kind = UI_BUTTON,
     .id = DF_DLG_ID_BTN_0,
     .min_width = 88,
     .state = (uint32_t)offsetof(df_generic_dialog_block, btn[0]),
     .buffer = (uint32_t)offsetof(df_generic_dialog_block, btn_buf[0]),
     .capacity = (uint32_t)sizeof(((df_generic_dialog_block*)0)->btn_buf[0]),
     .flags = UI_PRIMARY},
	{.kind = UI_BUTTON,
     .id = DF_DLG_ID_BTN_1,
     .min_width = 88,
     .state = (uint32_t)offsetof(df_generic_dialog_block, btn[1]),
     .buffer = (uint32_t)offsetof(df_generic_dialog_block, btn_buf[1]),
     .capacity = (uint32_t)sizeof(((df_generic_dialog_block*)0)->btn_buf[1]),
     .flags = UI_CANCEL},
	{.kind = UI_BUTTON,
     .id = DF_DLG_ID_BTN_2,
     .min_width = 88,
     .state = (uint32_t)offsetof(df_generic_dialog_block, btn[2]),
     .buffer = (uint32_t)offsetof(df_generic_dialog_block, btn_buf[2]),
     .capacity = (uint32_t)sizeof(((df_generic_dialog_block*)0)->btn_buf[2])},
	{.kind = UI_BUTTON,
     .id = DF_DLG_ID_BTN_3,
     .min_width = 88,
     .state = (uint32_t)offsetof(df_generic_dialog_block, btn[3]),
     .buffer = (uint32_t)offsetof(df_generic_dialog_block, btn_buf[3]),
     .capacity = (uint32_t)sizeof(((df_generic_dialog_block*)0)->btn_buf[3])},
	{.kind = UI_ROW, .children = 2, .dock = UI_TOP, .gap = 10, .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL,
     .id = DF_DLG_ID_TITLE,
     .grow = 1,
     .state = (uint32_t)offsetof(df_generic_dialog_block, title),
     .buffer = (uint32_t)offsetof(df_generic_dialog_block, title_buf),
     .capacity = (uint32_t)sizeof(((df_generic_dialog_block*)0)->title_buf),
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP},
	DF_DIALOG_CLOSE(df_generic_dialog_block, close_btn, DF_DLG_ID_CLOSE, UI_NO_FOCUS),
};

static const ui_def df_status_dialog_def[] = {
	{.kind = UI_DOCK,
     .children = 2,
     .pad = 20,
     .gap = DF_GAP_GROUP,
     .flags = UI_CAPTION,
     .state = offsetof(df_status_dialog_block, root)},
	DF_DIALOG_CONTENT(2, DF_GAP_GROUP),
	{.kind = UI_ROW, .children = 2, .gap = 10, .align = UI_ALIGN_CENTRE},
	{.kind = UI_ICON,
     .id = DF_STATUS_ID_ICON,
     .width = 24,
     .height = 24,
     .state = (uint32_t)offsetof(df_status_dialog_block, icon)},
	{.kind = UI_PROGRESS,
     .id = DF_STATUS_ID_PROGRESS,
     .height = 8,
     .grow = 1,
     .state = (uint32_t)offsetof(df_status_dialog_block, progress),
     .max = 1000.0},
	{.kind = UI_ROW, .children = 1, .align = UI_JUSTIFY_CENTRE},
	{.kind = UI_BUTTON,
     .id = DF_STATUS_ID_CANCEL,
     .min_width = 88,
     .state = (uint32_t)offsetof(df_status_dialog_block, cancel_btn),
     .buffer = (uint32_t)offsetof(df_status_dialog_block, cancel_buf),
     .capacity = (uint32_t)sizeof(((df_status_dialog_block*)0)->cancel_buf),
     .flags = UI_CANCEL},
	{.kind = UI_ROW, .children = 2, .dock = UI_TOP, .gap = 10, .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL,
     .id = DF_STATUS_ID_TEXT,
     .grow = 1,
     .state = (uint32_t)offsetof(df_status_dialog_block, text),
     .buffer = (uint32_t)offsetof(df_status_dialog_block, text_buf),
     .capacity = (uint32_t)sizeof(((df_status_dialog_block*)0)->text_buf),
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP},
	DF_DIALOG_CLOSE(df_status_dialog_block, close_btn, DF_STATUS_ID_CLOSE, 0),
};

/* ---- Module state -------------------------------------------------------------------------------------------- */

typedef struct df_tracked_dialog
{
	ui_view* view;
	bool shows_work;
} df_tracked_dialog;

typedef struct df_dialog_state
{
	df_generic_dialog_block generic;
	ui_def generic_def[sizeof df_generic_dialog_def / sizeof df_generic_dialog_def[0]];
	bool generic_open;
	bool generic_answered;
	bool generic_shows_work;
	uint32_t generic_result;
	uint32_t generic_buttons[4];
	uint32_t generic_button_count;
	uint32_t generic_default_button;
	df_dialog_fn* generic_fn;
	void* generic_ctx;
	dd_slice_u8 multiline_text;
	df_dialog_extra_row extras[DF_DIALOG_EXTRA_MAX];
	size_t extra_count;

	df_status_dialog_block status;
	bool status_open;
	bool status_can_cancel;
	bool status_cancelled;
	df_dialog_fn* status_fn;
	void* status_ctx;

	df_tracked_dialog stack[DF_DIALOG_STACK_MAX];
	size_t stack_count;
	uint64_t generation;
} df_dialog_state;

static df_dialog_state state;
static ui_window* test_dialog_window;

static inline ui_window* dialog_window(void)
{
	return test_dialog_window != NULL ? test_dialog_window : df_frame_window();
}

void df_dialog_set_window_for_test(ui_window* w)
{
	test_dialog_window = w;
}

ui_window* df_dialog_window(void)
{
	return dialog_window();
}

/* ---- Helpers ------------------------------------------------------------------------------------------------- */

static dd_string default_button_word(uint32_t button)
{
	switch ((df_dialog_button)button)
	{
	case DF_DIALOG_OK: return df_tt(DF_T_BUTTON_OK);
	case DF_DIALOG_CANCEL: return df_tt(DF_T_BUTTON_CANCEL);
	case DF_DIALOG_YES: return df_cs("Yes");
	case DF_DIALOG_NO: return df_cs("No");
	case DF_DIALOG_RETRY: return df_cs("Retry");
	case DF_DIALOG_CUSTOM1:
	case DF_DIALOG_CUSTOM2:
	case DF_DIALOG_CUSTOM3: return df_cs("");
	}
	return df_cs("");
}

static size_t calc_form_data_size(const ui_form_field* fields, uint32_t count)
{
	size_t max_end = 0;
	for (uint32_t i = 0; i < count; ++i)
	{
		size_t field_size = fields[i].size;
		if (field_size == 0)
		{
			field_size = sizeof(double);
		}
		const size_t end = (size_t)fields[i].at + field_size;
		if (end > max_end)
		{
			max_end = end;
		}
	}
	return max_end > 0 ? max_end : sizeof(double);
}

static void stack_push(ui_view* view, bool shows_work)
{
	df_dialog_untrack(view);
	state.generation += 1;
	if (state.stack_count < DF_DIALOG_STACK_MAX)
	{
		state.stack[state.stack_count].view = view;
		state.stack[state.stack_count].shows_work = shows_work;
		state.stack_count += 1;
	}
}

static void stack_remove(ui_view* view)
{
	for (size_t i = 0; i < state.stack_count; ++i)
	{
		if (state.stack[i].view == view)
		{
			for (size_t j = i + 1; j < state.stack_count; ++j)
			{
				state.stack[j - 1] = state.stack[j];
			}
			state.stack_count -= 1;
			if (state.stack_count == 0)
			{
				/* Commands refreshed while modal were disabled, even if the dialog was cancelled. */
				df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
			}
			return;
		}
	}
}

static float calc_extra_canvas_height(void)
{
	float total = 0.0f;
	for (size_t i = 0; i < state.extra_count; ++i)
	{
		switch (state.extras[i].kind)
		{
		case DF_DIALOG_EXTRA_NONE: break;
		case DF_DIALOG_EXTRA_BEFORE_AFTER: total += 180.0f; break;
		case DF_DIALOG_EXTRA_THUMBNAILS: total += 76.0f; break;
		case DF_DIALOG_EXTRA_WORD_CHIPS: total += 64.0f; break;
		case DF_DIALOG_EXTRA_NUM_PAIR: total += 32.0f; break;
		case DF_DIALOG_EXTRA_WALLPAPER: total += 160.0f; break;
		}
	}
	return total;
}

static void paint_extra_canvas(const ui_paint_event* p)
{
	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	ui_theme theme;
	ui_theme_defaults(true, &theme);

	const int32_t radius = (int32_t)(4.0f * s);
	draw_list_fill_rounded_rect(p->rec, p->pixels, radius, ui_color_draw(theme.panel));

	float y = (float)p->pixels.top + 6.0f * s;
	for (size_t i = 0; i < state.extra_count; ++i)
	{
		const df_dialog_extra_row* row = &state.extras[i];
		switch (row->kind)
		{
		case DF_DIALOG_EXTRA_NONE: break;
		case DF_DIALOG_EXTRA_BEFORE_AFTER:
		{
			const int32_t w = p->pixels.right - p->pixels.left;
			const int32_t half = w / 2;
			const int32_t top = (int32_t)y;
			const int32_t row_h = (int32_t)(170.0f * s);
			const ld_rect left_r = {p->pixels.left + (int32_t)(8.0f * s), top,
			                        p->pixels.left + half - (int32_t)(4.0f * s), top + row_h};
			const ld_rect right_r = {p->pixels.left + half + (int32_t)(4.0f * s), top,
			                         p->pixels.right - (int32_t)(8.0f * s), top + row_h};
			const draw_color raised = ui_color_draw(theme.raised);
			draw_list_fill_rounded_rect(p->rec, left_r, radius, raised);
			draw_list_fill_rounded_rect(p->rec, right_r, radius, raised);
			if (row->data.before_after) row->data.before_after(p, left_r, right_r);
			y += 180.0f * s;
			break;
		}
		case DF_DIALOG_EXTRA_THUMBNAILS:
		{
			const size_t n = row->data.thumbnails.image_count > 7 ? 7 : row->data.thumbnails.image_count;
			const int32_t thumb_s = (int32_t)(64.0f * s);
			const int32_t gap = (int32_t)(6.0f * s);
			int32_t x = p->pixels.left + (int32_t)(8.0f * s);
			const int32_t top = (int32_t)y;
			for (size_t t = 0; t < n; ++t)
			{
				draw_list_fill_rounded_rect(p->rec, (ld_rect){x, top, x + thumb_s, top + thumb_s}, radius,
				                            ui_color_draw(theme.raised));
				x += thumb_s + gap;
			}
			if (row->data.thumbnails.total_count > n)
			{
				draw_list_fill_rounded_rect(p->rec, (ld_rect){x, top, x + thumb_s, top + thumb_s}, radius,
				                            ui_color_draw(theme.badge));
			}
			y += 76.0f * s;
			break;
		}
		case DF_DIALOG_EXTRA_WORD_CHIPS:
		{
			int32_t x = p->pixels.left + (int32_t)(8.0f * s);
			const int32_t top = (int32_t)y;
			const int32_t chip_h = (int32_t)(24.0f * s);
			for (size_t w = 0; w < row->data.word_chips.words.len; ++w)
			{
				const dd_string word = row->data.word_chips.words.p[w];
				const int32_t chip_w = (int32_t)((float)word.len * 8.0f * s + 16.0f * s);
				if (x + chip_w > p->pixels.right - (int32_t)(8.0f * s))
				{
					break;
				}
				const bool checked = row->data.word_chips.is_checked != NULL &&
				                     row->data.word_chips.is_checked(row->data.word_chips.ctx, word);
				draw_list_fill_rounded_rect(p->rec, (ld_rect){x, top, x + chip_w, top + chip_h}, radius,
				                            ui_color_draw(checked ? theme.accent : theme.button));
				x += chip_w + (int32_t)(6.0f * s);
			}
			y += 64.0f * s;
			break;
		}
		case DF_DIALOG_EXTRA_NUM_PAIR: y += 32.0f * s; break;
		case DF_DIALOG_EXTRA_WALLPAPER:
		{
			draw_list_fill_rounded_rect(p->rec,
			                            (ld_rect){p->pixels.left + (int32_t)(8.0f * s), (int32_t)y,
			                                      p->pixels.right - (int32_t)(8.0f * s), (int32_t)(y + 148.0f * s)},
			                            radius, ui_color_draw(theme.raised));
			y += 160.0f * s;
			break;
		}
		}
	}
}

/* ---- Callbacks ----------------------------------------------------------------------------------------------- */

/* Escape presses Cancel where present, or dismisses a one-button dialog. Without either, the dialog handles the
   key itself so it never presses a choice that could discard work. */
static uint32_t generic_escape_button(void)
{
	for (uint32_t i = 0; i < state.generic_button_count; ++i)
	{
		if (state.generic_buttons[i] == DF_DIALOG_CANCEL)
		{
			return i;
		}
	}
	return state.generic_button_count == 1 ? 0 : UINT32_MAX;
}

static bool next_word(dd_string text, size_t* at, dd_string* word)
{
	const char* separators = " \t\r\n,;";
	while (*at < text.len && strchr(separators, text.p[*at])) ++*at;
	const size_t start = *at;
	while (*at < text.len && !strchr(separators, text.p[*at])) ++*at;
	*word = (dd_string){text.p + start, *at - start};
	return word->len != 0;
}

static void sync_words(void)
{
	df_generic_dialog_block* b = &state.generic;
	const dd_string text = df_cs(b->form_edit_buf);
	for (uint32_t i = 0; i < b->words.count; ++i)
	{
		size_t at = 0;
		dd_string word;
		b->word[i].button.checked = 0;
		while (next_word(text, &at, &word))
			if (df_text_ieq(word, df_cs(b->word[i].text)))
			{
				b->word[i].button.checked = 1;
				break;
			}
	}
	ui_update(&b->view, DF_DLG_ID_WORDS);
}

static void toggle_word(ui_view* view, dd_string choice)
{
	const dd_string text = df_cs(state.generic.form_edit_buf);
	char draft[DF_DIALOG_FORM_BUF_CAP];
	size_t at = 0, kept = 0, len = 0;
	dd_string word;
	while (next_word(text, &at, &word))
	{
		if (!df_text_ieq(word, choice)) continue;
		const size_t start = at - word.len;
		memcpy(draft + len, text.p + kept, start - kept);
		len += start - kept;
		kept = at;
	}
	memcpy(draft + len, text.p + kept, text.len - kept);
	len += text.len - kept;
	if (!kept)
	{
		if (len + (len != 0) + choice.len >= state.multiline_text.len)
		{
			df_log(df_cs("Favorite tags"), dd_status_name(DD_TOO_SMALL));
			sync_words();
			return;
		}
		if (len) draft[len++] = ' ';
		memcpy(draft + len, choice.p, choice.len);
		len += choice.len;
	}
	const dd_status st = ui_set_text(view, DF_DLG_ID_INPUT, dd_string_make((const uint8_t*)draft, len));
	if (st != DD_OK) df_log(df_cs("Favorite tags"), dd_status_name(st));
	sync_words();
}

static uint32_t generic_dialog_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;

	switch (e->type)
	{
	case UI_Q_TOOLTIP:
		if (e->id >= DF_DLG_ID_BTN_0 && e->id <= DF_DLG_ID_BTN_3)
		{
			const uint32_t tip = state.generic.button_tip[e->id - DF_DLG_ID_BTN_0];
			if (tip)
			{
				(void)ui_reply_text(reply, df_tt(tip));
				return UI_ANSWERED;
			}
		}
		return UI_DEFAULT;
	case UI_EV_CHANGE:
		if (e->id == DF_DLG_ID_INPUT && state.generic.words.count) sync_words();
		return UI_DEFAULT;
	case UI_EV_TOGGLE:
		if (e->id == DF_DLG_ID_WORD && e->item < state.generic.words.count)
		{
			toggle_word(view, df_cs(state.generic.word[e->item].text));
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_PRESS:
	{
		if (e->id == DF_DLG_ID_CLOSE)
		{
			ui_view_close(view);
			return UI_DONE;
		}
		if (e->id >= DF_DLG_ID_BTN_0 && e->id <= DF_DLG_ID_BTN_3)
		{
			const uint32_t idx = e->id - DF_DLG_ID_BTN_0;
			if (idx < state.generic_button_count)
			{
				state.generic_result = state.generic_buttons[idx];
				state.generic_answered = true;
				ui_view_close(view);
				return UI_DONE;
			}
		}
		return UI_DEFAULT;
	}
	case UI_EV_CANCEL:
		if (e->id == DF_DLG_ID_INPUT && state.multiline_text.p != NULL)
		{
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_KEY:
	{
		if (e->in.input.kind == UI_IN_KEY_DOWN)
		{
			if (e->in.input.key == UI_KEY_ENTER && state.generic_default_button != 0)
			{
				state.generic_result = state.generic_default_button;
				state.generic_answered = true;
				ui_view_close(view);
				return UI_DONE;
			}
			if (e->in.input.key == UI_KEY_ESCAPE)
			{
				const uint32_t escape = generic_escape_button();
				state.generic_result = escape == UINT32_MAX ? (uint32_t)DF_DIALOG_CANCEL
				                                            : state.generic_buttons[escape];
				state.generic_answered = true;
				ui_view_close(view);
				return UI_DONE;
			}
		}
		return UI_DEFAULT;
	}
	case UI_EV_PAINT:
		if (e->id == DF_DLG_ID_EXTRA_CANVAS)
		{
			paint_extra_canvas(&e->in.paint);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_CLOSED:
	{
		df_dialog_fn* const fn = state.generic_fn;
		void* const ctx = state.generic_ctx;
		const uint32_t result = state.generic_answered ? state.generic_result : (uint32_t)DF_DIALOG_CANCEL;
		if (result == DF_DIALOG_OK && state.multiline_text.p != NULL)
		{
			df_text_copy(state.multiline_text, df_cs(state.generic.form_edit_buf));
		}
		stack_remove(view);
		state.generic_open = false;
		state.generic_answered = false;
		state.generic_shows_work = false;
		state.generic_fn = NULL;
		state.generic_ctx = NULL;
		state.multiline_text = (dd_slice_u8){0};
		state.extra_count = 0;
		if (fn != NULL)
		{
			fn(ctx, result);
		}
		return UI_DONE;
	}
	default: return UI_DEFAULT;
	}
}

static uint32_t status_dialog_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;

	switch (e->type)
	{
	case UI_EV_PRESS:
		if (e->id == DF_STATUS_ID_CLOSE)
		{
			ui_view_close(view);
			return UI_DONE;
		}
		if (e->id == DF_STATUS_ID_CANCEL && state.status_can_cancel)
		{
			state.status_cancelled = true;
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_KEY:
		if (e->in.input.kind == UI_IN_KEY_DOWN && e->in.input.key == UI_KEY_ESCAPE && state.status_can_cancel)
		{
			state.status_cancelled = true;
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_CLOSED:
	{
		df_dialog_fn* const fn = state.status_fn;
		void* const ctx = state.status_ctx;
		const bool cancelled = state.status_cancelled;
		stack_remove(view);
		state.status_open = false;
		state.status_cancelled = false;
		state.status_fn = NULL;
		state.status_ctx = NULL;
		if (cancelled && fn != NULL)
		{
			fn(ctx, DF_DIALOG_CANCEL);
		}
		return UI_DONE;
	}
	default: return UI_DEFAULT;
	}
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

static dd_status dialog_show_ex_in_window(ui_window* w, const df_dialog_spec* spec, df_dialog_extra_list extras,
                                          df_dialog_fn* fn, void* ctx)
{
	if (spec == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	const dd_slice_u8 text = spec->multiline_text;
	const bool multiline = text.p != NULL || text.len != 0;
	const uint8_t* const text_end = text.p != NULL && text.len <= DF_DIALOG_FORM_BUF_CAP ? memchr(text.p, 0, text.len)
	                                                                                     : NULL;
	if (multiline && (text_end == NULL || text.len < 2 || spec->form_fields != NULL))
	{
		return DD_INVALID_ARGUMENT;
	}

	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}

	if (state.generic_open)
	{
		df_dialog_fn* const prev_fn = state.generic_fn;
		void* const prev_ctx = state.generic_ctx;
		state.generic_fn = NULL;
		state.generic_ctx = NULL;
		state.generic_open = false;
		stack_remove(&state.generic.view);
		ui_view_close(&state.generic.view);
		if (prev_fn != NULL)
		{
			prev_fn(prev_ctx, DF_DIALOG_CANCEL);
		}
	}

	memset(&state.generic, 0, sizeof state.generic);
	memcpy(state.generic_def, df_generic_dialog_def, sizeof df_generic_dialog_def);
	state.generic.view.def = state.generic_def;
	state.generic.view.count = (uint32_t)(sizeof state.generic_def / sizeof state.generic_def[0]);
	state.generic.view.size = (uint32_t)sizeof state.generic;
	state.generic.view.name = df_cs("dialog");
	state.multiline_text = text;
	if (multiline)
	{
		for (uint32_t i = 0; i < state.generic.view.count; ++i)
		{
			ui_def* const input = &state.generic_def[i];
			if (input->id == DF_DLG_ID_INPUT)
			{
				input->kind = UI_EDIT;
				input->style = UI_EDIT_MULTILINE;
				input->state = (uint32_t)offsetof(df_generic_dialog_block, area);
				input->label = spec->multiline_label;
				input->height = 120;
				input->capacity = (uint32_t)text.len;
				break;
			}
		}
		df_text_copy(dd_slice_of(state.generic.form_edit_buf, text.len),
		             dd_string_make(text.p, (size_t)(text_end - text.p)));
	}

	state.generic.icon.icon = spec->icon;
	df_text_copy(dd_slice_of(state.generic.title_buf, sizeof state.generic.title_buf), spec->title);
	df_text_copy(dd_slice_of(state.generic.text_buf, sizeof state.generic.text_buf), spec->text);

	state.generic_button_count = 0;
	for (uint32_t i = 0; i < 4; ++i)
	{
		if (spec->buttons[i] == 0)
		{
			break;
		}
		state.generic_buttons[i] = spec->buttons[i];
		const dd_string word = spec->button_text[i].len > 0 ? spec->button_text[i]
		                                                    : default_button_word(spec->buttons[i]);
		df_text_copy(dd_slice_of(state.generic.btn_buf[i], sizeof state.generic.btn_buf[i]), word);
		state.generic_button_count += 1;
	}
	if (state.generic_button_count == 0)
	{
		state.generic_buttons[0] = DF_DIALOG_OK;
		df_text_copy(dd_slice_of(state.generic.btn_buf[0], sizeof state.generic.btn_buf[0]), df_tt(DF_T_BUTTON_OK));
		state.generic_button_count = 1;
	}
	state.generic_default_button = spec->default_button != 0 ? spec->default_button : state.generic_buttons[0];
	state.generic_shows_work = spec->shows_work;
	state.generic_answered = false;
	state.generic_result = DF_DIALOG_CANCEL;
	state.generic_fn = fn;
	state.generic_ctx = ctx;

	state.extra_count = extras.len > DF_DIALOG_EXTRA_MAX ? DF_DIALOG_EXTRA_MAX : extras.len;
	for (size_t i = 0; i < state.extra_count; ++i)
	{
		state.extras[i] = extras.p[i];
	}
	const bool preview = state.extra_count && state.extras[0].kind == DF_DIALOG_EXTRA_BEFORE_AFTER;
	for (uint32_t i = 0; i < state.generic.view.count; ++i)
	{
		ui_def* def = &state.generic_def[i];
		if (def->id >= DF_DLG_ID_BTN_0 && def->id <= DF_DLG_ID_BTN_3)
		{
			const uint32_t button = def->id - DF_DLG_ID_BTN_0;
			state.generic.button_tip[button] = spec->button_tip[button];
			if (spec->button_tip[button]) def->flags |= UI_TOOLTIP;
		}
		if (def->state == offsetof(df_generic_dialog_block, suggestions_title)) def->label = spec->suggestions_label;
		if (preview && def->id == DF_DLG_ID_EXTRA_CANVAS) def->height = (int16_t)calc_extra_canvas_height();
	}

	const ui_dialog_desc desc = {
		.title = spec->title,
		.size = {spec->width > 0.0f ? spec->width : 420.0f, 0.0f},
		.flags = UI_DIALOG_MODAL | UI_DIALOG_DRAWN_CAPTION,
	};

	const dd_status st = ui_dialog_show(w, &state.generic.view, generic_dialog_fn, NULL, &desc);
	if (st != DD_OK)
	{
		state.generic_fn = NULL;
		state.generic_ctx = NULL;
		state.multiline_text = (dd_slice_u8){0};
		state.extra_count = 0;
		return st;
	}

	state.generic_open = true;
	stack_push(&state.generic.view, spec->shows_work);

	ui_show(&state.generic.view, DF_DLG_ID_ICON, spec->icon != 0);
	ui_show(&state.generic.view, DF_DLG_ID_TEXT, spec->text.len > 0);
	ui_show(&state.generic.view, DF_DLG_ID_INPUT,
	        multiline || (spec->form_fields != NULL && spec->form_field_count > 0));
	ui_show(&state.generic.view, DF_DLG_ID_EXTRA_CANVAS, state.extra_count > 0);
	ui_show(&state.generic.view, DF_DLG_ID_CAPTIONS, preview);
	if (multiline && spec->suggestions.len)
	{
		df_generic_dialog_block* b = &state.generic;
		size_t at = 0;
		dd_string word;
		while (b->words.count < sizeof b->word / sizeof b->word[0] && next_word(spec->suggestions, &at, &word))
		{
			uint32_t i = 0;
			while (i < b->words.count && !df_text_ieq(word, df_cs(b->word[i].text))) ++i;
			if (i != b->words.count || word.len >= sizeof b->word[i].text) continue;
			df_text_copy(dd_slice_of(b->word[i].text, sizeof b->word[i].text), word);
			++b->words.count;
		}
		ui_show(&b->view, DF_DLG_ID_SUGGESTIONS, b->words.count != 0);
		sync_words();
	}

	if (state.extra_count > 0)
	{
		state.generic.extra_canvas.wants = UI_CANVAS_POINTER;
		ui_update(&state.generic.view, DF_DLG_ID_EXTRA_CANVAS);
	}

	bool focus_input = multiline;
	if (spec->form_fields != NULL && spec->form_field_count > 0 && spec->form_struct != NULL)
	{
		const size_t data_size = calc_form_data_size(spec->form_fields, spec->form_field_count);
		const ui_form form = {
			.fields = spec->form_fields,
			.field_count = spec->form_field_count,
			.generation = 1,
			.data = dd_slice_of(spec->form_struct, data_size),
		};
		const dd_status bind_st = ui_bind_form(&state.generic.view, DF_DLG_ID_INPUT, form);
		if (bind_st != DD_OK)
		{
			df_log(df_cs("dialog form binding"), dd_status_name(bind_st));
		}
		else
		{
			for (uint32_t i = 0; i < form.field_count; ++i)
			{
				const ui_form_field* field = &form.fields[i];
				if (field->type == UI_TYPE_CHARS && (field->flags & (UI_FORM_DISABLED | UI_FORM_READ_ONLY)) == 0)
				{
					state.generic.form.focus = i + 1;
					focus_input = true;
					break;
				}
			}
		}
	}

	const uint32_t escape_index = generic_escape_button();
	uint32_t primary = DF_DLG_ID_BTN_0;
	for (uint32_t i = 0; i < 4; ++i)
	{
		for (size_t k = 0; k < sizeof state.generic_def / sizeof state.generic_def[0]; ++k)
		{
			if (state.generic_def[k].id == DF_DLG_ID_BTN_0 + i)
			{
				state.generic_def[k].text = dd_string_cstr(state.generic.btn_buf[i]);
				break;
			}
		}
		if (i < state.generic_button_count && state.generic_buttons[i] == state.generic_default_button)
		{
			state.generic.btn[i].control.flags |= UI_PRIMARY;
			primary = DF_DLG_ID_BTN_0 + i;
		}
		else
		{
			state.generic.btn[i].control.flags &= ~(uint32_t)UI_PRIMARY;
		}
		if (i == escape_index)
		{
			state.generic.btn[i].control.flags |= UI_CANCEL;
		}
		else
		{
			state.generic.btn[i].control.flags &= ~(uint32_t)UI_CANCEL;
		}
		ui_show(&state.generic.view, DF_DLG_ID_BTN_0 + i, i < state.generic_button_count);
	}

	ui_update_view(&state.generic.view);
	(void)ui_focus(&state.generic.view, focus_input ? DF_DLG_ID_INPUT : primary);
	return DD_OK;
}

dd_status df_dialog_show_ex(const df_dialog_spec* spec, df_dialog_extra_list extras, df_dialog_fn* fn, void* ctx)
{
	return dialog_show_ex_in_window(dialog_window(), spec, extras, fn, ctx);
}

dd_status df_dialog_show_in_window_for_test(ui_window* w, const df_dialog_spec* spec, df_dialog_fn* fn, void* ctx)
{
	return dialog_show_ex_in_window(w, spec, (df_dialog_extra_list){NULL, 0}, fn, ctx);
}

dd_status df_dialog_show(const df_dialog_spec* spec, df_dialog_fn* fn, void* ctx)
{
	return df_dialog_show_ex(spec, (df_dialog_extra_list){NULL, 0}, fn, ctx);
}

dd_status df_dialog_message(uint32_t icon, dd_string title, dd_string text, df_dialog_fn* fn, void* ctx)
{
	const df_dialog_spec spec = {
		.title = title,
		.icon = icon,
		.text = text,
		.buttons = {DF_DIALOG_OK, 0, 0, 0},
		.button_text = {df_tt(DF_T_BUTTON_CLOSE)},
		.default_button = DF_DIALOG_OK,
		.width = 420.0f,
	};
	return df_dialog_show(&spec, fn, ctx);
}

void df_dialog_confirm_cancel(dd_string operation, df_dialog_fn* fn, void* ctx)
{
	char msg[DF_LINE_CAP];
	const df_dialog_spec spec = {
		.title = df_tt(DF_T_CANCEL_OPERATION_TITLE),
		.icon = DF_ICON_QUESTION,
		.text = df_format1(df_tt(DF_T_CANCEL_OPERATION_FMT), operation, dd_slice_of(msg, sizeof msg)),
		.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL},
		.button_text = {df_tt(DF_T_BUTTON_CANCEL_OPERATION), df_tt(DF_T_BUTTON_KEEP_RUNNING)},
		.default_button = DF_DIALOG_OK,
		.width = 420.0f,
	};
	const dd_status status = df_dialog_show(&spec, fn, ctx);
	if (status != DD_OK)
	{
		df_log(spec.title, dd_status_name(status));
		if (fn) fn(ctx, DF_DIALOG_CANCEL);
	}
}

dd_status df_dialog_confirm(uint32_t icon, dd_string title, dd_string text, dd_string ok_text, df_dialog_fn* fn,
                            void* ctx)
{
	const df_dialog_spec spec = {
		.title = title,
		.icon = icon,
		.text = text,
		.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0, 0},
		.button_text = {ok_text.len > 0 ? ok_text : df_tt(DF_T_BUTTON_OK), df_tt(DF_T_BUTTON_CANCEL)},
		.default_button = DF_DIALOG_OK,
		.width = 420.0f,
	};
	return df_dialog_show(&spec, fn, ctx);
}

dd_status df_dialog_status_show(uint32_t icon, dd_string text, bool can_cancel, df_dialog_fn* on_cancel, void* ctx)
{
	ui_window* const w = dialog_window();
	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}

	if (state.status_open)
	{
		state.status_fn = NULL;
		state.status_ctx = NULL;
		state.status_open = false;
		stack_remove(&state.status.view);
		ui_view_close(&state.status.view);
	}

	memset(&state.status, 0, sizeof state.status);
	state.status.view.def = df_status_dialog_def;
	state.status.view.count = (uint32_t)(sizeof df_status_dialog_def / sizeof df_status_dialog_def[0]);
	state.status.view.size = (uint32_t)sizeof state.status;
	state.status.view.name = df_cs("status_dialog");

	state.status.icon.icon = icon;
	df_text_copy(dd_slice_of(state.status.text_buf, sizeof state.status.text_buf), text);
	state.status.progress.indeterminate = 1;
	df_text_copy(dd_slice_of(state.status.cancel_buf, sizeof state.status.cancel_buf), df_tt(DF_T_BUTTON_CANCEL));

	state.status_can_cancel = can_cancel;
	state.status_cancelled = false;
	state.status_fn = on_cancel;
	state.status_ctx = ctx;

	const ui_dialog_desc desc = {
		.title = text,
		.size = {380.0f, 0.0f},
		.flags = UI_DIALOG_MODAL | UI_DIALOG_DRAWN_CAPTION,
	};

	const dd_status st = ui_dialog_show(w, &state.status.view, status_dialog_fn, NULL, &desc);
	if (st != DD_OK)
	{
		state.status_fn = NULL;
		state.status_ctx = NULL;
		return st;
	}

	state.status_open = true;
	stack_push(&state.status.view, true);

	ui_show(&state.status.view, DF_STATUS_ID_ICON, icon != 0);
	ui_show(&state.status.view, DF_STATUS_ID_CANCEL, can_cancel);
	ui_update_view(&state.status.view);
	(void)ui_focus(&state.status.view, can_cancel ? DF_STATUS_ID_CANCEL : DF_STATUS_ID_CLOSE);
	return DD_OK;
}

void df_dialog_status_update(dd_string text, int64_t done, int64_t total)
{
	if (!state.status_open)
	{
		return;
	}
	if (text.len > 0)
	{
		df_text_copy(dd_slice_of(state.status.text_buf, sizeof state.status.text_buf), text);
		ui_update(&state.status.view, DF_STATUS_ID_TEXT);
	}
	if (total > 0)
	{
		state.status.progress.indeterminate = 0;
		state.status.progress.value = (double)df_mul_div(1000, done, total);
	}
	else
	{
		state.status.progress.indeterminate = 1;
		state.status.progress.value = 0.0;
	}
	ui_update(&state.status.view, DF_STATUS_ID_PROGRESS);
}

void df_dialog_status_close(void)
{
	if (!state.status_open)
	{
		return;
	}
	state.status_fn = NULL;
	state.status_ctx = NULL;
	state.status_cancelled = false;
	state.status_open = false;
	stack_remove(&state.status.view);
	ui_view_close(&state.status.view);
}

void df_dialog_status_forget_context(void* ctx)
{
	if (state.status_ctx == ctx)
	{
		state.status_fn = NULL;
		state.status_ctx = NULL;
	}
}

/* ---- Agent and inspection helpers ---------------------------------------------------------------------------- */

bool df_dialog_is_open(void)
{
	return state.stack_count > 0;
}

ui_view* df_dialog_current(void)
{
	if (state.stack_count == 0)
	{
		return NULL;
	}
	return state.stack[state.stack_count - 1].view;
}

uint64_t df_dialog_generation(void)
{
	return state.generation;
}

bool df_dialog_shows_work(void)
{
	if (state.stack_count == 0)
	{
		return false;
	}
	return state.stack[state.stack_count - 1].shows_work;
}

void df_dialog_track(ui_view* view, bool shows_work)
{
	if (view != NULL)
	{
		stack_push(view, shows_work);
	}
}

void df_dialog_untrack(ui_view* view)
{
	if (view != NULL)
	{
		stack_remove(view);
	}
}

void df_dialog_reset(void)
{
	if (state.generic_open)
	{
		ui_view_close(&state.generic.view);
	}
	if (state.status_open)
	{
		ui_view_close(&state.status.view);
	}
	memset(&state, 0, sizeof state);
}

draw_simple_transform df_before_after_preview_destination_transform(draw_simple_transform source_transform)
{
	if (source_transform == DRAW_SIMPLE_ROT_90)
	{
		return DRAW_SIMPLE_ROT_270;
	}
	if (source_transform == DRAW_SIMPLE_ROT_270)
	{
		return DRAW_SIMPLE_ROT_90;
	}
	return source_transform;
}
