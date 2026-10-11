// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The tracker monitor as panels of the media stack: the module's position and the pattern under the
// playhead in a grid, centred in its panel and scrolling smoothly through a bar with the patterns either side of
// it, whose channel header and row numbers stay in view, each channel's level, mute and solo, its empty channels
// left out; and the sample and instrument banks in common tables below the selection panel.

#include "ui_tracker.h"

#include "app.h"
#include "app_command_ids.h"
#include "app_commands.h"
#include "app_icons.h"
#include "app_text.h"
#include "model_display.h"
#include "ui_music.h"
#include "ui_view.h"

#include "libdesktop/text/compare.h"

#include <math.h>
#include <stdio.h>

enum
{
	DF_TRACKER_NATURAL_ROWS = 21,
	DF_TRACKER_PANEL_ROWS = 33,
	DF_TRACKER_MAX_ROWS = 126
};

static const float DF_TRACKER_SILENCED_ALPHA = 0.45f;
static const char DF_TRACKER_TEMPLATE_CELL[] = "C-5 01 v64 C20";

static bool trk_rect_empty(ld_rect r)
{
	return r.right <= r.left || r.bottom <= r.top;
}

static bool trk_rect_contains(ld_rect r, ld_point pt)
{
	return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
}

static ld_rect trk_rect_offset(ld_rect r, int32_t dx, int32_t dy)
{
	return (ld_rect){r.left + dx, r.top + dy, r.right + dx, r.bottom + dy};
}

static ld_rect trk_rect_inflate(ld_rect r, int32_t dx, int32_t dy)
{
	return (ld_rect){r.left - dx, r.top - dy, r.right + dx, r.bottom + dy};
}

static ld_rectf trk_rect_to_dips(const df_tracker_monitor_state* s, ld_rect r)
{
	const float scale = s->layout_scale > 0.0f ? s->layout_scale : 1.0f;
	return (ld_rectf){(float)(r.left - s->bounds.left) / scale, (float)(r.top - s->bounds.top) / scale,
	                  (float)(r.right - r.left) / scale, (float)(r.bottom - r.top) / scale};
}

static size_t split_cell_fields(dd_string cell, dd_string out_fields[8])
{
	size_t count = 0;
	size_t start = 0;
	while (start < cell.len && count < 8)
	{
		size_t stop = start;
		while (stop < cell.len && cell.p[stop] != (uint8_t)' ')
		{
			stop++;
		}
		if (stop > start)
		{
			out_fields[count++] = dd_string_make(cell.p + start, stop - start);
		}
		start = stop + 1;
	}
	return count;
}

static bool is_empty_field(dd_string field)
{
	for (size_t i = 0; i < field.len; ++i)
	{
		if (field.p[i] != (uint8_t)'.')
		{
			return false;
		}
	}
	return true;
}

dd_string df_tracker_cell_text(dd_string cell, df_tracker_cell_detail detail, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	dd_string fields[8];
	const size_t n = split_cell_fields(cell, fields);
	if (n == 0)
	{
		return df_text_copy(out, cell);
	}

	dd_string kept[8];
	size_t kept_count = 0;
	switch (detail)
	{
	case DF_TRACKER_CELL_NOTE: kept[kept_count++] = fields[0]; break;
	case DF_TRACKER_CELL_INSTRUMENT:
	{
		const size_t lim = n < 2 ? n : 2;
		for (size_t i = 0; i < lim; ++i)
		{
			kept[kept_count++] = fields[i];
		}
		break;
	}
	case DF_TRACKER_CELL_EFFECT:
	{
		const size_t lim = n < 2 ? n : 2;
		for (size_t i = 0; i < lim; ++i)
		{
			kept[kept_count++] = fields[i];
		}
		if (n > 2)
		{
			kept[kept_count++] = fields[n - 1];
		}
		break;
	}
	case DF_TRACKER_CELL_FULL:
		for (size_t i = 0; i < n; ++i)
		{
			kept[kept_count++] = fields[i];
		}
		break;
	}

	out.p[0] = 0;
	dd_string res = dd_string_make(out.p, 0);
	for (size_t i = 0; i < kept_count; ++i)
	{
		if (i > 0)
		{
			res = df_text_append(out, df_cs(" "));
		}
		res = df_text_append(out, kept[i]);
	}
	return res;
}

dd_string df_tracker_note_name(int32_t note, dd_slice_u8 out)
{
	static const char* const names[12] = {"C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"};
	if (out.len == 0 || note < 1 || note > DF_TRACKER_HIGHEST_NOTE)
	{
		if (out.len > 0)
		{
			out.p[0] = 0;
		}
		return dd_string_make(NULL, 0);
	}
	char buf[16];
	snprintf(buf, sizeof buf, "%s%" PRId32, names[(size_t)(note - 1) % 12], (note - 1) / 12);
	return df_text_copy(out, dd_string_cstr(buf));
}

dd_string df_tracker_note_range(const df_tracker_bank_use* use, dd_slice_u8 out)
{
	if (out.len == 0 || use == NULL || use->notes == 0)
	{
		if (out.len > 0)
		{
			out.p[0] = 0;
		}
		return dd_string_make(NULL, 0);
	}
	char lo[16];
	const dd_string lo_s = df_tracker_note_name(use->lowest, dd_slice_u8_make((uint8_t*)lo, sizeof lo));
	if (use->lowest == use->highest)
	{
		return df_text_copy(out, lo_s);
	}
	char hi[16];
	const dd_string hi_s = df_tracker_note_name(use->highest, dd_slice_u8_make((uint8_t*)hi, sizeof hi));
	char buf[40];
	snprintf(buf, sizeof buf, "%.*s\xE2\x80\x93%.*s", (int)lo_s.len, (const char*)lo_s.p, (int)hi_s.len,
	         (const char*)hi_s.p);
	return df_text_copy(out, dd_string_cstr(buf));
}

df_tracker_grid_fit df_tracker_fit_grid(dd_string cell, int32_t channels, double width, double char_width)
{
	df_tracker_grid_fit fit;
	fit.detail = DF_TRACKER_CELL_FULL;
	fit.cell_chars = 0;
	fit.visible_channels = 0;
	if (channels <= 0 || char_width <= 0.0 || width <= 0.0)
	{
		return fit;
	}

	const df_tracker_cell_detail order[4] = {DF_TRACKER_CELL_FULL, DF_TRACKER_CELL_EFFECT, DF_TRACKER_CELL_INSTRUMENT,
	                                         DF_TRACKER_CELL_NOTE};
	for (int i = 0; i < 4; ++i)
	{
		char buf[64];
		const dd_string s = df_tracker_cell_text(cell, order[i], dd_slice_u8_make((uint8_t*)buf, sizeof buf));
		fit.detail = order[i];
		fit.cell_chars = (int32_t)s.len;

		const double shown = (width + char_width) / ((double)(fit.cell_chars + 1) * char_width);
		const int32_t limit = df_min_i32(channels, DF_TRACKER_MAX_VISIBLE_CHANNELS);
		fit.visible_channels = shown >= (double)limit ? limit : (int32_t)shown;
		if (fit.visible_channels == limit)
		{
			break;
		}
	}
	return fit;
}

static dd_string tracker_cell_sample(const df_tracker_monitor_state* s)
{
	if (s->details != NULL && s->details->cell.len > 0)
	{
		return s->details->cell;
	}
	return df_cs(DF_TRACKER_TEMPLATE_CELL);
}

static void choose_channels(df_tracker_monitor_state* s)
{
	int32_t count = 0;
	if (s->details != NULL && s->details->channels.count > 0)
	{
		count = (int32_t)s->details->channels.count;
	}
	else if (s->pattern != NULL)
	{
		count = s->pattern->channels;
	}
	if (count > DF_TRACKER_MAX_CHANNELS)
	{
		count = DF_TRACKER_MAX_CHANNELS;
	}

	s->channel_count = 0;
	for (int32_t c = 0; c < count; ++c)
	{
		bool empty = false;
		if (s->details != NULL && (size_t)c < s->details->empty_channels.count)
		{
			const uint8_t* ep = (const uint8_t*)df_array_at(&s->details->empty_channels, (size_t)c);
			empty = (*ep != 0);
		}
		if (!empty)
		{
			s->channels[s->channel_count++] = c;
		}
	}
	if (s->channel_count == 0)
	{
		for (int32_t c = 0; c < count; ++c)
		{
			s->channels[s->channel_count++] = c;
		}
	}
}

static int32_t channel_at(const df_tracker_monitor_state* s, int32_t shown)
{
	return (shown >= 0 && shown < s->channel_count) ? s->channels[shown] : shown;
}

static int32_t pattern_rows(const df_tracker_monitor_state* s)
{
	return s->pattern != NULL ? s->pattern->rows : 64;
}

static int32_t first_channel(const df_tracker_monitor_state* s)
{
	const int32_t fc = s->display != NULL ? s->display->tracker_first_channel : 0;
	const int32_t max_fc = df_max_i32(0, s->channel_count - s->fit.visible_channels);
	return df_clamp_i32(fc, 0, max_fc);
}

typedef struct tracker_frame_heights
{
	int32_t pad;
	int32_t status;
	int32_t header;
	int32_t gap;
	int32_t follow;
	int32_t arrow;
	int32_t toggle;
	bool stacked_toggles;
} tracker_frame_heights;

static int32_t frame_height(tracker_frame_heights f)
{
	return f.pad * 2 + f.status + f.gap * 3 + f.header;
}

static tracker_frame_heights measure_frame(df_tracker_monitor_state* s, draw_text_cache* text, float scale,
                                           int32_t width, bool compact)
{
	tracker_frame_heights f;
	memset(&f, 0, sizeof f);
	s->font_scale = scale;
	f.pad = df_px(compact ? 2.0 : (double)DF_MONITOR_PANEL_PADDING, (double)scale);
	f.gap = df_max_i32(1, df_px(compact ? 2.0 : 4.0, (double)scale));

	const draw_font code_font = df_monitor_font_code(text, scale);
	s->line_height = df_monitor_line_height(text, code_font);
	s->row_height = s->line_height + df_max_i32(1, df_px(2.0, (double)scale));

	char zeros[65];
	memset(zeros, '0', 64);
	zeros[64] = 0;
	const int32_t w64 = df_monitor_measure_text(text, code_font, DRAW_TEXT_SINGLE_LINE, dd_string_cstr(zeros), 100000)
	                        .width;
	s->char_width = w64 > 0 ? (double)w64 / 64.0 : 8.0 * (double)scale;
	f.status = s->line_height + df_px(6.0, (double)scale);

	const int32_t digits = pattern_rows(s) > 256 ? 3 : 2;
	s->numbers_width = (int32_t)ceil(s->char_width * (double)(digits + 1));
	const int32_t channels_width = df_max_i32(0, width - f.pad * 2 - s->numbers_width);
	s->fit = df_tracker_fit_grid(tracker_cell_sample(s), s->channel_count, (double)channels_width, s->char_width);

	if (!s->has_controls)
	{
		f.header = s->line_height;
		return f;
	}

	const draw_font dlg_font = df_monitor_font_dialog(text, scale);
	f.status = df_max_i32(f.status, df_monitor_line_height(text, dlg_font) + f.gap);
	f.follow = df_monitor_measure_text(text, dlg_font, DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_TRACKER_FOLLOW), 10000).width +
	           f.gap * 2;
	if (s->fit.visible_channels < s->channel_count)
	{
		f.arrow = f.status + f.gap;
	}
	f.toggle = df_max_i32(df_px(16.0, (double)scale), df_monitor_line_height(text, df_monitor_font_icon(text, scale)));
	f.stacked_toggles = (double)s->fit.cell_chars * s->char_width < (double)(f.toggle * 2 + f.gap);
	f.header = s->line_height + (f.gap + f.toggle) * (f.stacked_toggles ? 2 : 1);
	return f;
}

static bool frame_fits(const df_tracker_monitor_state* s, tracker_frame_heights f, int32_t width, int32_t height)
{
	const int32_t controls = f.follow + (f.arrow > 0 ? f.arrow * 2 + f.gap * 2 : 0);
	return height >= frame_height(f) + s->row_height && width >= f.pad * 2 + controls &&
	       (s->channel_count == 0 || s->fit.visible_channels > 0);
}

static int32_t tracker_width(const df_tracker_monitor_state* s, int32_t width, float scale)
{
	if (!s->has_controls)
	{
		return width;
	}
	const int32_t extra = df_max_i32(0, s->channel_count - 4);
	return df_min_i32(width, df_px(640.0 + 140.0 * (double)extra, (double)scale));
}

static ld_rect arrange_tracker(df_tracker_monitor_state* s, draw_text_cache* text, float scale, ld_rect r)
{
	s->bounds = r;
	s->layout_scale = scale;
	const int32_t width = tracker_width(s, r.right - r.left, scale);
	r.left += (r.right - r.left - width) / 2;
	r.right = r.left + width;
	const int32_t height = r.bottom - r.top;
	tracker_frame_heights f = measure_frame(s, text, scale, width, false);
	if (!frame_fits(s, f, width, height))
	{
		f = measure_frame(s, text, scale, width, true);
	}
	if (s->has_controls)
	{
		const int32_t rows = df_min_i32(DF_TRACKER_PANEL_ROWS, (height - frame_height(f)) / s->row_height);
		if (rows > 0)
		{
			const int32_t panel_height = frame_height(f) + rows * s->row_height;
			r.top += (height - panel_height) / 2;
			r.bottom = r.top + panel_height;
		}
	}
	s->follow = (ld_rect){0, 0, 0, 0};
	s->previous_channels = (ld_rect){0, 0, 0, 0};
	s->next_channels = (ld_rect){0, 0, 0, 0};
	s->too_small = !frame_fits(s, f, width, height);
	if (s->too_small)
	{
		s->status = s->header = s->grid = (ld_rect){0};
		s->visible_header_count = s->visible_toggle_count = s->rows_visible = 0;
		s->pressed = false;
		s->canvas.cursor = UI_CURSOR_ARROW;
		return r;
	}
	const ld_rect inner = trk_rect_inflate(r, -f.pad, -f.pad);
	s->status = (ld_rect){inner.left, inner.top, inner.right, inner.top + f.status};

	if (s->has_controls)
	{
		s->follow = (ld_rect){s->status.right - f.follow, s->status.top, s->status.right, s->status.bottom};

		if (f.arrow > 0)
		{
			s->next_channels = (ld_rect){s->follow.left - f.gap - f.arrow, s->status.top, s->follow.left - f.gap,
			                             s->status.bottom};
			s->previous_channels = trk_rect_offset(s->next_channels, -(f.arrow + f.gap), 0);
		}
	}

	s->header = (ld_rect){inner.left, s->status.bottom + f.gap * 2, inner.right,
	                      s->status.bottom + f.gap * 2 + f.header};
	const int32_t grid_top = s->header.bottom + f.gap;
	s->rows_visible = df_min_i32(DF_TRACKER_MAX_ROWS, (inner.bottom - grid_top) / s->row_height);
	s->grid = (ld_rect){inner.left, grid_top, inner.right, grid_top + s->rows_visible * s->row_height};

	const double column = (double)(s->fit.cell_chars + 1) * s->char_width;
	const int32_t inner_w = inner.right - inner.left;
	const int32_t table_w = df_min_i32(inner_w,
	                                   s->numbers_width +
	                                       (int32_t)ceil((double)s->fit.visible_channels * column - s->char_width));
	const int32_t table_left = inner.left + df_max_i32(0, (inner_w - table_w) / 2);
	s->header.left = table_left;
	s->grid.left = table_left;
	s->header.right = table_left + table_w;
	s->grid.right = table_left + table_w;
	s->band_pad = df_min_i32(df_round_i32(s->char_width / 2.0), table_left - inner.left);

	const int32_t vis = s->fit.visible_channels;
	s->visible_header_count = vis;
	s->visible_toggle_count = s->has_controls ? vis : 0;

	const int32_t tog = f.toggle;
	const int32_t left = table_left + s->numbers_width;

	for (int32_t c = 0; c < vis; ++c)
	{
		const int32_t x0 = left + df_round_i32((double)c * column);
		const int32_t x1 = left + df_round_i32((double)c * column + (double)s->fit.cell_chars * s->char_width);
		s->headers[c] = (ld_rect){x0, s->header.top, x1, s->header.bottom};
		if (!s->has_controls)
		{
			continue;
		}
		const int32_t top = s->header.top + s->line_height + f.gap;
		if (f.stacked_toggles)
		{
			s->mutes[c] = (ld_rect){x0, top, x1, top + tog};
			s->solos[c] = (ld_rect){x0, top + tog + f.gap, x1, top + tog * 2 + f.gap};
		}
		else
		{
			const int32_t mid = (x0 + x1) / 2;
			s->mutes[c] = (ld_rect){x0, top, mid - f.gap / 2, top + tog};
			s->solos[c] = (ld_rect){mid + (f.gap + 1) / 2, top, x1, top + tog};
		}
	}
	return r;
}

static int32_t tracker_top_row(const df_tracker_monitor_state* s, int32_t playing)
{
	const int32_t half = s->rows_visible / 2;
	const bool follow = s->display != NULL ? s->display->tracker_follow : true;
	if (follow && playing >= 0)
	{
		return playing - half;
	}
	const int32_t cur = s->display != NULL ? s->display->tracker_top_row : 0;
	return df_clamp_i32(cur, -half, df_max_i32(-half, pattern_rows(s) - 1 - half));
}

static void observe_tracker(df_tracker_monitor_state* s, const df_tracker_frame_state* frame, bool has_frame)
{
	const df_tracker_tune_details* current = (s->display != NULL && s->display->tracker != NULL)
	                                             ? df_tracker_tune_render_details(s->display->tracker)
	                                             : NULL;
	if (current != NULL && s->details == NULL && s->has_controls)
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_VIEW_LAYOUT);
	}
	const int32_t pat_ch = s->pattern != NULL ? s->pattern->channels : 0;
	const bool changed = current != s->details;
	if (changed)
	{
		df_tracker_tune_details_release(s->details);
		s->details = current;
	}
	else
	{
		df_tracker_tune_details_release(current);
	}

	if (has_frame && frame->pattern != NULL && frame->pattern != s->pattern)
	{
		df_tracker_pattern_release(s->pattern);
		s->pattern = df_tracker_pattern_retain(frame->pattern);
	}

	const int32_t new_pat_ch = s->pattern != NULL ? s->pattern->channels : 0;
	if (changed || new_pat_ch != pat_ch)
	{
		choose_channels(s);
	}
}

void df_tracker_monitor_init(df_tracker_monitor_state* s, struct df_display_state* display, bool has_controls)
{
	memset(s, 0, sizeof *s);
	s->canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_WHEEL | UI_CANVAS_KEYS | UI_CANVAS_STEP |
	                  UI_CANVAS_SNAPSHOT;
	s->canvas.cursor = UI_CURSOR_ARROW;
	s->display = display;
	s->has_controls = has_controls;
	s->char_width = 8.0;
	s->drawn_time = -1.0;
	s->drawn_position = -1.0;

	if (display != NULL && display->tracker != NULL)
	{
		s->details = df_tracker_tune_render_details(display->tracker);
		choose_channels(s);
	}
}

void df_tracker_monitor_destroy(df_tracker_monitor_state* s)
{
	if (s == NULL)
	{
		return;
	}
	df_tracker_tune_details_release(s->details);
	s->details = NULL;
	df_tracker_pattern_release(s->pattern);
	s->pattern = NULL;
}

int32_t df_tracker_monitor_measure_height(df_tracker_monitor_state* s, draw_text_cache* text, float scale,
                                          int32_t width_limit)
{
	if (s == NULL)
	{
		return 0;
	}
	const tracker_frame_heights f = measure_frame(s, text, scale, tracker_width(s, width_limit, scale), false);
	return frame_height(f) + (s->has_controls ? DF_TRACKER_PANEL_ROWS : DF_TRACKER_NATURAL_ROWS) * s->row_height;
}

void df_tracker_monitor_paint(df_tracker_monitor_state* s, ui_view* view, const ui_paint_event* p)
{
	if (s == NULL || p == NULL || p->rec == NULL)
	{
		return;
	}
	(void)view;

	if (s->display != NULL)
	{
		df_display_state_update_for_present(s->display, df_view_state_instance(), p->now);
	}

	const float scale = p->scale > 0.0f ? p->scale : 1.0f;
	const double position = s->display != NULL ? df_display_state_playback_position(s->display, p->now) : 0.0;
	const uint64_t revision = (s->display != NULL && s->display->tracker != NULL)
	                              ? df_tracker_tune_render_revision(s->display->tracker)
	                              : 0;

	df_tracker_frame_state frame;
	df_tracker_frame_state_init(&frame);
	const bool has_frame = s->display != NULL && s->display->tracker != NULL &&
	                       df_tracker_tune_render_frame_at(s->display->tracker, position, &frame);
	observe_tracker(s, &frame, has_frame);
	const ld_rect panel = arrange_tracker(s, p->text, scale, p->pixels);

	s->drawn_time = p->now;
	s->drawn_position = position;
	s->drawn_revision = revision;

	df_monitor_colors colors;
	df_monitor_colors_resolve(df_ui_app() != NULL ? df_ui_app()->theme : NULL, &colors);
	df_monitor_draw_panel(p, panel, &colors, 1.0f);
	if (s->too_small)
	{
		df_tracker_frame_state_free(&frame);
		return;
	}

	draw_list_clip_push(p->rec, panel);

	const draw_font code_font = df_monitor_font_code(p->text, s->font_scale);
	const draw_font dlg_font = df_monitor_font_dialog(p->text, s->font_scale);
	const draw_font icon_font = df_monitor_font_icon(p->text, s->font_scale);
	const int32_t radius = df_px(3.0, (double)s->font_scale);
	const int32_t pad2 = df_px(4.0, (double)s->font_scale);
	const draw_highlight_view no_hl = {NULL, 0};

	const df_tracker_channel_mix* mix = s->display != NULL ? &s->display->tracker_mix : NULL;
	const int32_t channels = s->channel_count;
	const int32_t first = first_channel(s);

	/* Status line. */
	{
		const int32_t text_right = !trk_rect_empty(s->previous_channels) ? s->previous_channels.left
		                           : !trk_rect_empty(s->follow)          ? s->follow.left
		                                                                 : s->status.right;
		const int32_t room = text_right - pad2 - s->status.left;
		char status_buf[256];
		dd_string status_str = df_tt(DF_T_LOADING);

		if (s->details != NULL && has_frame)
		{
			const int32_t orders = df_max_i32(1, (int32_t)s->details->orders.count);
			const int32_t pat_idx = frame.pattern != NULL ? frame.pattern->index : 0;
			const dd_string pat_lbl = df_tt(DF_T_TRACKER_PATTERN);
			const dd_string row_lbl = df_tt(DF_T_TRACKER_ROW);
			const dd_string spd_lbl = df_tt(DF_T_TRACKER_SPEED);

			char parts[5][64];
			snprintf(parts[0], sizeof parts[0], "%02X/%02X", (uint32_t)frame.order, (uint32_t)(orders - 1));
			snprintf(parts[1], sizeof parts[1], "%.*s %02X", (int)pat_lbl.len, (const char*)pat_lbl.p,
			         (uint32_t)pat_idx);
			snprintf(parts[2], sizeof parts[2], "%.*s %02X", (int)row_lbl.len, (const char*)row_lbl.p,
			         (uint32_t)frame.row);
			snprintf(parts[3], sizeof parts[3], "%.0f BPM", frame.tempo);
			snprintf(parts[4], sizeof parts[4], "%.*s %" PRId32, (int)spd_lbl.len, (const char*)spd_lbl.p, frame.speed);

			bool shown[5] = {true, true, true, true, true};
			const int drop_order[4] = {4, 0, 3, 1};

			for (int step = 0; step < 5; ++step)
			{
				status_buf[0] = 0;
				const dd_slice_u8 sslice = dd_slice_u8_make((uint8_t*)status_buf, sizeof status_buf);
				for (int i = 0; i < 5; ++i)
				{
					if (!shown[i])
					{
						continue;
					}
					if (status_buf[0] != 0)
					{
						status_str = df_text_append(sslice, df_cs("  \xC2\xB7  "));
					}
					status_str = df_text_append(sslice, dd_string_cstr(parts[i]));
				}
				if (step == 4 ||
				    df_monitor_measure_text(p->text, code_font, DRAW_TEXT_SINGLE_LINE, status_str, 100000).width <=
				        room)
				{
					break;
				}
				shown[drop_order[step]] = false;
			}
		}

		if (room > 0 &&
		    df_monitor_measure_text(p->text, code_font, DRAW_TEXT_SINGLE_LINE, status_str, 100000).width <= room)
		{
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, status_str,
			                     (ld_rect){s->status.left, s->status.top, text_right - pad2, s->status.bottom},
			                     colors.text, no_hl);
		}

		if (!trk_rect_empty(s->previous_channels))
		{
			const draw_color raised = df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f);
			draw_list_fill_rounded_rect(p->rec, s->previous_channels, radius, raised);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs("<"), s->previous_channels,
			                     first > 0 ? colors.text : colors.text_faint, no_hl);
			draw_list_fill_rounded_rect(p->rec, s->next_channels, radius, raised);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(">"), s->next_channels,
			                     first + s->fit.visible_channels < channels ? colors.text : colors.text_faint, no_hl);
		}

		if (!trk_rect_empty(s->follow))
		{
			const bool lit = s->display == NULL || s->display->tracker_follow;
			draw_list_fill_rounded_rect(p->rec, s->follow, radius,
			                            lit ? colors.accent : df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f));
			df_monitor_draw_text(p, dlg_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_tt(DF_T_TRACKER_FOLLOW), s->follow,
			                     lit ? colors.text : colors.text_muted, no_hl);
		}
	}

	const double column = (double)(s->fit.cell_chars + 1) * s->char_width;
	const int32_t grid_left = s->grid.left + s->numbers_width;

	/* Parting lines between channels. */
	for (int32_t i = 1; i < s->visible_header_count; ++i)
	{
		const int32_t x = grid_left + df_round_i32((double)i * column - s->char_width / 2.0);
		draw_list_fill_rect(p->rec, (ld_rect){x, s->header.top, x + 1, s->grid.bottom},
		                    df_monitor_shade_color(DF_MONITOR_LINE, 1.0f));
	}

	/* Channel headers: level bar, number, mute, solo. */
	for (int32_t i = 0; i < s->visible_header_count; ++i)
	{
		const int32_t ch = channel_at(s, first + i);
		const bool silent = mix != NULL && df_tracker_channel_mix_is_silent(mix, ch);
		const float a = silent ? DF_TRACKER_SILENCED_ALPHA : 1.0f;
		const ld_rect h = s->headers[i];
		const ld_rect level_r = {h.left, h.top, h.right, h.top + s->line_height};
		float level = 0.0f;
		if ((size_t)ch < frame.levels.count)
		{
			const float* lp = (const float*)df_array_at(&frame.levels, (size_t)ch);
			level = df_clamp_f32(*lp, 0.0f, 1.0f);
		}

		draw_list_fill_rounded_rect(p->rec, level_r, radius, df_monitor_shade_color(DF_MONITOR_RAISED, a * 0.6f));
		if (level > 0.0f)
		{
			const int32_t lw = df_round_i32((double)(level_r.right - level_r.left) * (double)level);
			if (lw > 0)
			{
				draw_list_fill_rounded_rect(p->rec,
				                            (ld_rect){level_r.left, level_r.top, level_r.left + lw, level_r.bottom},
				                            radius, draw_color_with_alpha(colors.green, a * 0.75f));
			}
		}

		char ch_num[16];
		snprintf(ch_num, sizeof ch_num, "%" PRId32, ch + 1);
		df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, dd_string_cstr(ch_num), level_r,
		                     draw_color_with_alpha(colors.text, a), no_hl);

		if (i < s->visible_toggle_count)
		{
			bool muted = false;
			if (mix != NULL && (size_t)ch < mix->muted.count)
			{
				const uint8_t* mp = (const uint8_t*)df_array_at(&mix->muted, (size_t)ch);
				muted = (*mp != 0);
			}
			const bool soloed = mix != NULL && mix->solo == ch;

			draw_list_fill_rounded_rect(p->rec, s->mutes[i], radius,
			                            muted ? colors.red : df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f));
			df_monitor_draw_icon(p, icon_font, DF_ICON_MUTE, s->mutes[i], muted ? colors.text : colors.text_muted);

			draw_list_fill_rounded_rect(p->rec, s->solos[i], radius,
			                            soloed ? colors.orange : df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f));
			df_monitor_draw_icon(p, icon_font, DF_ICON_HEADPHONES, s->solos[i],
			                     soloed ? colors.text : colors.text_muted);
		}
	}

	/* Pattern rows. */
	const df_tracker_pattern* pat = s->pattern;
	const int32_t rows = pat != NULL ? pat->rows : 0;
	const int32_t playing = has_frame ? frame.row : -1;
	const int32_t top = tracker_top_row(s, playing);
	const bool follow = s->display == NULL || s->display->tracker_follow;
	if (s->display != NULL && follow)
	{
		s->display->tracker_top_row = top;
	}

	const bool following = follow && playing >= 0;
	const double glide = (following && s->rows_visible >= 3 &&
	                      (!s->has_controls || s->display == NULL || df_display_state_is_playing_media(s->display)))
	                         ? frame.row_progress - 0.5
	                         : 0.0;
	const int32_t glide_px = df_round_i32(glide * (double)s->row_height);

	typedef struct shown_row
	{
		const df_tracker_pattern* source;
		int32_t row;
		bool lit;
		bool faint;
		ld_rect bounds;
	} shown_row;

	shown_row shown[DF_TRACKER_MAX_ROWS + 2];
	size_t shown_count = 0;

	for (int32_t i = -1; i <= s->rows_visible && shown_count < sizeof shown / sizeof shown[0]; ++i)
	{
		const int32_t row = top + i;
		const int32_t row_top = s->grid.top + i * s->row_height - glide_px;
		const ld_rect rb = {s->grid.left, row_top, s->grid.right, row_top + s->row_height};

		if (row >= 0 && row < rows)
		{
			shown[shown_count++] = (shown_row){pat, row, row == playing, false, rb};
		}
		else if (following && row < 0 && frame.previous_pattern != NULL && frame.previous_row + 1 + row >= 0)
		{
			shown[shown_count++] = (shown_row){frame.previous_pattern, frame.previous_row + 1 + row, false, true, rb};
		}
		else if (following && row >= rows && frame.next_pattern != NULL && row - rows < frame.next_pattern->rows)
		{
			shown[shown_count++] = (shown_row){frame.next_pattern, row - rows, false, true, rb};
		}
	}

	draw_list_clip_push(p->rec, trk_rect_inflate(s->grid, s->band_pad, 0));

	for (size_t i = 0; i < shown_count; ++i)
	{
		const ld_rect band = trk_rect_inflate(shown[i].bounds, s->band_pad, 0);
		const float faint = shown[i].faint ? 0.5f : 1.0f;

		if (shown[i].lit && !following)
		{
			draw_list_fill_rect(p->rec, band, draw_color_with_alpha(colors.accent, 0.55f));
		}
		else if (shown[i].row % 4 == 0)
		{
			draw_list_fill_rect(p->rec, band, df_monitor_shade_color(DF_MONITOR_LINE, 0.6f * faint));
		}

		if (shown[i].row == 0 && following)
		{
			draw_list_fill_rect(p->rec, (ld_rect){band.left, band.top, band.right, band.top + 1},
			                    df_monitor_shade_color(DF_MONITOR_LINE, 2.0f));
		}
	}

	if (following)
	{
		const int32_t bar_top = s->grid.top + (playing - top) * s->row_height;
		const ld_rect bar = trk_rect_inflate((ld_rect){s->grid.left, bar_top, s->grid.right, bar_top + s->row_height},
		                                     s->band_pad, 0);
		draw_list_fill_rect(p->rec, bar, draw_color_with_alpha(colors.accent, 0.55f));
	}

	for (size_t i = 0; i < shown_count; ++i)
	{
		const shown_row* r = &shown[i];
		const float faint = r->faint ? 0.5f : 1.0f;

		char rnum[16];
		snprintf(rnum, sizeof rnum, "%02X", (uint32_t)r->row);
		df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, dd_string_cstr(rnum),
		                     (ld_rect){r->bounds.left, r->bounds.top, grid_left, r->bounds.bottom},
		                     draw_color_with_alpha(r->lit ? colors.text : colors.text_faint, faint), no_hl);

		if (p->scratch == NULL || r->source == NULL)
		{
			continue;
		}
		const size_t max_line = (size_t)(s->fit.visible_channels * (s->fit.cell_chars + 1) + 4);
		char* line = (char*)dd_arena_alloc(p->scratch, max_line, 1);
		const size_t max_spans = (size_t)(s->fit.visible_channels * 4 + 4);
		draw_text_highlight* spans = (draw_text_highlight*)dd_arena_alloc(p->scratch,
		                                                                  max_spans * sizeof(draw_text_highlight), 4);

		if (line != NULL && spans != NULL)
		{
			size_t line_len = 0;
			size_t span_count = 0;

			for (int32_t v = 0; v < s->fit.visible_channels; ++v)
			{
				const int32_t ch = channel_at(s, first + v);
				if (v > 0 && line_len + 1 < max_line)
				{
					line[line_len++] = ' ';
				}

				const size_t cell_start = line_len;
				const size_t idx = (size_t)r->row * (size_t)r->source->channels + (size_t)ch;
				char cell_buf[64];
				dd_string cell_s = dd_string_make(NULL, 0);
				if (ch < r->source->channels && idx < r->source->cells.count)
				{
					const df_tracker_pattern_cell* pc = (const df_tracker_pattern_cell*)df_array_at(&r->source->cells,
					                                                                                idx);
					cell_s = df_tracker_cell_text(pc->text, s->fit.detail,
					                              dd_slice_u8_make((uint8_t*)cell_buf, sizeof cell_buf));
				}

				const size_t target_chars = (size_t)df_max_i32(0, s->fit.cell_chars);
				for (size_t c_i = 0; c_i < target_chars && line_len + 1 < max_line; ++c_i)
				{
					line[line_len++] = c_i < cell_s.len ? (char)cell_s.p[c_i] : ' ';
				}

				const bool silent = mix != NULL && df_tracker_channel_mix_is_silent(mix, ch);
				const float a = (silent ? DF_TRACKER_SILENCED_ALPHA : 1.0f) * faint;

				dd_string fields[8];
				const dd_string written = dd_string_make((const uint8_t*)(line + cell_start), line_len - cell_start);
				const size_t nf = split_cell_fields(written, fields);

				for (size_t fi = 0; fi < nf && span_count < max_spans; ++fi)
				{
					const uint32_t begin = (uint32_t)(fields[fi].p - (const uint8_t*)line);
					const uint32_t end = begin + (uint32_t)fields[fi].len;
					draw_color col = colors.text;
					float fa = a;

					if (is_empty_field(fields[fi]))
					{
						col = colors.text_faint;
						fa *= 0.6f;
					}
					else if (fi == 1)
					{
						col = colors.accent_light;
					}
					else if (fi > 1 && fi + 1 == nf)
					{
						col = colors.orange;
					}
					else if (fi > 1)
					{
						col = colors.green;
					}

					spans[span_count++] = (draw_text_highlight){begin, end, draw_color_with_alpha(col, fa)};
				}
			}

			line[line_len] = 0;
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, dd_string_make((const uint8_t*)line, line_len),
			                     (ld_rect){grid_left, r->bounds.top, r->bounds.right, r->bounds.bottom},
			                     draw_color_with_alpha(colors.text, faint), (draw_highlight_view){spans, span_count});
		}
	}

	draw_list_clip_pop(p->rec);

	if (!follow && channels > 0 && (playing < top || playing >= top + s->rows_visible))
	{
		const ld_rect table = trk_rect_inflate(s->grid, s->band_pad, 0);
		draw_list_fill_rect(p->rec, (ld_rect){table.left, table.bottom - 2, table.right, table.bottom},
		                    draw_color_with_alpha(colors.accent, 0.6f));
	}

	draw_list_clip_pop(p->rec);
	df_tracker_frame_state_free(&frame);
}

static df_tracker_part tracker_part_at(const df_tracker_monitor_state* s, ld_point pt)
{
	df_tracker_part none = {DF_TRACKER_PART_NONE, 0};
	if (!s->has_controls)
	{
		return none;
	}
	if (!trk_rect_empty(s->follow) && trk_rect_contains(s->follow, pt))
	{
		return (df_tracker_part){DF_TRACKER_PART_FOLLOW, 0};
	}
	if (!trk_rect_empty(s->previous_channels) && trk_rect_contains(s->previous_channels, pt))
	{
		return (df_tracker_part){DF_TRACKER_PART_PREV_CHANNELS, 0};
	}
	if (!trk_rect_empty(s->next_channels) && trk_rect_contains(s->next_channels, pt))
	{
		return (df_tracker_part){DF_TRACKER_PART_NEXT_CHANNELS, 0};
	}
	for (int32_t i = 0; i < s->visible_toggle_count; ++i)
	{
		if (trk_rect_contains(s->mutes[i], pt))
		{
			return (df_tracker_part){DF_TRACKER_PART_MUTE, i};
		}
		if (trk_rect_contains(s->solos[i], pt))
		{
			return (df_tracker_part){DF_TRACKER_PART_SOLO, i};
		}
	}
	return none;
}

static void toggle_mix(df_tracker_monitor_state* s, int32_t channel, bool solo)
{
	if (s->display == NULL)
	{
		return;
	}
	df_tracker_channel_mix mix;
	df_tracker_channel_mix_init(&mix);
	if (df_tracker_channel_mix_copy(&mix, &s->display->tracker_mix) != DD_OK)
	{
		df_tracker_channel_mix_free(&mix);
		return;
	}
	if (solo)
	{
		mix.solo = mix.solo == channel ? -1 : channel;
	}
	else
	{
		while (mix.muted.count <= (size_t)channel)
		{
			uint8_t* p = (uint8_t*)df_array_push(&mix.muted);
			if (p == NULL)
			{
				df_tracker_channel_mix_free(&mix);
				return;
			}
			*p = 0;
		}
		uint8_t* mp = (uint8_t*)df_array_at(&mix.muted, (size_t)channel);
		*mp = (*mp == 0) ? 1u : 0u;
	}
	df_view_state_mix_tracker_channels(df_view_state_instance(), &mix);
	df_tracker_channel_mix_free(&mix);
}

static void tracker_invoke_part(df_tracker_monitor_state* s, ui_view* view, df_tracker_part part)
{
	if (s->display == NULL)
	{
		return;
	}
	switch (part.kind)
	{
	case DF_TRACKER_PART_NONE: df_frame_invoke(DF_CMD_PLAY); break;
	case DF_TRACKER_PART_FOLLOW: s->display->tracker_follow = !s->display->tracker_follow; break;
	case DF_TRACKER_PART_PREV_CHANNELS:
	case DF_TRACKER_PART_NEXT_CHANNELS:
	{
		const int32_t step = df_max_i32(1, s->fit.visible_channels);
		const int32_t delta = part.kind == DF_TRACKER_PART_NEXT_CHANNELS ? step : -step;
		const int32_t max_fc = df_max_i32(0, s->channel_count - s->fit.visible_channels);
		s->display->tracker_first_channel = df_clamp_i32(first_channel(s) + delta, 0, max_fc);
		break;
	}
	case DF_TRACKER_PART_MUTE:
	{
		const int32_t ch = channel_at(s, first_channel(s) + part.index);
		toggle_mix(s, ch, false);
		break;
	}
	case DF_TRACKER_PART_SOLO:
	{
		const int32_t ch = channel_at(s, first_channel(s) + part.index);
		toggle_mix(s, ch, true);
		break;
	}
	}
	if (view != NULL && s->canvas.control.row != 0)
	{
		s->canvas.updates += 1;
		ui_update(view, s->canvas.control.row);
	}
}

uint32_t df_tracker_monitor_pointer(df_tracker_monitor_state* s, ui_view* view, const ui_input* in)
{
	if (s == NULL || in == NULL || !s->has_controls || s->too_small)
	{
		return UI_DEFAULT;
	}
	const float scale = (view != NULL && view->scale > 0.0f) ? view->scale
	                                                         : (s->layout_scale > 0.0f ? s->layout_scale : 1.0f);
	const ld_point pt = {s->bounds.left + df_round_i32((double)in->at.x * (double)scale),
	                     s->bounds.top + df_round_i32((double)in->at.y * (double)scale)};

	if (in->kind == (uint16_t)UI_IN_WHEEL)
	{
		const ld_rect area = {s->status.left, s->header.top, s->status.right, s->grid.bottom};
		if (!trk_rect_contains(area, pt))
		{
			return UI_DEFAULT;
		}
		if (!trk_rect_empty(s->next_channels) && fabsf(in->delta.x) > fabsf(in->delta.y))
		{
			const df_tracker_part_kind kind = in->delta.x > 0.0f ? DF_TRACKER_PART_NEXT_CHANNELS
			                                                     : DF_TRACKER_PART_PREV_CHANNELS;
			tracker_invoke_part(s, view, (df_tracker_part){kind, 0});
			return UI_DONE;
		}
		if (in->delta.y == 0.0f || s->pattern == NULL || s->display == NULL)
		{
			return UI_DONE;
		}
		const int32_t rows = df_round_i32((double)in->delta.y * 3.0);
		const int32_t steps = rows != 0 ? rows : (in->delta.y > 0.0f ? 1 : -1);
		const int32_t half = s->rows_visible / 2;
		s->display->tracker_follow = false;
		s->display->tracker_top_row = df_clamp_i32(s->display->tracker_top_row + steps, -half,
		                                           df_max_i32(-half, pattern_rows(s) - 1 - half));
		if (view != NULL && s->canvas.control.row != 0)
		{
			s->canvas.updates += 1;
			ui_update(view, s->canvas.control.row);
		}
		return UI_DONE;
	}

	if (in->kind == (uint16_t)UI_IN_POINTER_LEAVE)
	{
		s->hot = (df_tracker_part){DF_TRACKER_PART_NONE, 0};
		s->tracked = (df_tracker_part){DF_TRACKER_PART_NONE, 0};
		s->pressed = false;
		s->canvas.cursor = UI_CURSOR_ARROW;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_MOVE)
	{
		const df_tracker_part under = tracker_part_at(s, pt);
		s->hot = under;
		s->canvas.cursor = under.kind != DF_TRACKER_PART_NONE ? UI_CURSOR_LINK : UI_CURSOR_ARROW;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_DOWN && in->button == (uint16_t)UI_POINTER_LEFT)
	{
		s->tracked = tracker_part_at(s, pt);
		s->pressed = true;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_UP && in->button == (uint16_t)UI_POINTER_LEFT)
	{
		const bool was_pressed = s->pressed;
		const df_tracker_part tracked = s->tracked;
		s->pressed = false;
		s->tracked = (df_tracker_part){DF_TRACKER_PART_NONE, 0};
		if (was_pressed)
		{
			const df_tracker_part under = tracker_part_at(s, pt);
			if (under.kind == tracked.kind && under.index == tracked.index)
			{
				tracker_invoke_part(s, view, under);
			}
		}
		return UI_DONE;
	}
	return UI_DEFAULT;
}

uint32_t df_tracker_monitor_key(df_tracker_monitor_state* s, ui_view* view, const ui_input* in)
{
	if (s == NULL || in == NULL || !s->has_controls || s->too_small || in->kind != (uint16_t)UI_IN_KEY_DOWN)
	{
		return UI_DEFAULT;
	}
	if (in->mods == 0 && !trk_rect_empty(s->next_channels) && (in->key == UI_KEY_LEFT || in->key == UI_KEY_RIGHT))
	{
		const df_tracker_part_kind kind = in->key == UI_KEY_RIGHT ? DF_TRACKER_PART_NEXT_CHANNELS
		                                                          : DF_TRACKER_PART_PREV_CHANNELS;
		tracker_invoke_part(s, view, (df_tracker_part){kind, 0});
		return UI_DONE;
	}
	if (in->key == ' ')
	{
		df_frame_invoke(DF_CMD_PLAY);
		if (view != NULL && s->canvas.control.row != 0)
		{
			ui_update(view, s->canvas.control.row);
		}
		return UI_DONE;
	}
	return UI_DEFAULT;
}

uint32_t df_tracker_monitor_step(df_tracker_monitor_state* s, ui_view* view, const ui_step* step)
{
	if (s == NULL || view == NULL || step == NULL || s->display == NULL || s->display->tracker == NULL)
	{
		return UI_DEFAULT;
	}
	const double interval = s->display->tracker_follow ? 0.014 : 0.05;
	if (step->now - s->drawn_time < interval)
	{
		return UI_DEFAULT;
	}
	const double pos = df_display_state_playback_position(s->display, step->now);
	const uint64_t rev = df_tracker_tune_render_revision(s->display->tracker);
	if (fabs(pos - s->drawn_position) <= 0.001 && rev == s->drawn_revision)
	{
		return UI_DEFAULT;
	}
	if (s->canvas.control.row != 0)
	{
		s->canvas.updates += 1;
		ui_update(view, s->canvas.control.row);
		return UI_DONE;
	}
	return UI_DEFAULT;
}

uint32_t df_tracker_monitor_tooltip(const df_tracker_monitor_state* s, float scale, ld_pointf at, ui_reply* reply)
{
	if (s == NULL || reply == NULL || !s->has_controls)
	{
		return UI_DEFAULT;
	}
	const float sc = scale > 0.0f ? scale : (s->layout_scale > 0.0f ? s->layout_scale : 1.0f);
	const ld_point pt = {s->bounds.left + df_round_i32((double)at.x * (double)sc),
	                     s->bounds.top + df_round_i32((double)at.y * (double)sc)};
	const df_tracker_part part = tracker_part_at(s, pt);
	switch (part.kind)
	{
	case DF_TRACKER_PART_FOLLOW: (void)ui_reply_text(reply, df_tt(DF_T_TRACKER_FOLLOW)); return UI_ANSWERED;
	case DF_TRACKER_PART_MUTE: (void)ui_reply_text(reply, df_tt(DF_T_COMMAND_VOLUME0)); return UI_ANSWERED;
	case DF_TRACKER_PART_SOLO: (void)ui_reply_text(reply, df_tt(DF_T_SID_SOLO)); return UI_ANSWERED;
	case DF_TRACKER_PART_PREV_CHANNELS: (void)ui_reply_text(reply, df_cs("Previous channels")); return UI_ANSWERED;
	case DF_TRACKER_PART_NEXT_CHANNELS: (void)ui_reply_text(reply, df_cs("Next channels")); return UI_ANSWERED;
	case DF_TRACKER_PART_NONE: return UI_DEFAULT;
	}
	return UI_DEFAULT;
}

uint32_t df_tracker_monitor_snapshot(const df_tracker_monitor_state* s, ui_reply* reply)
{
	if (s == NULL || reply == NULL)
	{
		return UI_DEFAULT;
	}
	const int32_t first = first_channel(s);

	if (!trk_rect_empty(s->previous_channels))
	{
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = 1;
		n.state = first == 0 ? UI_STATE_DISABLED : 0u;
		n.name = df_cs("Previous channels");
		n.bounds = trk_rect_to_dips(s, s->previous_channels);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
	}
	if (!trk_rect_empty(s->next_channels))
	{
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = 2;
		n.state = first + s->fit.visible_channels >= s->channel_count ? UI_STATE_DISABLED : 0u;
		n.name = df_cs("Next channels");
		n.bounds = trk_rect_to_dips(s, s->next_channels);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
	}
	if (!trk_rect_empty(s->follow))
	{
		const bool lit = s->display == NULL || s->display->tracker_follow;
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = 3;
		n.state = UI_STATE_CHECKABLE | (lit ? UI_STATE_CHECKED : 0u);
		n.name = df_tt(DF_T_TRACKER_FOLLOW);
		n.bounds = trk_rect_to_dips(s, s->follow);
		n.role = UI_ROLE_TOGGLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
	}

	const df_tracker_channel_mix* mix = s->display != NULL ? &s->display->tracker_mix : NULL;
	for (int32_t i = 0; i < s->visible_toggle_count; ++i)
	{
		const int32_t ch = channel_at(s, first + i);
		bool muted = false;
		if (mix != NULL && (size_t)ch < mix->muted.count)
		{
			const uint8_t* mp = (const uint8_t*)df_array_at(&mix->muted, (size_t)ch);
			muted = (*mp != 0);
		}
		const bool soloed = mix != NULL && mix->solo == ch;

		char mname[32];
		snprintf(mname, sizeof mname, "Mute channel %" PRId32, ch + 1);
		ui_access_node mn;
		memset(&mn, 0, sizeof mn);
		mn.key = 4u + 2u * (uint32_t)ch;
		mn.state = UI_STATE_CHECKABLE | (muted ? UI_STATE_CHECKED : 0u);
		mn.name = dd_string_cstr(mname);
		mn.bounds = trk_rect_to_dips(s, s->mutes[i]);
		mn.role = UI_ROLE_TOGGLE_BUTTON;
		mn.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &mn);

		char sname[32];
		snprintf(sname, sizeof sname, "Solo channel %" PRId32, ch + 1);
		ui_access_node sn;
		memset(&sn, 0, sizeof sn);
		sn.key = mn.key + 1u;
		sn.state = UI_STATE_CHECKABLE | (soloed ? UI_STATE_CHECKED : 0u);
		sn.name = dd_string_cstr(sname);
		sn.bounds = trk_rect_to_dips(s, s->solos[i]);
		sn.role = UI_ROLE_TOGGLE_BUTTON;
		sn.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &sn);
	}

	return UI_ANSWERED;
}

void df_tracker_monitor_tune_changed(df_tracker_monitor_state* s, ui_view* view)
{
	if (s == NULL)
	{
		return;
	}
	df_tracker_tune_details_release(s->details);
	s->details = (s->display != NULL && s->display->tracker != NULL)
	                 ? df_tracker_tune_render_details(s->display->tracker)
	                 : NULL;
	df_tracker_pattern_release(s->pattern);
	s->pattern = NULL;
	s->drawn_time = -1.0;
	s->drawn_position = -1.0;
	s->drawn_revision = 0;
	choose_channels(s);
	if (view != NULL && s->canvas.control.row != 0)
	{
		s->canvas.updates += 1;
		ui_update(view, s->canvas.control.row);
	}
}

/* ---- Tracker sample & instrument bank tables ----------------------------------------------------------------- */

const ui_field df_tracker_bank_fields[DF_TRACKER_BANK_FIELD_COUNT] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = (uint32_t)offsetof(df_tracker_bank_row, key)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = (uint32_t)offsetof(df_tracker_bank_row, ui_state)},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_CHARS,
     .at = (uint32_t)offsetof(df_tracker_bank_row, index_hex),
     .size = sizeof(((df_tracker_bank_row*)0)->index_hex),
     .text = DD_STR("#"),
     .width = 36,
     .flags = UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_STRING,
     .at = (uint32_t)offsetof(df_tracker_bank_row, name),
     .label = DF_T_SORT_BY_NAME,
     .width = 180,
     .flags = UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_CHARS,
     .at = (uint32_t)offsetof(df_tracker_bank_row, notes_text),
     .size = sizeof(((df_tracker_bank_row*)0)->notes_text),
     .label = DF_T_TRACKER_NOTES,
     .width = 72,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_CHARS,
     .at = (uint32_t)offsetof(df_tracker_bank_row, range_text),
     .size = sizeof(((df_tracker_bank_row*)0)->range_text),
     .label = DF_T_TRACKER_RANGE,
     .width = 92,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_CHARS,
     .at = (uint32_t)offsetof(df_tracker_bank_row, channels_text),
     .size = sizeof(((df_tracker_bank_row*)0)->channels_text),
     .label = DF_T_PROP_NAME_CHANNELS,
     .width = 96,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
};

void df_tracker_bank_init(df_tracker_bank_state* s)
{
	if (s == NULL)
	{
		return;
	}
	memset(s, 0, sizeof *s);
	df_array_init(&s->samples.rows, sizeof(df_tracker_bank_row));
	df_array_init(&s->samples.order, sizeof(uint32_t));
	df_array_init(&s->instruments.rows, sizeof(df_tracker_bank_row));
	df_array_init(&s->instruments.order, sizeof(uint32_t));
}

void df_tracker_bank_free(df_tracker_bank_state* s, ui_view* view, uint32_t samples_id, uint32_t instruments_id)
{
	if (s == NULL)
	{
		return;
	}
	if (view != NULL)
	{
		if (samples_id != 0)
		{
			ui_unbind(view, samples_id);
		}
		if (instruments_id != 0)
		{
			ui_unbind(view, instruments_id);
		}
	}
	df_array_free(&s->samples.rows);
	df_array_free(&s->samples.order);
	df_array_free(&s->instruments.rows);
	df_array_free(&s->instruments.order);
}

static void sort_bank_table(df_tracker_bank_table* bt, uint32_t field, bool descending);

static void populate_bank_table(df_tracker_bank_table* bt, const df_array* names, const df_array* use)
{
	df_array_clear(&bt->rows);
	df_array_clear(&bt->order);

	const bool with_use = use != NULL && use->count == names->count;
	bt->field_count = with_use ? DF_TRACKER_BANK_FIELD_COUNT : DF_TRACKER_BANK_NAME_FIELDS;
	if (df_array_reserve(&bt->rows, names->count) != DD_OK || df_array_reserve(&bt->order, names->count) != DD_OK)
	{
		return;
	}
	for (size_t i = 0; i < names->count; ++i)
	{
		const dd_string* np = (const dd_string*)df_array_at(names, i);
		df_tracker_bank_row* r = (df_tracker_bank_row*)df_array_push(&bt->rows);
		uint32_t* ord = (uint32_t*)df_array_push(&bt->order);
		*ord = (uint32_t)i;
		r->key = (uint64_t)(i + 1);
		r->index = (int32_t)(i + 1);
		snprintf(r->index_hex, sizeof r->index_hex, "%02X", (uint32_t)(i + 1));
		r->name = np->len > 0 ? *np : df_cs("-");
		if (with_use)
		{
			const df_tracker_bank_use* u = (const df_tracker_bank_use*)df_array_at(use, i);
			r->notes = u->notes;
			r->lowest_note = u->notes > 0 ? u->lowest : 0;
			r->channels = u->channels;
			if (u->notes > 0)
			{
				snprintf(r->notes_text, sizeof r->notes_text, "%" PRId32, u->notes);
			}
			(void)df_tracker_note_range(u, dd_slice_u8_make((uint8_t*)r->range_text, sizeof r->range_text));
			if (u->channels > 0)
			{
				snprintf(r->channels_text, sizeof r->channels_text, "%" PRId32, u->channels);
			}
		}
	}
	const uint32_t field = bt->sort_field;
	const bool descending = bt->descending;
	bt->sort_field = 2;
	bt->descending = false;
	if (field >= 2 && field < bt->field_count && (field != 2 || descending))
	{
		sort_bank_table(bt, field, descending);
	}
}

static void bind_bank_table(df_tracker_bank_table* bt, ui_view* view, uint32_t id)
{
	if (view == NULL || id == 0 || bt->rows.count == 0)
	{
		return;
	}
	ui_binding b;
	memset(&b, 0, sizeof b);
	b.fields = df_tracker_bank_fields;
	b.field_count = bt->field_count;
	b.records = bt->rows.p;
	b.count = (uint32_t)bt->rows.count;
	b.stride = (uint32_t)bt->rows.stride;
	b.order = (const uint32_t*)bt->order.p;
	b.order_count = (uint32_t)bt->order.count;
	b.tags[0] = df_array_tag(&bt->rows);
	b.tags[1] = df_array_tag(&bt->order);
	ui_table_state* table = ui_state(view, id);
	table->sorted_by = b.fields[bt->sort_field].at + 1u;
	table->descending = bt->descending;
	const dd_status bind_st = ui_bind(view, id, b);
	if (bind_st != DD_OK)
	{
		df_log_once(df_cs("tracker binding"), dd_status_name(bind_st));
	}
}

void df_tracker_bank_bind(df_tracker_bank_state* s, ui_view* view, uint32_t samples_id, uint32_t instruments_id,
                          const df_tracker_tune_details* details)
{
	if (s == NULL)
	{
		return;
	}
	if (view != NULL && samples_id != 0 && s->samples.rows.count != 0) ui_unbind(view, samples_id);
	if (view != NULL && instruments_id != 0 && s->instruments.rows.count != 0) ui_unbind(view, instruments_id);
	if (details == NULL)
	{
		df_array_clear(&s->samples.rows);
		df_array_clear(&s->samples.order);
		df_array_clear(&s->instruments.rows);
		df_array_clear(&s->instruments.order);
		return;
	}
	populate_bank_table(&s->samples, &details->samples, &details->sample_use);
	populate_bank_table(&s->instruments, &details->instruments, &details->instrument_use);
	bind_bank_table(&s->samples, view, samples_id);
	bind_bank_table(&s->instruments, view, instruments_id);
}

typedef struct bank_sort_ctx
{
	uint32_t field;
	bool descending;
} bank_sort_ctx;

static int32_t cmp_i32_opt(int32_t a, int32_t b, bool desc)
{
	const bool a_has = a > 0;
	const bool b_has = b > 0;
	if (!a_has && !b_has)
	{
		return 0;
	}
	if (!a_has)
	{
		return 1; /* empty values always follow non-empty */
	}
	if (!b_has)
	{
		return -1;
	}
	const int32_t r = (a > b) - (a < b);
	return desc ? -r : r;
}

static int32_t cmp_bank_row(void* ctx, const void* pa, const void* pb)
{
	const bank_sort_ctx* sc = (const bank_sort_ctx*)ctx;
	const df_tracker_bank_row* a = (const df_tracker_bank_row*)pa;
	const df_tracker_bank_row* b = (const df_tracker_bank_row*)pb;
	int32_t r = 0;

	switch (sc->field)
	{
	case 2: /* # */ r = (a->index > b->index) - (a->index < b->index); return sc->descending ? -r : r;
	case 3: /* Name */
	{
		const bool a_empty = dd_string_eq(a->name, df_cs("-"));
		const bool b_empty = dd_string_eq(b->name, df_cs("-"));
		if (a_empty && b_empty)
		{
			return 0;
		}
		if (a_empty)
		{
			return 1;
		}
		if (b_empty)
		{
			return -1;
		}
		r = txt_icmp(a->name, b->name);
		return sc->descending ? -r : r;
	}
	case 4: /* Notes */ return cmp_i32_opt(a->notes, b->notes, sc->descending);
	case 5: /* Range */ return cmp_i32_opt(a->lowest_note, b->lowest_note, sc->descending);
	case 6: /* Channels */ return cmp_i32_opt(a->channels, b->channels, sc->descending);
	default: return 0;
	}
}

static void sort_bank_table(df_tracker_bank_table* bt, uint32_t field, bool descending)
{
	bank_sort_ctx ctx = {field, descending};
	const dd_status st = df_sort_indexes(dd_slice_u32_make((uint32_t*)bt->order.p, bt->order.count),
	                                     df_array_bytes(&bt->rows), bt->rows.stride, cmp_bank_row, &ctx);
	if (st == DD_OK)
	{
		bt->sort_field = field;
		bt->descending = descending;
	}
	else
	{
		df_log_once(df_cs("tracker sort"), dd_status_name(st));
	}
}

uint32_t df_tracker_bank_sort(df_tracker_bank_state* s, ui_view* view, uint32_t table_id, uint32_t samples_id,
                              uint32_t instruments_id, const ui_sort* sort)
{
	if (s == NULL || sort == NULL)
	{
		return UI_DEFAULT;
	}
	df_tracker_bank_table* bt = NULL;
	if (table_id == samples_id)
	{
		bt = &s->samples;
	}
	else if (table_id == instruments_id)
	{
		bt = &s->instruments;
	}
	if (bt == NULL || bt->rows.count == 0 || sort->field < 2 || sort->field >= bt->field_count)
	{
		return UI_DEFAULT;
	}

	sort_bank_table(bt, sort->field, sort->descending != 0);
	bind_bank_table(bt, view, table_id);
	return UI_DONE;
}
