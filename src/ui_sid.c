// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A SID monitor in Diffractor's colours, drawn as panels of the media stack: the file's other tunes,
// each voice's waveform, note, envelope and ADSR, the chip's output, its filter and volume, and the registers
// the tune writes - with the tune selector and per-voice mute and solo as controls.

#include "ui_sid.h"

#include "app.h"
#include "app_command_ids.h"
#include "app_commands.h"
#include "app_text.h"
#include "model_display.h"
#include "ui_music.h"
#include "ui_view.h"

#include <math.h>
#include <stdio.h>

static const float DF_SID_SILENCED_ALPHA = 0.45f;
static const double DF_SID_TEXT_REFRESH_SECONDS = 0.1;

enum
{
	DF_SID_REG_COLUMNS = 7,
	DF_SID_REG_ROWS = (C64_SID_REGISTER_COUNT + DF_SID_REG_COLUMNS - 1) / DF_SID_REG_COLUMNS,
	DF_SID_VOICE_REG_COUNT = 7,
	DF_SID_REG_VOICE_COLUMNS = 3,
	DF_SID_REG_VOICE_ROWS = DF_SID_VOICE_REG_COUNT +
	                        (C64_SID_REGISTER_COUNT - DF_SID_VOICE_REG_COUNT * 3 + DF_SID_REG_VOICE_COLUMNS - 1) /
	                            DF_SID_REG_VOICE_COLUMNS,
	DF_SID_ACTIVITY_FRAMES = 6,
	DF_SID_SCOPE_WINDOW = 2048,
	DF_SID_SCOPE_VISIBLE = 1024
};

static const char* const DF_SID_REGISTER_NAMES[C64_SID_REGISTER_COUNT] = {
	"FQ1L", "FQ1H", "PW1L", "PW1H", "CTL1", "AD1",  "SR1", "FQ2L", "FQ2H", "PW2L", "PW2H", "CTL2", "AD2",
	"SR2",  "FQ3L", "FQ3H", "PW3L", "PW3H", "CTL3", "AD3", "SR3",  "FCLO", "FCHI", "RESF", "MVOL",
};

static bool rect_eq(ld_rect a, ld_rect b)
{
	return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

static bool rect_empty(ld_rect r)
{
	return r.right <= r.left || r.bottom <= r.top;
}

static bool rect_contains(ld_rect r, ld_point pt)
{
	return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
}

static ld_rect rect_offset(ld_rect r, int32_t dx, int32_t dy)
{
	return (ld_rect){r.left + dx, r.top + dy, r.right + dx, r.bottom + dy};
}

static ld_rect rect_inflate(ld_rect r, int32_t dx, int32_t dy)
{
	return (ld_rect){r.left - dx, r.top - dy, r.right + dx, r.bottom + dy};
}

static ld_rectf rect_to_dips(ld_rect r, float scale)
{
	const float s = scale > 0.0f ? scale : 1.0f;
	return (ld_rectf){(float)r.left / s, (float)r.top / s, (float)(r.right - r.left) / s,
	                  (float)(r.bottom - r.top) / s};
}

static ld_point register_cell(int32_t i, bool by_voice)
{
	if (!by_voice)
	{
		return (ld_point){i % DF_SID_REG_COLUMNS, i / DF_SID_REG_COLUMNS};
	}
	if (i < DF_SID_VOICE_REG_COUNT * 3)
	{
		return (ld_point){i / DF_SID_VOICE_REG_COUNT, i % DF_SID_VOICE_REG_COUNT};
	}
	const int32_t rest = i - DF_SID_VOICE_REG_COUNT * 3;
	return (ld_point){rest % DF_SID_REG_VOICE_COLUMNS, DF_SID_VOICE_REG_COUNT + rest / DF_SID_REG_VOICE_COLUMNS};
}

typedef struct sid_voice_view
{
	uint16_t frequency;
	uint16_t pulse_width;
	uint8_t control;
	int32_t attack;
	int32_t decay;
	int32_t sustain;
	int32_t release;
	uint8_t envelope;
} sid_voice_view;

static sid_voice_view decode_voice(const c64_sid_frame_state* f, int32_t v)
{
	sid_voice_view vv;
	const uint8_t* r = f->regs + v * 7;
	vv.frequency = (uint16_t)((uint32_t)r[0] | ((uint32_t)r[1] << 8));
	vv.pulse_width = (uint16_t)(((uint32_t)r[2] | ((uint32_t)r[3] << 8)) & 0x0FFFu);
	vv.control = r[4];
	vv.attack = (int32_t)(r[5] >> 4);
	vv.decay = (int32_t)(r[5] & 0x0Fu);
	vv.sustain = (int32_t)(r[6] >> 4);
	vv.release = (int32_t)(r[6] & 0x0Fu);
	vv.envelope = f->envelope[v];
	return vv;
}

static void draw_trace(draw_recorder* rec, ld_rect r, const int32_t* ys, size_t count, int32_t thickness,
                       draw_color colour)
{
	if (count == 0 || colour.a <= 0.0f || rect_empty(r))
	{
		return;
	}
	const double col = (double)(r.right - r.left) / (double)count;
	for (size_t i = 0; i < count; ++i)
	{
		const int32_t y = ys[i];
		const int32_t prev = i > 0 ? ys[i - 1] : y;
		const int32_t left = r.left + df_round_i32((double)i * col);
		const int32_t right = df_max_i32(left + 1, r.left + df_round_i32((double)(i + 1) * col));
		const int32_t top = df_min_i32(y, prev) - thickness / 2;
		const int32_t bottom = df_max_i32(y, prev) + (thickness + 1) / 2;
		draw_list_fill_rect(rec, (ld_rect){left, top, right, bottom}, colour);
	}
}

static void draw_meter(draw_recorder* rec, ld_rect track, double fraction, int32_t inset, draw_color colour)
{
	if (rect_empty(track) || colour.a <= 0.0f)
	{
		return;
	}
	const ld_rect inner = rect_inflate(track, -inset, -inset);
	const int32_t w = df_round_i32((double)(inner.right - inner.left) * df_clamp_f64(fraction, 0.0, 1.0));
	if (w > 0)
	{
		draw_list_fill_rect(rec, (ld_rect){inner.left, inner.top, inner.left + w, inner.bottom}, colour);
	}
}

static void build_voice_shape(const sid_voice_view* v, ld_rect r, int32_t* ys, size_t columns)
{
	const int32_t mid = (r.top + r.bottom) / 2;
	const double amplitude = ((double)v->envelope / 255.0) * ((double)(r.bottom - r.top) / 2.0 - 3.0);
	const double duty = (double)v->pulse_width / 4096.0;

	for (size_t x = 0; x < columns; ++x)
	{
		const double phase = fmod((double)x / (double)columns * 2.0, 1.0);
		double level = 0.0;

		if ((v->control & 0x80u) != 0)
		{
			const uint32_t h = ((uint32_t)x + 1u) * UINT32_C(2654435761);
			level = (double)((h >> 8) & 0xFFFFu) / 32767.5 - 1.0;
		}
		else if ((v->control & 0x40u) != 0)
		{
			level = phase < duty ? 1.0 : -1.0;
		}
		else if ((v->control & 0x20u) != 0)
		{
			level = phase * 2.0 - 1.0;
		}
		else if ((v->control & 0x10u) != 0)
		{
			level = phase < 0.5 ? phase * 4.0 - 1.0 : 3.0 - phase * 4.0;
		}

		ys[x] = mid - df_round_i32(level * amplitude);
	}
}

static void build_scope_trace(const int16_t* samples, size_t count, ld_rect r, int32_t* ys, size_t columns)
{
	const int32_t mid = (r.top + r.bottom) / 2;
	size_t start = 0;

	for (size_t i = 1; i < count / 2; ++i)
	{
		if (samples[i - 1] < 0 && samples[i] >= 0)
		{
			start = i;
			break;
		}
	}

	const size_t visible = count > start ? df_min_size(DF_SID_SCOPE_VISIBLE, count - start) : 0;
	const double half = (double)(r.bottom - r.top) / 2.0 - 4.0;

	for (size_t x = 0; x < columns; ++x)
	{
		double level = 0.0;
		if (visible > 0)
		{
			const size_t at = start + df_min_size(visible - 1, (x * visible) / columns);
			level = df_clamp_f64((double)samples[at] / 32768.0 * 2.5, -1.0, 1.0);
		}
		ys[x] = mid - df_round_i32(level * half);
	}
}

static int32_t sid_song_count(const df_sid_monitor_state* s)
{
	if (s->display != NULL && s->display->sid != NULL)
	{
		c64_sid_render* h = df_av_sid_render_handle(s->display->sid);
		if (h != NULL)
		{
			const c64_sid_details d = c64_sid_render_details(h);
			if (d.songs > 1u)
			{
				return (int32_t)d.songs;
			}
		}
	}
	if (s->display != NULL && s->display->item1_key != 0)
	{
		const df_view_state* vs = df_view_state_instance();
		const df_item* item1 = vs != NULL ? df_listing_find(&vs->listing, s->display->item1_key) : NULL;
		const df_item_metadata* md = item1 != NULL ? df_item_metadata_of(item1) : NULL;
		if (md != NULL && md->track.y > 1)
		{
			return (int32_t)md->track.y;
		}
	}
	return 1;
}

static int32_t sid_text_width(draw_text_cache* text, draw_font font, dd_string label)
{
	return df_monitor_measure_text(text, font, DRAW_TEXT_SINGLE_LINE, label, 10000).width;
}

static int32_t sid_button_text(draw_text_cache* text, draw_font font)
{
	return df_max_i32(sid_text_width(text, font, df_tt(DF_T_COMMAND_VOLUME0)),
	                  sid_text_width(text, font, df_tt(DF_T_SID_SOLO)));
}

static int32_t sid_padding(bool compact, double scale)
{
	return df_px(compact ? 4.0 : (double)DF_MONITOR_PANEL_PADDING, scale);
}

df_sid_monitor_geometry df_sid_layout_monitor(ld_rect bounds, double scale, int32_t songs, draw_text_cache* text,
                                              draw_font code_font, int32_t detail, int32_t button_text, bool controls,
                                              bool upright)
{
	const int32_t line_height = df_monitor_line_height(text, code_font);
	const int32_t lh = df_max_i32(line_height, df_px(10.0, scale));
	const int32_t pad = sid_padding(detail <= 0, scale);
	const int32_t gap = df_px(detail <= 0 ? 4.0 : (double)DF_MONITOR_PANEL_SPACING, scale);
	const int32_t inner = bounds.right - bounds.left;
	const int32_t cell_gap = df_px(4.0, scale);
	const int32_t digit = df_max_i32(df_px(7.0, scale), sid_text_width(text, code_font, df_cs("8")));

	df_sid_monitor_geometry l;
	memset(&l, 0, sizeof l);
	l.compact = detail <= 0;
	l.controls = controls;
	l.fits = inner > 2 * pad;

	const int32_t x0 = bounds.left;
	const int32_t x1 = bounds.right;
	int32_t y = bounds.top;
	l.panel = (ld_rect){x0, y, x1, y};

	/* Tune selector panel when songs > 1 and controls are enabled. */
	if (songs > 1 && controls)
	{
		const int32_t chip_w = df_max_i32(df_px(30.0, scale), digit * 3 + cell_gap);
		const int32_t chip_h = lh + df_px(6.0, scale);
		const int32_t chip_gap = cell_gap;
		const int32_t label_w = sid_text_width(text, code_font, df_tt(DF_T_PROP_NAME_TRACK));
		const int32_t top = y + pad;
		const int32_t available = inner - pad * 2;
		const bool chips = songs <= DF_SID_MAX_TUNE_CHIPS && songs * (chip_w + chip_gap) - chip_gap <= available;
		char counter[32];
		snprintf(counter, sizeof counter, "%" PRId32 "/%" PRId32, songs, songs);
		const int32_t counter_w = sid_text_width(text, code_font, dd_string_cstr(counter)) + cell_gap;
		const int32_t nav_w = chips ? songs * (chip_w + chip_gap) - chip_gap : 2 * (chip_w + chip_gap) + counter_w;
		int32_t chips_left = x0 + pad;
		if (label_w + chip_gap + nav_w <= available)
		{
			l.tunes_label = (ld_rect){chips_left, top, chips_left + label_w, top + chip_h};
			chips_left += label_w + chip_gap;
		}
		else
		{
			chips_left += (available - nav_w) / 2;
		}
		l.fits = l.fits && nav_w <= available;
		if (chips)
		{
			l.tune_chip_count = (size_t)songs;
			for (int32_t i = 0; i < songs; ++i)
			{
				const int32_t left = chips_left + i * (chip_w + chip_gap);
				l.tune_chips[i] = (ld_rect){left, top, left + chip_w, top + chip_h};
			}
		}
		else
		{
			l.previous_tune = (ld_rect){chips_left, top, chips_left + chip_w, top + chip_h};
			l.tune_counter = (ld_rect){l.previous_tune.right + chip_gap, top,
			                           l.previous_tune.right + chip_gap + counter_w, top + chip_h};
			l.next_tune = (ld_rect){l.tune_counter.right + chip_gap, top, l.tune_counter.right + chip_gap + chip_w,
			                        top + chip_h};
		}
		l.tunes = (ld_rect){x0, y, x1, top + chip_h + pad};
		y = l.tunes.bottom + gap;
	}

	const int32_t cell_h = lh * 2 + cell_gap * 2;
	l.registers_by_voice = upright && detail >= 4;

	int32_t grid_w = 0;
	if (detail >= 4)
	{
		/* Register names occupy at most four fixed-pitch cells. */
		const int32_t widest = digit * 4;
		const int32_t title_w = sid_text_width(text, code_font, df_tt(DF_T_SID_REGISTER_WRITES));
		const int32_t cols = l.registers_by_voice ? DF_SID_REG_VOICE_COLUMNS : DF_SID_REG_COLUMNS;
		grid_w = pad * 2 + df_max_i32((widest + cell_gap * 2) * cols + cell_gap * (cols - 1), title_w);
	}

	const int32_t button_h = lh + cell_gap;
	int32_t button_w = df_max_i32(df_px(40.0, scale), button_text + df_px(12.0, scale));
	if (controls && l.compact && inner - pad * 2 < button_w * 2 + cell_gap)
	{
		l.short_buttons = true;
		button_w = df_max_i32(button_h, digit + cell_gap * 2);
	}
	const int32_t buttons_w = controls ? button_w * 2 + cell_gap : 0;
	const int32_t summary_w = sid_text_width(text, code_font, df_cs("V3 C#-1")) + df_px(32.0, scale);
	const int32_t adsr_w = sid_text_width(text, code_font, df_cs("15")) * 8 + df_px(12.0, scale) * 3;
	const int32_t contents_w = l.compact ? summary_w : df_max_i32(df_px(174.0, scale), adsr_w);
	const int32_t min_voice_w = pad * 2 + df_max_i32(contents_w, buttons_w);
	const int32_t columns = upright || (l.compact && inner < min_voice_w * 3 + gap * 2)
	                            ? 1
	                            : df_clamp_i32((inner + gap) / (min_voice_w + gap), 1, 3);
	const int32_t voice_w = upright ? inner - (grid_w > 0 ? grid_w + gap : 0) : (inner - (columns - 1) * gap) / columns;
	l.fits = l.fits && voice_w >= min_voice_w;
	const int32_t gate_and_note = l.compact ? summary_w : digit * 8 + df_px(18.0, scale);
	l.buttons_wrap = controls && gate_and_note + cell_gap + buttons_w > voice_w - pad * 2;
	const int32_t row_gap = l.compact ? cell_gap : df_px(6.0, scale);
	const int32_t full_rows = lh + row_gap + df_px(3.0, scale) + df_px(36.0, scale) + df_px(8.0, scale) +
	                          3 * (lh + row_gap);
	int32_t voice_h = pad * 2 + (l.compact ? 0 : full_rows) + button_h + (l.buttons_wrap ? button_h + row_gap : 0);
	const int32_t rows_of_voices = (3 + columns - 1) / columns;
	if (l.compact)
	{
		/* Use spare height for a full-width trace before resorting to the inline sparkline. */
		const int32_t room = (bounds.bottom - y - (rows_of_voices - 1) * gap) / rows_of_voices;
		if (room >= voice_h + lh + cell_gap)
		{
			voice_h = df_min_i32(room, voice_h + df_px(56.0, scale));
		}
	}

	/* Place the 3 voices. */
	int32_t voices_bottom = y;
	if (upright)
	{
		for (int32_t v = 0; v < 3; ++v)
		{
			const int32_t vt = y + v * (voice_h + gap);
			l.voices[v] = (ld_rect){x0, vt, x0 + voice_w, vt + voice_h};
		}
		voices_bottom = l.voices[2].bottom;
		if (l.registers_by_voice)
		{
			const int32_t reg_min_h = pad * 2 + lh + df_px(8.0, scale) + DF_SID_REG_VOICE_ROWS * cell_h +
			                          (DF_SID_REG_VOICE_ROWS - 1) * cell_gap;
			const int32_t reg_h = df_max_i32(voices_bottom - y, reg_min_h);
			l.registers = (ld_rect){x1 - grid_w, y, x1, y + reg_h};
			voices_bottom = df_max_i32(voices_bottom, l.registers.bottom);
		}
	}
	else
	{
		for (int32_t v = 0; v < 3; ++v)
		{
			const int32_t col = v % columns;
			const int32_t row = v / columns;
			const int32_t vl = x0 + col * (voice_w + gap);
			const int32_t vt = y + row * (voice_h + gap);
			const int32_t vr = col == columns - 1 || v == 2 ? x1 : vl + voice_w;
			l.voices[v] = (ld_rect){vl, vt, vr, vt + voice_h};
		}
		voices_bottom = y + rows_of_voices * voice_h + (rows_of_voices - 1) * gap;
	}

	if (controls)
	{
		for (int32_t v = 0; v < 3; ++v)
		{
			const ld_rect vp = l.voices[v];
			if (l.buttons_wrap)
			{
				const int32_t half_w = (vp.right - vp.left - pad * 2 - df_px(4.0, scale)) / 2;
				l.mute[v] = (ld_rect){vp.left + pad, vp.bottom - pad - button_h, vp.left + pad + half_w,
				                      vp.bottom - pad};
				l.solo[v] = (ld_rect){vp.right - pad - half_w, l.mute[v].top, vp.right - pad, l.mute[v].bottom};
			}
			else
			{
				l.solo[v] = (ld_rect){vp.right - pad - button_w, vp.bottom - pad - button_h, vp.right - pad,
				                      vp.bottom - pad};
				l.mute[v] = rect_offset(l.solo[v], -(button_w + df_px(4.0, scale)), 0);
			}
		}
	}

	y = voices_bottom;

	/* Output, filter, and register grid. */
	const double ui_scale = scale > 1.0 ? scale : 1.0;
	const bool wide = !upright && inner >= df_px(560.0, ui_scale) * 2 + gap;
	const bool beside_registers = wide && detail >= 4;
	const bool paired = wide && detail == 3;
	const int32_t out_h = pad * 2 + lh + df_px(8.0, scale) + df_px(90.0, scale);
	const int32_t section_w = wide ? (inner - gap) / 2 : inner;
	if (detail >= 4 && !l.registers_by_voice)
	{
		l.fits = l.fits && section_w >= grid_w;
	}
	if (detail >= 2)
	{
		l.fits = l.fits && section_w >= sid_text_width(text, code_font, df_tt(DF_T_SID_OUTPUT));
	}
	if (detail >= 3)
	{
		const int32_t column_gap = df_px(24.0, scale);
		const int32_t badge_w = df_max_i32(df_px(30.0, scale),
		                                   sid_text_width(text, code_font, df_cs("V3")) + df_px(14.0, scale));
		const int32_t badges_w = badge_w * 6 + row_gap * 4 + column_gap;
		const int32_t bar_w = df_max_i32(df_px(60.0, scale), sid_text_width(text, code_font, df_cs("CUTOFF")));
		const int32_t label_w = df_max_i32(df_px(80.0, scale), sid_text_width(text, code_font, df_tt(DF_T_SID_VOLUME)) +
		                                                           df_px(12.0, scale));
		const int32_t volume_w = label_w + df_px(3.0, scale) * 14 + (df_px(1.0, scale) * 2 + 1) * 15;
		l.filter_wraps = section_w < df_px(560.0, scale) || section_w - pad * 2 < badges_w + (bar_w + column_gap) * 2;
		l.fits = l.fits && section_w >= sid_text_width(text, code_font, df_tt(DF_T_SID_FILTER)) &&
		         section_w - pad * 2 >= df_max_i32(volume_w, df_max_i32(badges_w, bar_w * 2 + column_gap));
	}
	const int32_t badge_row_h = l.filter_wraps ? lh + df_px(8.0, scale) + df_px(10.0, scale) : 0;
	const int32_t flt_h = pad * 2 + lh + df_px(8.0, scale) + (lh * 2 + df_px(18.0, scale)) + badge_row_h + row_gap * 2 +
	                      df_max_i32(lh, df_px(24.0, scale));
	const int32_t reg_h = pad * 2 + lh + df_px(8.0, scale) + DF_SID_REG_ROWS * cell_h +
	                      (DF_SID_REG_ROWS - 1) * cell_gap;

	if (beside_registers)
	{
		y += gap;
		const int32_t left_w = (inner - gap) / 2;
		const int32_t right_x = x0 + left_w + gap;
		const int32_t stack_h = out_h + gap + flt_h;
		const int32_t row_h = df_max_i32(stack_h, reg_h);
		l.output = (ld_rect){x0, y, x0 + left_w, y + out_h};
		l.filter = (ld_rect){x0, l.output.bottom + gap, x0 + left_w, l.output.bottom + gap + flt_h};
		l.registers = (ld_rect){right_x, y, x1, y + row_h};
		y += row_h;
	}
	else if (paired)
	{
		y += gap;
		const int32_t left_w = (inner - gap) / 2;
		const int32_t row_h = df_max_i32(out_h, flt_h);
		l.output = (ld_rect){x0, y, x0 + left_w, y + row_h};
		l.filter = (ld_rect){x0 + left_w + gap, y, x1, y + row_h};
		y += row_h;
	}
	else
	{
		if (detail >= 2)
		{
			y += gap;
			l.output = (ld_rect){x0, y, x1, y + out_h};
			y += out_h;
		}
		if (detail >= 3)
		{
			y += gap;
			l.filter = (ld_rect){x0, y, x1, y + flt_h};
			y += flt_h;
		}
		if (detail >= 4 && !l.registers_by_voice)
		{
			y += gap;
			l.registers = (ld_rect){x0, y, x1, y + reg_h};
			y += reg_h;
		}
	}

	l.height = y - bounds.top;
	l.panel.bottom = l.panel.top + l.height;
	l.fits = l.fits && l.panel.bottom <= bounds.bottom;
	return l;
}

df_sid_monitor_geometry df_sid_fit_monitor(ld_rect bounds, double scale, int32_t songs, draw_text_cache* text,
                                           draw_font code_font, int32_t button_text, double* out_used_scale,
                                           bool controls, bool upright)
{
	const double smallest = scale * 0.75;
	int32_t detail = 0;
	double used = smallest;

	/* A few stable font sizes, rather than a different font for every pixel of a resize. */
	for (int32_t eighth = 16; eighth > 8 && !upright; --eighth)
	{
		const double larger = scale * (double)eighth / 8.0;
		if (bounds.right - bounds.left < df_px(1128.0, larger) || bounds.bottom - bounds.top < df_px(400.0, larger))
		{
			continue;
		}
		const draw_font font = df_monitor_font_code(text, (float)larger);
		if (font != 0)
		{
			const int32_t buttons = controls ? df_max_i32(button_text, sid_button_text(text, font)) : 0;
			const df_sid_monitor_geometry enlarged = df_sid_layout_monitor(bounds, larger, songs, text, font, 4,
			                                                               buttons, controls, upright);
			if (enlarged.fits)
			{
				if (out_used_scale != NULL)
				{
					*out_used_scale = larger;
				}
				bounds.top += (bounds.bottom - bounds.top - enlarged.height) / 2;
				return df_sid_layout_monitor(bounds, larger, songs, text, font, 4, buttons, controls, upright);
			}
		}
	}

	for (int32_t d = 4; d >= 0; --d)
	{
		if (df_sid_layout_monitor(bounds, scale, songs, text, code_font, d, button_text, controls, upright).fits)
		{
			detail = d;
			used = scale;
			break;
		}
		if (df_sid_layout_monitor(bounds, smallest, songs, text, code_font, d, button_text, controls, upright).fits)
		{
			double fits = smallest;
			double overflows = scale;
			for (int i = 0; i < 10; ++i)
			{
				const double mid = (fits + overflows) / 2.0;
				if (df_sid_layout_monitor(bounds, mid, songs, text, code_font, d, button_text, controls, upright).fits)
				{
					fits = mid;
				}
				else
				{
					overflows = mid;
				}
			}
			detail = d;
			used = fits;
			break;
		}
	}

	if (out_used_scale != NULL)
	{
		*out_used_scale = used;
	}
	const df_sid_monitor_geometry fitted = df_sid_layout_monitor(bounds, used, songs, text, code_font, detail,
	                                                             button_text, controls, upright);
	if (!fitted.fits) return fitted;
	bounds.top += (bounds.bottom - bounds.top - fitted.height) / 2;
	return df_sid_layout_monitor(bounds, used, songs, text, code_font, detail, button_text, controls, upright);
}

df_sid_activity df_sid_register_activity(const c64_sid_frame_state* frames, size_t count)
{
	df_sid_activity result;
	memset(&result, 0, sizeof result);
	if (frames == NULL || count < 2)
	{
		return result;
	}

	for (size_t f = 1; f < count; ++f)
	{
		const float age = (float)(count - 1 - f);
		const float strength = 1.0f - age / (float)DF_SID_ACTIVITY_FRAMES;
		if (strength <= 0.0f)
		{
			continue;
		}
		for (int32_t r = 0; r < C64_SID_REGISTER_COUNT; ++r)
		{
			if (frames[f].regs[r] != frames[f - 1].regs[r] && strength > result.values[r])
			{
				result.values[r] = strength;
			}
		}
	}
	return result;
}

void df_sid_monitor_init(df_sid_monitor_state* s, struct df_display_state* display, bool has_controls,
                         bool other_screen)
{
	memset(s, 0, sizeof *s);
	s->canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_KEYS | UI_CANVAS_STEP | UI_CANVAS_SNAPSHOT;
	s->canvas.cursor = UI_CURSOR_ARROW;
	s->display = display;
	s->has_controls = has_controls;
	s->other_screen = other_screen;
	s->used_scale = 1.0;
	s->built_position = -1.0;
}

void df_sid_monitor_set_upright(df_sid_monitor_state* s, bool upright)
{
	if (s != NULL)
	{
		s->upright = upright;
	}
}

int32_t df_sid_monitor_measure_height(df_sid_monitor_state* s, draw_text_cache* text, float scale, int32_t width_limit)
{
	if (s == NULL)
	{
		return 0;
	}
	const int32_t songs = sid_song_count(s);
	s->measured_songs = songs;
	const draw_font code_font = df_monitor_font_code(text, scale);
	const int32_t button_text = s->has_controls ? sid_button_text(text, code_font) : 0;
	const ld_rect b = {0, 0, width_limit, 100000};
	const df_sid_monitor_geometry l = df_sid_layout_monitor(b, (double)scale, songs, text, code_font, 4, button_text,
	                                                        s->has_controls, s->upright);
	return l.height;
}

static void sid_update_layout(df_sid_monitor_state* s, draw_text_cache* text, ld_rect bounds, float scale, bool force)
{
	const draw_font code_font = df_monitor_font_code(text, scale);
	const int32_t line_height = df_monitor_line_height(text, code_font);
	const int32_t button_text = s->has_controls ? sid_button_text(text, code_font) : 0;
	const int32_t songs = sid_song_count(s);

	if (!force && rect_eq(s->layout_bounds, bounds) && s->layout_scale == (double)scale &&
	    s->layout_line_height == line_height && s->layout_button_width == button_text && s->layout_songs == songs &&
	    s->layout_upright == s->upright)
	{
		return;
	}

	s->drawn = df_sid_fit_monitor(bounds, (double)scale, songs, text, code_font, button_text, &s->used_scale,
	                              s->has_controls, s->upright);
	s->layout_bounds = bounds;
	s->layout_scale = (double)scale;
	s->layout_line_height = line_height;
	s->layout_button_width = button_text;
	s->layout_songs = songs;
	s->layout_upright = s->upright;
}

static void draw_voice_trace(const ui_paint_event* p, const sid_voice_view* voice, ld_rect shape, int32_t col_w,
                             int32_t thickness, draw_color color)
{
	if (!rect_empty(shape) && p->scratch != NULL)
	{
		const size_t cols = (size_t)df_max_i32(1, (shape.right - shape.left) / col_w);
		int32_t* ys = (int32_t*)dd_arena_alloc(p->scratch, cols * sizeof(int32_t), 4);
		if (ys != NULL)
		{
			build_voice_shape(voice, shape, ys, cols);
			draw_trace(p->rec, shape, ys, cols, thickness, color);
		}
	}
}

void df_sid_monitor_paint(df_sid_monitor_state* s, ui_view* view, const ui_paint_event* p)
{
	if (s == NULL || p == NULL || p->rec == NULL)
	{
		return;
	}

	if (s->display != NULL)
	{
		df_display_state_update_for_present(s->display, df_view_state_instance(), p->now);
	}

	const float scale = p->scale > 0.0f ? p->scale : 1.0f;
	sid_update_layout(s, p->text, p->pixels, scale, false);

	if (sid_song_count(s) != s->measured_songs)
	{
		s->measured_songs = sid_song_count(s);
		if (s->has_controls)
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT);
		}
	}
	(void)view;

	const df_sid_monitor_geometry* l = &s->drawn;
	if (!l->fits)
	{
		s->pressed = false;
		s->canvas.cursor = UI_CURSOR_ARROW;
		return;
	}

	df_monitor_colors colors;
	df_monitor_colors_resolve(df_ui_app() != NULL ? df_ui_app()->theme : NULL, &colors);

	const double used_scale = s->used_scale > 0.0 ? s->used_scale : (double)scale;
	const draw_font code_font = df_monitor_font_code(p->text, used_scale > (double)scale ? (float)used_scale : scale);
	const int32_t line_height = df_monitor_line_height(p->text, code_font);
	const int32_t lh = df_max_i32(line_height, df_px(10.0, used_scale));
	const int32_t pad = sid_padding(l->compact, used_scale);
	const int32_t radius2 = df_px(2.0, used_scale);
	const int32_t radius3 = df_px(3.0, used_scale);
	const int32_t thickness = df_px(2.0, used_scale);
	const int32_t col_w = df_px(1.0, used_scale);
	const int32_t inset = df_px(1.0, used_scale);
	const draw_highlight_view no_hl = {NULL, 0};

	draw_list_clip_push(p->rec, p->pixels);

	/* Draw panel backgrounds. */
	if (!rect_empty(l->tunes))
	{
		df_monitor_draw_panel(p, l->tunes, &colors, 1.0f);
	}
	for (int32_t v = 0; v < 3; ++v)
	{
		df_monitor_draw_panel(p, l->voices[v], &colors, 1.0f);
	}
	if (!rect_empty(l->output))
	{
		df_monitor_draw_panel(p, l->output, &colors, 1.0f);
	}
	if (!rect_empty(l->filter))
	{
		df_monitor_draw_panel(p, l->filter, &colors, 1.0f);
	}
	if (!rect_empty(l->registers))
	{
		df_monitor_draw_panel(p, l->registers, &colors, 1.0f);
	}

	c64_sid_render* sid = (s->display != NULL && s->display->sid != NULL) ? df_av_sid_render_handle(s->display->sid)
	                                                                      : NULL;
	c64_sid_details details;
	memset(&details, 0, sizeof details);
	details.songs = (uint32_t)s->layout_songs;
	details.song = 1;
	if (sid != NULL)
	{
		details = c64_sid_render_details(sid);
	}

	c64_sid_voice_mix mix;
	memset(&mix, 0, sizeof mix);
	mix.solo = -1;
	if (s->display != NULL)
	{
		mix = s->display->sid_mix;
	}

	const double position = s->display != NULL ? df_display_state_playback_position(s->display, p->now) : 0.0;
	c64_sid_frame_state frames[DF_SID_ACTIVITY_FRAMES + 1];
	size_t frame_count = 0;
	if (sid != NULL)
	{
		frame_count = c64_sid_render_frames_before(sid, position,
		                                           (c64_sid_frame_slice){frames, sizeof frames / sizeof frames[0]});
	}
	c64_sid_frame_state state;
	memset(&state, 0, sizeof state);
	if (frame_count > 0)
	{
		state = frames[frame_count - 1];
	}
	else if (sid != NULL)
	{
		(void)c64_sid_render_frame_at(sid, position, &state);
	}

	s->text_state = state;
	s->text_time = p->now;
	s->built_position = position;

	/* Tune selector. */
	if (!rect_empty(l->tunes))
	{
		df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_PROP_NAME_TRACK), l->tunes_label,
		                     colors.text_muted, no_hl);

		for (size_t i = 0; i < l->tune_chip_count; ++i)
		{
			const bool current = (uint32_t)(i + 1) == details.song;
			char num[16];
			snprintf(num, sizeof num, "%zu", i + 1);
			const draw_color fill = current ? colors.accent : df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f);
			draw_list_fill_rounded_rect(p->rec, l->tune_chips[i], radius3, fill);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, dd_string_cstr(num), l->tune_chips[i],
			                     current ? colors.text : colors.text_muted, no_hl);
		}

		if (!rect_empty(l->tune_counter))
		{
			const draw_color raised = df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f);
			draw_list_fill_rounded_rect(p->rec, l->previous_tune, radius3, raised);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs("<"), l->previous_tune,
			                     details.song > 1 ? colors.text : colors.text_faint, no_hl);
			draw_list_fill_rounded_rect(p->rec, l->next_tune, radius3, raised);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(">"), l->next_tune,
			                     details.song < details.songs ? colors.text : colors.text_faint, no_hl);

			char counter[32];
			snprintf(counter, sizeof counter, "%" PRIu32 "/%" PRIu32, details.song, details.songs);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, dd_string_cstr(counter), l->tune_counter,
			                     colors.text, no_hl);
		}
	}

	/* Voices 1..3. */
	for (int32_t v = 0; v < 3; ++v)
	{
		const ld_rect r = l->voices[v];
		const sid_voice_view voice = decode_voice(&state, v);
		const bool gate = (voice.control & 0x01u) != 0;
		const float a = c64_sid_voice_is_silent(mix, (uint32_t)v) ? DF_SID_SILENCED_ALPHA : 1.0f;
		const int32_t x0 = r.left + pad;
		const int32_t x1 = r.right - pad;
		int32_t y = r.top + pad;

		if (l->controls)
		{
			const bool muted = mix.muted[v];
			const bool soloed = mix.solo == v;
			draw_list_fill_rounded_rect(p->rec, l->mute[v], radius3,
			                            muted ? colors.red : df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f));
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE,
			                     l->short_buttons ? df_cs("M") : df_tt(DF_T_COMMAND_VOLUME0), l->mute[v],
			                     muted ? colors.text : colors.text_muted, no_hl);
			draw_list_fill_rounded_rect(p->rec, l->solo[v], radius3,
			                            soloed ? colors.orange : df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f));
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE,
			                     l->short_buttons ? df_cs("S") : df_tt(DF_T_SID_SOLO), l->solo[v],
			                     soloed ? colors.text : colors.text_muted, no_hl);
		}

		const bool inline_buttons = l->controls && !l->buttons_wrap;
		const c64_sid_label note = c64_sid_note_name(voice.frequency, details.clock_hz);
		const draw_color trace_col = draw_color_with_alpha(gate ? colors.accent_light : colors.text_faint, a);
		if (l->compact)
		{
			char summary[32];
			snprintf(summary, sizeof summary, "V%" PRId32 " %s", v + 1, note.text[0] == '\0' ? "-" : note.text);
			const int32_t right = inline_buttons ? l->mute[v].left - pad : x1;
			const int32_t bottom = l->buttons_wrap ? l->mute[v].top - pad : r.bottom - pad;
			const int32_t top = bottom - lh - pad;
			const int32_t label_right = x0 + sid_text_width(p->text, code_font, df_cs("V3 C#-1"));
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, dd_string_cstr(summary),
			                     (ld_rect){x0, top, label_right, bottom}, draw_color_with_alpha(colors.text, a), no_hl);
			const ld_rect trace = top > y ? (ld_rect){x0, y, x1, top - pad}
			                              : (ld_rect){label_right + pad, y, right, bottom};
			draw_voice_trace(p, &voice, trace, col_w, thickness, trace_col);
			continue;
		}

		const c64_sid_label wave = c64_sid_waveform_name(voice.control);
		const dd_string wave_str = dd_string_cstr(wave.text);
		const int32_t wave_w = df_monitor_measure_text(p->text, code_font, DRAW_TEXT_SINGLE_LINE, wave_str, 10000)
		                           .width +
		                       df_px(12.0, used_scale);

		char vtitle[64];
		const df_fmt_arg varg = df_arg_int(v + 1);
		const dd_string vtitle_s = df_format(df_tt(DF_T_SID_VOICE_FMT), (df_fmt_args){&varg, 1},
		                                     dd_slice_u8_make((uint8_t*)vtitle, sizeof vtitle));
		const int32_t title_w = sid_text_width(p->text, code_font, vtitle_s);
		const bool show_wave = title_w + wave_w + radius3 <= x1 - x0;
		if (title_w > x1 - x0)
		{
			snprintf(vtitle, sizeof vtitle, "V%" PRId32, v + 1);
		}
		df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, title_w > x1 - x0 ? dd_string_cstr(vtitle) : vtitle_s,
		                     (ld_rect){x0, y, show_wave ? x1 - wave_w : x1, y + lh},
		                     draw_color_with_alpha(colors.text, a), no_hl);

		if (show_wave)
		{
			const ld_rect wave_r = {x1 - wave_w, y - radius2, x1, y + lh + radius2};
			draw_list_fill_rounded_rect(p->rec, wave_r, radius3, draw_color_with_alpha(colors.information, a));
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, wave_str, wave_r,
			                     draw_color_with_alpha(colors.text, a), no_hl);
		}

		y += lh + df_px(6.0, used_scale);
		draw_list_fill_rect(p->rec, (ld_rect){x0, y, x1, y + 1}, df_monitor_shade_color(DF_MONITOR_LINE, a));
		y += df_px(3.0, used_scale);

		const ld_rect shape_r = {x0, y, x1, y + df_px(36.0, used_scale)};
		draw_voice_trace(p, &voice, shape_r, col_w, thickness, trace_col);
		y = shape_r.bottom + df_px(8.0, used_scale);

		/* FREQ and ENV meter rows. */
		const int32_t label_w = sid_text_width(p->text, code_font, df_cs("FREQ")) + radius3;
		const int32_t value_w = sid_text_width(p->text, code_font, df_cs("65535")) + radius3;
		const int32_t bar_h = df_px(12.0, used_scale);

		for (int32_t m = 0; m < 2; ++m)
		{
			const char* mlabel = m == 0 ? "FREQ" : "ENV";
			const int32_t mval = m == 0 ? (int32_t)voice.frequency : (int32_t)voice.envelope;
			const double mfrac = m == 0 ? (double)voice.frequency / 65535.0 : (double)voice.envelope / 255.0;
			const draw_color mcol = draw_color_with_alpha(m == 0 ? colors.accent : colors.green, a);

			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, df_cs(mlabel),
			                     (ld_rect){x0, y, x0 + label_w, y + lh}, draw_color_with_alpha(colors.text_muted, a),
			                     no_hl);
			const int32_t bar_top = y + (lh - bar_h) / 2;
			const ld_rect track = {x0 + label_w, bar_top, x1 - value_w, bar_top + bar_h};
			draw_list_fill_rounded_rect(p->rec, track, radius2, df_monitor_shade_color(DF_MONITOR_RAISED, a));
			draw_meter(p->rec, track, mfrac, inset, mcol);

			char vbuf[16];
			snprintf(vbuf, sizeof vbuf, "%" PRId32, mval);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_FAR, dd_string_cstr(vbuf),
			                     (ld_rect){x1 - value_w, y, x1, y + lh}, draw_color_with_alpha(colors.text, a), no_hl);
			y += lh + df_px(6.0, used_scale);
		}

		/* ADSR row. */
		{
			const char* adsr_names[4] = {"A:", "D:", "S:", "R:"};
			const int32_t adsr_vals[4] = {voice.attack, voice.decay, voice.sustain, voice.release};
			int32_t ax = x0;
			for (int32_t k = 0; k < 4; ++k)
			{
				char num[16];
				snprintf(num, sizeof num, "%" PRId32, adsr_vals[k]);
				const dd_string ns = df_cs(adsr_names[k]);
				const dd_string vs = dd_string_cstr(num);
				const int32_t nw = df_monitor_measure_text(p->text, code_font, DRAW_TEXT_SINGLE_LINE, ns, 10000).width;
				const int32_t vw = df_monitor_measure_text(p->text, code_font, DRAW_TEXT_SINGLE_LINE, vs, 10000).width;
				df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, ns, (ld_rect){ax, y, ax + nw, y + lh},
				                     draw_color_with_alpha(colors.text_muted, a), no_hl);
				df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, vs,
				                     (ld_rect){ax + nw, y, ax + nw + vw, y + lh}, draw_color_with_alpha(colors.text, a),
				                     no_hl);
				ax += nw + vw + df_px(12.0, used_scale);
			}
			y += lh + df_px(6.0, used_scale);
		}

		/* Gate and note. */
		{
			const int32_t row_top = inline_buttons ? l->mute[v].top : y;
			const int32_t row_bottom = row_top + lh + df_px(4.0, used_scale);
			const int32_t note_right = inline_buttons ? l->mute[v].left : x1;
			const int32_t gate_w =
				df_monitor_measure_text(p->text, code_font, DRAW_TEXT_SINGLE_LINE, df_cs("GATE"), 10000).width +
				df_px(10.0, used_scale);

			const ld_rect gate_r = {x0, row_top, x0 + gate_w, row_bottom};
			draw_list_fill_rounded_rect(p->rec, gate_r, radius3, df_monitor_shade_color(DF_MONITOR_RAISED, a));
			if (gate)
			{
				draw_list_fill_rect(p->rec, rect_inflate(gate_r, -inset, -inset),
				                    draw_color_with_alpha(colors.green, a));
			}
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs("GATE"), gate_r,
			                     draw_color_with_alpha(colors.text, a), no_hl);
			const dd_string note_s = note.text[0] == '\0' ? df_cs("-") : dd_string_cstr(note.text);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, note_s,
			                     (ld_rect){gate_r.right + df_px(8.0, used_scale), row_top, note_right, row_bottom},
			                     draw_color_with_alpha(colors.text, a), no_hl);
		}
	}

	/* Output scope. */
	if (!rect_empty(l->output))
	{
		const ld_rect r = l->output;
		df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_tt(DF_T_SID_OUTPUT),
		                     (ld_rect){r.left, r.top + pad, r.right, r.top + pad + lh}, colors.text_muted, no_hl);
		const ld_rect scope = {r.left + pad, r.top + pad + lh + df_px(8.0, used_scale), r.right - pad, r.bottom - pad};
		const int32_t mid = (scope.top + scope.bottom) / 2;
		draw_list_fill_rect(p->rec, (ld_rect){scope.left, mid, scope.right, mid + 1},
		                    df_monitor_shade_color(DF_MONITOR_LINE, 1.0f));

		if (sid != NULL && !rect_empty(scope) && p->scratch != NULL)
		{
			int16_t samples[DF_SID_SCOPE_WINDOW];
			const size_t scount = c64_sid_render_samples_before(sid, position,
			                                                    dd_slice_i16_make(samples, DF_SID_SCOPE_WINDOW));
			if (scount > 0)
			{
				const size_t cols = (size_t)df_max_i32(1, (scope.right - scope.left) / col_w);
				int32_t* ys = (int32_t*)dd_arena_alloc(p->scratch, cols * sizeof(int32_t), 4);
				if (ys != NULL)
				{
					build_scope_trace(samples, scount, scope, ys, cols);
					draw_trace(p->rec, scope, ys, cols, thickness, colors.accent_light);
				}
			}
		}
	}

	/* Filter and volume. */
	if (!rect_empty(l->filter))
	{
		const ld_rect r = l->filter;
		const uint8_t* regs = state.regs;
		const int32_t cutoff = (int32_t)((((uint32_t)regs[0x16] << 3) | ((uint32_t)regs[0x15] & 0x07u)) & 0x7FFu);
		const int32_t resonance = (int32_t)(regs[0x17] >> 4);
		const uint8_t routing = regs[0x17];
		const uint8_t mode = regs[0x18];
		const int32_t volume = (int32_t)(mode & 0x0Fu);

		int32_t y = r.top + pad;
		df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_tt(DF_T_SID_FILTER),
		                     (ld_rect){r.left, y, r.right, y + lh}, colors.text_muted, no_hl);
		y += lh + df_px(8.0, used_scale);

		const int32_t x0 = r.left + pad;
		const int32_t x1 = r.right - pad;
		const int32_t column_gap = df_px(24.0, used_scale);
		const int32_t badge_gap = df_px(6.0, used_scale);
		const int32_t badge_w =
			df_max_i32(df_px(30.0, used_scale),
		               df_monitor_measure_text(p->text, code_font, DRAW_TEXT_SINGLE_LINE, df_cs("V3"), 10000).width +
		                   df_px(14.0, used_scale));
		const int32_t badges_w = badge_w * 6 + badge_gap * 4 + column_gap;
		const int32_t bars_w = l->filter_wraps
		                           ? (x1 - x0 - column_gap) / 2
		                           : df_max_i32(df_px(60.0, used_scale), (x1 - x0 - badges_w - column_gap * 2) / 2);

		for (int32_t p_idx = 0; p_idx < 2; ++p_idx)
		{
			const int32_t left = p_idx == 0 ? x0 : x0 + bars_w + column_gap;
			const int32_t right = left + bars_w;
			const char* pname = p_idx == 0 ? "CUTOFF" : "RES";
			const int32_t pval = p_idx == 0 ? cutoff : resonance;
			const double pfrac = p_idx == 0 ? (double)cutoff / 2047.0 : (double)resonance / 15.0;

			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, df_cs(pname), (ld_rect){left, y, right, y + lh},
			                     colors.text_muted, no_hl);
			const ld_rect track = {left, y + lh + df_px(4.0, used_scale), right, y + lh + df_px(14.0, used_scale)};
			draw_list_fill_rounded_rect(p->rec, track, radius2, df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f));
			draw_meter(p->rec, track, pfrac, inset, colors.accent);

			char vbuf[16];
			snprintf(vbuf, sizeof vbuf, "%" PRId32, pval);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, dd_string_cstr(vbuf),
			                     (ld_rect){left, y + lh + df_px(18.0, used_scale), right,
			                               y + lh * 2 + df_px(18.0, used_scale)},
			                     colors.text, no_hl);
		}

		int32_t bx = l->filter_wraps ? x0 : x0 + (bars_w + column_gap) * 2;
		const int32_t badge_top = l->filter_wraps ? y + lh * 2 + df_px(18.0, used_scale) + df_px(10.0, used_scale)
		                                          : y + df_px(8.0, used_scale);
		const char* const lamp_names[6] = {"LP", "BP", "HP", "V1", "V2", "V3"};
		const bool lit[6] = {(mode & 0x10u) != 0,    (mode & 0x20u) != 0,    (mode & 0x40u) != 0,
		                     (routing & 0x01u) != 0, (routing & 0x02u) != 0, (routing & 0x04u) != 0};

		for (int32_t i = 0; i < 6; ++i)
		{
			if (i == 3)
			{
				bx += column_gap - badge_gap;
			}
			const ld_rect lamp_r = {bx, badge_top, bx + badge_w, badge_top + lh + df_px(8.0, used_scale)};
			draw_list_fill_rounded_rect(p->rec, lamp_r, radius3, df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f));
			if (lit[i])
			{
				draw_list_fill_rect(p->rec, rect_inflate(lamp_r, -inset, -inset), colors.accent);
			}
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(lamp_names[i]), lamp_r, colors.text,
			                     no_hl);
			bx += badge_w + badge_gap;
		}

		y += lh * 2 + df_px(18.0, used_scale) + df_px(6.0, used_scale);
		if (l->filter_wraps)
		{
			y += lh + df_px(8.0, used_scale) + df_px(10.0, used_scale);
		}
		draw_list_fill_rect(p->rec, (ld_rect){x0, y, x1, y + 1}, df_monitor_shade_color(DF_MONITOR_LINE, 1.0f));
		y += df_px(6.0, used_scale);

		const int32_t label_w = df_max_i32(
			df_px(80.0, used_scale),
			df_monitor_measure_text(p->text, code_font, DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_SID_VOLUME), 10000).width +
				df_px(12.0, used_scale));
		df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_SID_VOLUME),
		                     (ld_rect){x0, y, x0 + label_w, y + df_max_i32(lh, df_px(24.0, used_scale))},
		                     colors.text_muted, no_hl);
		const int32_t bars_left = x0 + label_w;
		const int32_t step_gap = df_px(3.0, used_scale);
		const int32_t step_w = df_max_i32(1, (x1 - bars_left - step_gap * 14) / 15);

		for (int32_t i = 0; i < 15; ++i)
		{
			const int32_t left = bars_left + i * (step_w + step_gap);
			const ld_rect step_r = {left, y + df_px(2.0, used_scale), left + step_w, y + df_px(22.0, used_scale)};
			draw_list_fill_rounded_rect(p->rec, step_r, radius2, df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f));
			if (i < volume)
			{
				const draw_color step_col = i < 5 ? colors.green : (i < 10 ? colors.orange : colors.red);
				draw_list_fill_rect(p->rec, rect_inflate(step_r, -inset, -inset), step_col);
			}
		}
	}

	/* Register writes grid. */
	if (!rect_empty(l->registers))
	{
		const ld_rect r = l->registers;
		int32_t y = r.top + pad;
		df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_tt(DF_T_SID_REGISTER_WRITES),
		                     (ld_rect){r.left, y, r.right, y + lh}, colors.text_muted, no_hl);
		y += lh + df_px(8.0, used_scale);

		const int32_t x0 = r.left + pad;
		const int32_t x1 = r.right - pad;
		const int32_t cell_gap = df_px(4.0, used_scale);
		const bool by_voice = l->registers_by_voice;
		const int32_t grid_cols = by_voice ? DF_SID_REG_VOICE_COLUMNS : DF_SID_REG_COLUMNS;
		const int32_t grid_rows = by_voice ? DF_SID_REG_VOICE_ROWS : DF_SID_REG_ROWS;
		const int32_t cell_w = (x1 - x0 - cell_gap * (grid_cols - 1)) / grid_cols;
		const int32_t cell_h = (r.bottom - pad - y - cell_gap * (grid_rows - 1)) / grid_rows;
		const df_sid_activity activity = df_sid_register_activity(frames, frame_count);

		for (int32_t i = 0; i < C64_SID_REGISTER_COUNT; ++i)
		{
			const ld_point at = register_cell(i, by_voice);
			const int32_t left = x0 + at.x * (cell_w + cell_gap);
			const int32_t top = y + at.y * (cell_h + cell_gap);
			const ld_rect cell = {left, top, left + cell_w, top + cell_h};

			draw_list_fill_rounded_rect(p->rec, cell, radius2, df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f));
			if (activity.values[i] > 0.0f)
			{
				draw_list_fill_rect(p->rec, rect_inflate(cell, -inset, -inset),
				                    draw_color_with_alpha(colors.accent, activity.values[i]));
			}

			const int32_t name_top = cell.top + df_px(4.0, used_scale);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(DF_SID_REGISTER_NAMES[i]),
			                     (ld_rect){cell.left, name_top, cell.right, name_top + lh}, colors.text_muted, no_hl);

			char hbuf[8];
			snprintf(hbuf, sizeof hbuf, "%02X", (uint32_t)state.regs[i]);
			df_monitor_draw_text(p, code_font, DRAW_TEXT_SINGLE_LINE_CENTRE, dd_string_cstr(hbuf),
			                     (ld_rect){cell.left, name_top + lh, cell.right, cell.bottom - df_px(4.0, used_scale)},
			                     colors.text, no_hl);
		}
	}

	draw_list_clip_pop(p->rec);
}

static df_sid_part sid_part_at(const df_sid_monitor_state* s, ld_point pt)
{
	df_sid_part none = {DF_SID_PART_NONE, 0};
	if (!s->has_controls)
	{
		return none;
	}
	const df_sid_monitor_geometry* l = &s->drawn;
	for (size_t i = 0; i < l->tune_chip_count; ++i)
	{
		if (rect_contains(l->tune_chips[i], pt))
		{
			return (df_sid_part){DF_SID_PART_TUNE_CHIP, (int32_t)i};
		}
	}
	if (!rect_empty(l->previous_tune) && rect_contains(l->previous_tune, pt))
	{
		return (df_sid_part){DF_SID_PART_PREV_TUNE, 0};
	}
	if (!rect_empty(l->next_tune) && rect_contains(l->next_tune, pt))
	{
		return (df_sid_part){DF_SID_PART_NEXT_TUNE, 0};
	}
	for (int32_t v = 0; v < 3; ++v)
	{
		if (!rect_empty(l->mute[v]) && rect_contains(l->mute[v], pt))
		{
			return (df_sid_part){DF_SID_PART_MUTE, v};
		}
		if (!rect_empty(l->solo[v]) && rect_contains(l->solo[v], pt))
		{
			return (df_sid_part){DF_SID_PART_SOLO, v};
		}
	}
	return none;
}

static void sid_invoke_part(df_sid_monitor_state* s, ui_view* view, df_sid_part part)
{
	if (s->display == NULL)
	{
		return;
	}
	switch (part.kind)
	{
	case DF_SID_PART_NONE: df_frame_invoke(DF_CMD_PLAY); break;
	case DF_SID_PART_TUNE_CHIP: df_view_state_select_sid_song(df_view_state_instance(), part.index + 1); break;
	case DF_SID_PART_PREV_TUNE:
	case DF_SID_PART_NEXT_TUNE:
		if (s->display->sid != NULL)
		{
			c64_sid_render* h = df_av_sid_render_handle(s->display->sid);
			if (h != NULL)
			{
				const c64_sid_details d = c64_sid_render_details(h);
				const int32_t delta = part.kind == DF_SID_PART_NEXT_TUNE ? 1 : -1;
				const int32_t song = df_clamp_i32((int32_t)d.song + delta, 1, (int32_t)d.songs);
				if (song != (int32_t)d.song)
				{
					df_view_state_select_sid_song(df_view_state_instance(), song);
				}
			}
		}
		break;
	case DF_SID_PART_MUTE:
	{
		df_view_state* vs = df_view_state_instance();
		if (vs->display != s->display)
		{
			return;
		}
		c64_sid_voice_mix mix = s->display->sid_mix;
		mix.muted[part.index] = !mix.muted[part.index];
		df_view_state_mix_sid_voices(vs, &mix);
		break;
	}
	case DF_SID_PART_SOLO:
	{
		df_view_state* vs = df_view_state_instance();
		if (vs->display != s->display)
		{
			return;
		}
		c64_sid_voice_mix mix = s->display->sid_mix;
		mix.solo = mix.solo == part.index ? -1 : part.index;
		df_view_state_mix_sid_voices(vs, &mix);
		break;
	}
	}
	if (view != NULL && s->canvas.control.row != 0)
	{
		s->canvas.updates += 1;
		ui_update(view, s->canvas.control.row);
	}
}

uint32_t df_sid_monitor_pointer(df_sid_monitor_state* s, ui_view* view, const ui_input* in)
{
	if (s == NULL || in == NULL || s->other_screen || !s->has_controls || !s->drawn.fits)
	{
		return UI_DEFAULT;
	}
	const float scale = (view != NULL && view->scale > 0.0f) ? view->scale : 1.0f;
	const ld_point pt = {s->layout_bounds.left + df_round_i32((double)in->at.x * (double)scale),
	                     s->layout_bounds.top + df_round_i32((double)in->at.y * (double)scale)};

	if (in->kind == (uint16_t)UI_IN_POINTER_LEAVE)
	{
		s->hot = (df_sid_part){DF_SID_PART_NONE, 0};
		s->tracked = (df_sid_part){DF_SID_PART_NONE, 0};
		s->pressed = false;
		s->canvas.cursor = UI_CURSOR_ARROW;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_MOVE)
	{
		const df_sid_part under = sid_part_at(s, pt);
		s->hot = under;
		s->canvas.cursor = under.kind != DF_SID_PART_NONE ? UI_CURSOR_LINK : UI_CURSOR_ARROW;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_DOWN && in->button == (uint16_t)UI_POINTER_LEFT)
	{
		s->tracked = sid_part_at(s, pt);
		s->pressed = true;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_UP && in->button == (uint16_t)UI_POINTER_LEFT)
	{
		const bool was_pressed = s->pressed;
		const df_sid_part tracked = s->tracked;
		s->pressed = false;
		s->tracked = (df_sid_part){DF_SID_PART_NONE, 0};
		if (was_pressed)
		{
			const df_sid_part under = sid_part_at(s, pt);
			if (under.kind == tracked.kind && under.index == tracked.index)
			{
				sid_invoke_part(s, view, under);
			}
		}
		return UI_DONE;
	}
	return UI_DEFAULT;
}

uint32_t df_sid_monitor_key(df_sid_monitor_state* s, ui_view* view, const ui_input* in)
{
	if (s == NULL || in == NULL || !s->has_controls)
	{
		return UI_DEFAULT;
	}
	if (in->kind == (uint16_t)UI_IN_KEY_DOWN && in->key == ' ')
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

uint32_t df_sid_monitor_step(df_sid_monitor_state* s, ui_view* view, const ui_step* step)
{
	if (s == NULL || view == NULL || step == NULL || s->display == NULL || s->display->sid == NULL)
	{
		return UI_DEFAULT;
	}

	c64_sid_render* sid = df_av_sid_render_handle(s->display->sid);
	if (sid == NULL)
	{
		return UI_DEFAULT;
	}

	if (s->text_time > 0.0 && step->now - s->text_time > 2.0)
	{
		return UI_DEFAULT;
	}

	const double pos = df_display_state_playback_position(s->display, step->now);
	bool redraw = pos != s->built_position;

	if (!redraw && step->now - s->text_time >= DF_SID_TEXT_REFRESH_SECONDS)
	{
		c64_sid_frame_state now;
		if (c64_sid_render_frame_at(sid, pos, &now))
		{
			if (memcmp(now.regs, s->text_state.regs, sizeof now.regs) != 0 ||
			    memcmp(now.envelope, s->text_state.envelope, sizeof now.envelope) != 0)
			{
				redraw = true;
			}
		}
	}

	if (redraw && s->canvas.control.row != 0)
	{
		s->canvas.updates += 1;
		ui_update(view, s->canvas.control.row);
		return UI_DONE;
	}
	return UI_DEFAULT;
}

uint32_t df_sid_monitor_snapshot(const df_sid_monitor_state* s, ui_reply* reply)
{
	if (s == NULL || reply == NULL || !s->drawn.fits)
	{
		return UI_DEFAULT;
	}
	const float scale = s->layout_scale > 0.0 ? (float)s->layout_scale : 1.0f;
	const df_sid_monitor_geometry* l = &s->drawn;
	const c64_sid_voice_mix mix = s->display != NULL ? s->display->sid_mix
	                                                 : (c64_sid_voice_mix){{false, false, false}, -1};

	uint32_t next_idx = 0;
	uint64_t next_key = 1;

	/* Tune chips or prev/next. */
	for (size_t i = 0; i < l->tune_chip_count; ++i)
	{
		char name[32];
		snprintf(name, sizeof name, "Tune %zu", i + 1);
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = next_key++;
		n.name = dd_string_cstr(name);
		n.bounds = rect_to_dips(l->tune_chips[i], scale);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
		next_idx++;
	}
	if (!rect_empty(l->previous_tune))
	{
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = next_key++;
		n.name = df_cs("Previous tune");
		n.bounds = rect_to_dips(l->previous_tune, scale);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
		next_idx++;
	}
	if (!rect_empty(l->next_tune))
	{
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = next_key++;
		n.name = df_cs("Next tune");
		n.bounds = rect_to_dips(l->next_tune, scale);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
		next_idx++;
	}

	/* Voices and their mute/solo buttons. */
	for (int32_t v = 0; v < 3; ++v)
	{
		const sid_voice_view vv = decode_voice(&s->text_state, v);
		char vname[32];
		char vval[64];
		snprintf(vname, sizeof vname, "SID Voice %" PRId32, v + 1);
		snprintf(vval, sizeof vval, "FREQ %" PRIu16 ", ENV %" PRIu8, vv.frequency, vv.envelope);

		const uint32_t vparent = next_idx;
		ui_access_node vn;
		memset(&vn, 0, sizeof vn);
		vn.key = next_key++;
		vn.name = dd_string_cstr(vname);
		vn.value = dd_string_cstr(vval);
		vn.bounds = rect_to_dips(l->voices[v], scale);
		vn.role = UI_ROLE_GROUP;
		vn.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &vn);
		next_idx++;

		if (!rect_empty(l->mute[v]))
		{
			ui_access_node mn;
			memset(&mn, 0, sizeof mn);
			mn.key = next_key++;
			mn.state = UI_STATE_CHECKABLE | (mix.muted[v] ? UI_STATE_CHECKED : 0u);
			mn.name = df_tt(DF_T_COMMAND_VOLUME0);
			mn.bounds = rect_to_dips(l->mute[v], scale);
			mn.role = UI_ROLE_TOGGLE_BUTTON;
			mn.parent = vparent;
			(void)ui_reply_node(reply, &mn);
			next_idx++;
		}
		if (!rect_empty(l->solo[v]))
		{
			ui_access_node sn;
			memset(&sn, 0, sizeof sn);
			sn.key = next_key++;
			sn.state = UI_STATE_CHECKABLE | (mix.solo == v ? UI_STATE_CHECKED : 0u);
			sn.name = df_tt(DF_T_SID_SOLO);
			sn.bounds = rect_to_dips(l->solo[v], scale);
			sn.role = UI_ROLE_TOGGLE_BUTTON;
			sn.parent = vparent;
			(void)ui_reply_node(reply, &sn);
			next_idx++;
		}
	}

	return UI_ANSWERED;
}

void df_sid_monitor_tune_changed(df_sid_monitor_state* s, ui_view* view)
{
	if (s == NULL)
	{
		return;
	}
	memset(&s->text_state, 0, sizeof s->text_state);
	s->text_time = 0.0;
	s->built_position = -1.0;
	s->layout_songs = 0;
	if (view != NULL && s->canvas.control.row != 0)
	{
		s->canvas.updates += 1;
		ui_update(view, s->canvas.control.row);
	}
}
