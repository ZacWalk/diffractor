// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Commodore 64 in the media pane: the listing of a disk, a tape or a program file, whose rows run
// what they name; a cartridge, drawn as one with its title on its label; and the machine running either, with
// the way back. The machine itself is lib64's c64_session (lib64/host/session.h).

#include "ui_c64.h"
#include "app.h"
#include "app_commands.h"
#include "app_icons.h"
#include "app_text.h"
#include "model_display.h"
#include "ui_music.h"

#include "lib64/roms.h"
#include "libdesktop/draw/paint.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/text/strings.h"

#include <math.h>
#include <stdio.h>

static const uint32_t DF_C64_BLUE_BGRX = UINT32_C(0x00211BAE);       /* rgb(33, 27, 174) */
static const uint32_t DF_C64_LIGHT_BLUE_BGRX = UINT32_C(0x005F53FE); /* rgb(95, 83, 254) */

/* Cartridge shell dimensions in millimetres and perspective ratios. */
static const double DF_SHELL_WIDTH = 68.5;
static const double DF_SHELL_LENGTH = 89.0;
static const double DF_BOARD_WIDTH = 57.1;
static const double DF_DEPTH_X = 0.10;
static const double DF_DEPTH_Y = 0.13;
static const double DF_BOARD_REACH = 0.12;

static double cartridge_aspect(void)
{
	return (DF_DEPTH_Y + DF_SHELL_LENGTH / DF_SHELL_WIDTH + DF_BOARD_REACH - DF_DEPTH_Y / 2.0) / (1.0 + DF_DEPTH_X);
}

static bool c64_rect_empty(ld_rect r)
{
	return r.right <= r.left || r.bottom <= r.top;
}

static bool c64_rect_contains(ld_rect r, ld_point pt)
{
	return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
}

static ld_rect c64_rect_inflate(ld_rect r, int32_t dx, int32_t dy)
{
	return (ld_rect){r.left - dx, r.top - dy, r.right + dx, r.bottom + dy};
}

static ld_rectf c64_rect_to_dips(ld_rect r, float scale)
{
	const float s = scale > 0.0f ? scale : 1.0f;
	return (ld_rectf){(float)r.left / s, (float)r.top / s, (float)(r.right - r.left) / s,
	                  (float)(r.bottom - r.top) / s};
}

static int32_t button_height(draw_text_cache* text, float scale)
{
	const draw_font dlg = df_monitor_font_dialog(text, scale);
	const int32_t lh = df_monitor_line_height(text, dlg);
	return lh + df_px(8.0, (double)scale);
}

static int32_t button_width(draw_text_cache* text, float scale, dd_string label)
{
	const draw_font dlg = df_monitor_font_dialog(text, scale);
	return df_monitor_measure_text(text, dlg, DRAW_TEXT_SINGLE_LINE, label, 10000).width + df_px(16.0, (double)scale);
}

static int32_t start_button_width(draw_text_cache* text, float scale)
{
	const draw_font dlg = df_monitor_font_dialog(text, scale);
	const int32_t icon_cxy = df_px(16.0, (double)scale);
	const int32_t pad1 = df_px(2.0, (double)scale);
	const int32_t pad2 = df_px(4.0, (double)scale);
	return df_monitor_measure_text(text, dlg, DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_C64_START), 10000).width + icon_cxy +
	       pad1 + pad2 * 4;
}

/* Whether the file on display was opened from an archive's listing, which Back returns to. */
static bool has_back(const df_display_state* display)
{
	return display != NULL && display->c64_member != 0;
}

/* Places Back and Start side by side, centred in bounds; either is left empty when it is not shown. */
static void place_buttons(const ui_paint_event* p, float scale, int32_t top, bool back, int32_t start_width,
                          ld_rect* back_bounds, ld_rect* start_bounds)
{
	const int32_t height = button_height(p->text, scale);
	const int32_t back_width = back ? button_width(p->text, scale, df_tt(DF_T_COMMAND_BROWSE_BACK)) : 0;
	const int32_t gap = back && start_width > 0 ? df_px(8.0, (double)scale) : 0;
	const int32_t total = back_width + gap + start_width;
	const int32_t left = p->pixels.left + ((p->pixels.right - p->pixels.left) - total) / 2;
	*back_bounds = (ld_rect){0, 0, 0, 0};
	*start_bounds = (ld_rect){0, 0, 0, 0};
	if (back)
	{
		*back_bounds = (ld_rect){left, top, left + back_width, top + height};
	}
	if (start_width > 0)
	{
		const int32_t x = left + back_width + gap;
		*start_bounds = (ld_rect){x, top, x + start_width, top + height};
	}
}

static void draw_c64_button(const ui_paint_event* p, dd_string text, ld_rect r, bool hot, bool pressed,
                            const df_monitor_colors* colors)
{
	const float scale = p->scale > 0.0f ? p->scale : 1.0f;
	const int32_t radius = df_px(3.0, (double)scale);
	draw_color fill = df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f);
	if (pressed)
	{
		fill = df_monitor_shade_color(DF_MONITOR_SUNKEN, 1.0f);
	}
	else if (hot)
	{
		fill = draw_color_with_alpha(colors->accent, 0.45f);
	}
	draw_list_fill_rounded_rect(p->rec, r, radius, fill);
	const draw_font dlg = df_monitor_font_dialog(p->text, scale);
	const draw_highlight_view no_hl = {NULL, 0};
	df_monitor_draw_text(p, dlg, DRAW_TEXT_SINGLE_LINE_CENTRE, text, r, colors->text, no_hl);
}

static void draw_start_button(const ui_paint_event* p, ld_rect r, bool hot, bool pressed,
                              const df_monitor_colors* colors)
{
	const float scale = p->scale > 0.0f ? p->scale : 1.0f;
	const int32_t radius = df_px(3.0, (double)scale);
	draw_color fill = df_monitor_shade_color(DF_MONITOR_RAISED, 1.0f);
	if (pressed)
	{
		fill = df_monitor_shade_color(DF_MONITOR_SUNKEN, 1.0f);
	}
	else if (hot)
	{
		fill = draw_color_with_alpha(colors->accent, 0.45f);
	}
	draw_list_fill_rounded_rect(p->rec, r, radius, fill);

	const draw_font dlg = df_monitor_font_dialog(p->text, scale);
	const draw_font icon_font = df_monitor_font_icon(p->text, scale);
	const int32_t icon_cxy = df_px(16.0, (double)scale);
	const int32_t pad1 = df_px(2.0, (double)scale);
	const dd_string label_s = df_tt(DF_T_C64_START);
	const int32_t label_w = df_monitor_measure_text(p->text, dlg, DRAW_TEXT_SINGLE_LINE, label_s, r.right - r.left)
	                            .width;
	const int32_t left = r.left + ((r.right - r.left) - (icon_cxy + pad1 + label_w)) / 2;
	const ld_rect icon_r = {left, r.top, left + icon_cxy, r.bottom};
	df_monitor_draw_icon(p, icon_font, DF_ICON_PLAY, icon_r, colors->text);
	const draw_highlight_view no_hl = {NULL, 0};
	df_monitor_draw_text(p, dlg, DRAW_TEXT_SINGLE_LINE, label_s,
	                     (ld_rect){icon_r.right + pad1, r.top, r.right, r.bottom}, colors->text, no_hl);
}

static int32_t cartridge_width(float scale, int32_t inner)
{
	const int32_t least = df_min_i32(inner, df_px(150.0, (double)scale));
	const int32_t target = (inner * 9) / 20;
	const int32_t most = df_max_i32(least, df_px(260.0, (double)scale));
	return df_clamp_i32(target, least, most);
}

static int32_t cartridge_height(int32_t width)
{
	return df_round_i32((double)width * cartridge_aspect());
}

static int32_t cartridge_shadow(ld_rect r)
{
	const int32_t w = r.right - r.left;
	return df_max_i32(4, w / 28);
}

static dd_string port_label(uint32_t port, dd_slice_u8 out)
{
	const df_fmt_arg arg = df_arg_int((int64_t)port);
	return df_format(df_tt(DF_T_C64_JOYSTICK_PORT_FMT), (df_fmt_args){&arg, 1}, out);
}

ld_size df_fit_c64_picture(ld_size avail, bool* out_whole)
{
	if (avail.width <= 0 || avail.height <= 0)
	{
		if (out_whole != NULL)
		{
			*out_whole = true;
		}
		return (ld_size){0, 0};
	}

	const double sx = (double)avail.width / (double)C64_FRAME_WIDTH;
	const double sy = (double)avail.height / (double)C64_FRAME_HEIGHT;
	const double scale = sx < sy ? sx : sy;
	if (out_whole != NULL)
	{
		*out_whole = scale == floor(scale);
	}
	return (ld_size){df_max_i32(1, df_round_i32((double)C64_FRAME_WIDTH * scale)),
	                 df_max_i32(1, df_round_i32((double)C64_FRAME_HEIGHT * scale))};
}

bool df_is_c64_cartridge(const df_file_type* type)
{
	return type != NULL && df_file_type_has_trait(type, DF_FILE_TRAIT_COMMODORE) &&
	       df_text_ieq(type->extension, df_cs("crt"));
}

dd_string df_c64_cartridge_title(const c64_listing* listing, dd_string file_name, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	char raw[DF_C64_CARTRIDGE_TITLE_CAP];
	size_t raw_len = 0;

	if (listing != NULL)
	{
		const c64_listing_row_list rows = c64_listing_rows(listing);
		if (rows.len == 1)
		{
			const dd_view_u8 name = c64_listing_row_name(listing, rows.p);
			for (size_t i = 0; i < name.len && raw_len + 1 < sizeof raw; ++i)
			{
				const uint8_t c = name.p[i];
				if (c >= 0x20u && c < 0x7Fu)
				{
					raw[raw_len++] = (char)c;
				}
			}
		}
	}

	dd_string title = txt_str_trim(dd_string_make((const uint8_t*)raw, raw_len));
	if (title.len == 0)
	{
		title = txt_str_trim(file_name);
	}

	const dd_string copied = df_text_copy(out, title);
	for (size_t i = 0; i < copied.len; ++i)
	{
		if (out.p[i] >= (uint8_t)'a' && out.p[i] <= (uint8_t)'z')
		{
			out.p[i] = (uint8_t)(out.p[i] - (uint8_t)'a' + (uint8_t)'A');
		}
	}
	return copied;
}

void df_draw_c64_cartridge(const ui_paint_event* p, ld_rect r, dd_string title, bool hot)
{
	if (p == NULL || p->rec == NULL)
	{
		return;
	}
	const double rw = (double)(r.right - r.left);
	const double rh = (double)(r.bottom - r.top);
	const double aspect = cartridge_aspect();
	const double fw1 = rw / (1.0 + DF_DEPTH_X);
	const double fw2 = rh / (aspect * (1.0 + DF_DEPTH_X));
	const double face_w = fw1 < fw2 ? fw1 : fw2;
	if (face_w < 24.0)
	{
		return;
	}

	const float scale = p->scale > 0.0f ? p->scale : 1.0f;
	const int32_t line = df_max_i32(1, df_round_i32((double)scale));

	const double dx = face_w * DF_DEPTH_X;
	const double dy = face_w * DF_DEPTH_Y;
	const double face_h = face_w * DF_SHELL_LENGTH / DF_SHELL_WIDTH;
	const double drawn_w = face_w + dx;
	const double drawn_h = drawn_w * aspect;
	const double fl = (double)r.left + (rw - drawn_w) / 2.0;
	const double ft = (double)r.top + (rh - drawn_h) / 2.0 + dy;
	const double fr = fl + face_w;
	const double fb = ft + face_h;

	const uint32_t lift = hot ? 10u : 0u;
	const int32_t spread = cartridge_shadow(r);
	const ld_rect shade = c64_rect_inflate((ld_rect){df_round_i32(fl) + spread / 2, df_round_i32(ft) + spread / 2,
	                                                 df_round_i32(fr) + spread / 2, df_round_i32(fb) + spread / 2},
	                                       spread * 2, spread * 2);
	draw_list_fill_shadow(p->rec, shade, spread * 2, 0.4f);

	/* PCB & 22 gold edge contacts. */
	const double board_w = face_w * DF_BOARD_WIDTH / DF_SHELL_WIDTH;
	const double bl = fl + (face_w - board_w) / 2.0 + dx / 2.0;
	const double br = bl + board_w;
	const double board_bottom = fb + face_w * DF_BOARD_REACH - dy / 2.0;
	const double pitch = board_w / 22.0;
	const draw_color board_col = df_monitor_rgb(0x2Au, 0x52u, 0x38u, 1.0f);
	const draw_color gold_col = df_monitor_rgb(0xD2u, 0xA8u, 0x3Eu, 1.0f);

	draw_list_fill_rect(p->rec,
	                    (ld_rect){df_round_i32(bl), df_round_i32(fb - dy), df_round_i32(bl + pitch * 1.85),
	                              df_round_i32(board_bottom)},
	                    board_col);
	draw_list_fill_rect(p->rec,
	                    (ld_rect){df_round_i32(bl + pitch * 2.15), df_round_i32(fb - dy), df_round_i32(br),
	                              df_round_i32(board_bottom)},
	                    board_col);

	for (int i = 0; i < 22; ++i)
	{
		const double mid = bl + pitch * ((double)i + 0.5);
		draw_list_fill_rect(p->rec,
		                    (ld_rect){df_round_i32(mid - pitch * 0.3), df_round_i32(fb),
		                              df_round_i32(mid + pitch * 0.3), df_round_i32(board_bottom) - line},
		                    gold_col);
	}

	/* Shell top & side receding quads, then face. */
	const draw_color top_col = df_monitor_rgb(0x34u + lift, 0x34u + lift, 0x38u + lift, 1.0f);
	const draw_color side_col = df_monitor_rgb(0x11u + lift, 0x11u + lift, 0x15u + lift, 1.0f);
	const draw_color face_col = df_monitor_rgb(0x1Eu + lift, 0x1Eu + lift, 0x22u + lift, 1.0f);

	const ld_pointf top_quad[4] = {{(float)fl, (float)ft},
	                               {(float)(fl + dx), (float)(ft - dy)},
	                               {(float)(fr + dx), (float)(ft - dy)},
	                               {(float)fr, (float)ft}};
	draw_polygon_style top_style;
	memset(&top_style, 0, sizeof top_style);
	top_style.fill = draw_paint_solid(top_col);
	top_style.crisp = true;
	draw_list_polygon(p->rec, (draw_pointf_view){top_quad, 4}, &top_style);

	const ld_pointf side_quad[4] = {{(float)fr, (float)ft},
	                                {(float)(fr + dx), (float)(ft - dy)},
	                                {(float)(fr + dx), (float)(fb - dy)},
	                                {(float)fr, (float)fb}};
	draw_polygon_style side_style;
	memset(&side_style, 0, sizeof side_style);
	side_style.fill = draw_paint_solid(side_col);
	side_style.crisp = true;
	draw_list_polygon(p->rec, (draw_pointf_view){side_quad, 4}, &side_style);

	draw_list_fill_rect(p->rec, (ld_rect){df_round_i32(fl), df_round_i32(ft), df_round_i32(fr), df_round_i32(fb)},
	                    face_col);

	/* 9 grip ridges across top third wrapping down side. */
	const double rib_top = ft + face_h * 0.035;
	const double rib_pitch = face_h * 0.27 / 9.0;
	const double rib_base = (double)(line * 2);
	const double rib = rib_base > rib_pitch * 0.5 ? rib_base : rib_pitch * 0.5;
	const draw_color rib_hi = df_monitor_rgb(0x40u + lift, 0x40u + lift, 0x44u + lift, 1.0f);
	const draw_color rib_mid = df_monitor_rgb(0x27u + lift, 0x27u + lift, 0x2Bu + lift, 1.0f);
	const draw_color rib_lo = df_monitor_rgb(0x0Cu + lift, 0x0Cu + lift, 0x10u + lift, 1.0f);
	const draw_color s_mid = df_monitor_rgb(0x19u + lift, 0x19u + lift, 0x1Du + lift, 1.0f);
	const draw_color s_lo = df_monitor_rgb(0x05u + lift, 0x05u + lift, 0x09u + lift, 1.0f);

	for (int i = 0; i < 9; ++i)
	{
		const double y = rib_top + (double)i * rib_pitch;
		draw_list_fill_rect(p->rec,
		                    (ld_rect){df_round_i32(fl), df_round_i32(y), df_round_i32(fr), df_round_i32(y) + line},
		                    rib_hi);
		draw_list_fill_rect(p->rec,
		                    (ld_rect){df_round_i32(fl), df_round_i32(y) + line, df_round_i32(fr),
		                              df_round_i32(y + rib)},
		                    rib_mid);
		draw_list_fill_rect(p->rec,
		                    (ld_rect){df_round_i32(fl), df_round_i32(y + rib), df_round_i32(fr),
		                              df_round_i32(y + rib) + line},
		                    rib_lo);

		const ld_pointf q1[4] = {{(float)fr, (float)y},
		                         {(float)(fr + dx), (float)(y - dy)},
		                         {(float)(fr + dx), (float)(y + rib - dy)},
		                         {(float)fr, (float)(y + rib)}};
		draw_polygon_style st1;
		memset(&st1, 0, sizeof st1);
		st1.fill = draw_paint_solid(s_mid);
		st1.crisp = true;
		draw_list_polygon(p->rec, (draw_pointf_view){q1, 4}, &st1);

		const ld_pointf q2[4] = {{(float)fr, (float)(y + rib)},
		                         {(float)(fr + dx), (float)(y + rib - dy)},
		                         {(float)(fr + dx), (float)(y + rib + (double)line - dy)},
		                         {(float)fr, (float)(y + rib + (double)line)}};
		draw_polygon_style st2;
		memset(&st2, 0, sizeof st2);
		st2.fill = draw_paint_solid(s_lo);
		st2.crisp = true;
		draw_list_polygon(p->rec, (draw_pointf_view){q2, 4}, &st2);
	}

	/* Shell seam. */
	draw_list_fill_rect(p->rec,
	                    (ld_rect){df_round_i32(fl + dx / 2.0), df_round_i32(ft - dy / 2.0), df_round_i32(fr + dx / 2.0),
	                              df_round_i32(ft - dy / 2.0) + line},
	                    df_monitor_rgb(0x24u + lift, 0x24u + lift, 0x28u + lift, 1.0f));
	draw_list_fill_rect(p->rec,
	                    (ld_rect){df_round_i32(fr + dx / 2.0), df_round_i32(ft - dy / 2.0),
	                              df_round_i32(fr + dx / 2.0) + line, df_round_i32(fb - dy / 2.0)},
	                    df_monitor_rgb(0x06u + lift, 0x06u + lift, 0x0Au + lift, 1.0f));

	/* Molded recess & silver label. */
	const double inset = face_w * 0.075;
	const ld_rect cavity = {df_round_i32(fl + inset), df_round_i32(ft + face_h * 0.36), df_round_i32(fr - inset),
	                        df_round_i32(fb - face_h * 0.07)};
	draw_list_fill_rect(p->rec, cavity, df_monitor_rgb(0x17u + lift, 0x17u + lift, 0x1Bu + lift, 1.0f));
	draw_list_fill_rect(p->rec, (ld_rect){cavity.left, cavity.top, cavity.right, cavity.top + line * 2},
	                    df_monitor_rgb(0x08u + lift, 0x08u + lift, 0x0Cu + lift, 1.0f));
	draw_list_fill_rect(p->rec, (ld_rect){cavity.left, cavity.top, cavity.left + line, cavity.bottom},
	                    df_monitor_rgb(0x0Bu + lift, 0x0Bu + lift, 0x0Fu + lift, 1.0f));
	draw_list_fill_rect(p->rec, (ld_rect){cavity.left, cavity.bottom - line, cavity.right, cavity.bottom},
	                    df_monitor_rgb(0x33u + lift, 0x33u + lift, 0x37u + lift, 1.0f));
	draw_list_fill_rect(p->rec, (ld_rect){cavity.right - line, cavity.top, cavity.right, cavity.bottom},
	                    df_monitor_rgb(0x2Bu + lift, 0x2Bu + lift, 0x2Fu + lift, 1.0f));

	const int32_t lbl_in = df_max_i32(line * 2, df_round_i32(face_w * 0.02));
	const ld_rect label = c64_rect_inflate(cavity, -lbl_in, -lbl_in);
	const int32_t lbl_w = label.right - label.left;
	const int32_t lbl_h = label.bottom - label.top;
	if (lbl_w < 8 || lbl_h < 8)
	{
		return;
	}

	const int32_t lbl_rad = df_max_i32(1, lbl_w / 40);
	draw_list_fill_rounded_rect(p->rec, label, lbl_rad, df_monitor_rgb(0xC2u, 0xC4u, 0xC9u, 1.0f));
	draw_list_fill_rect(p->rec,
	                    (ld_rect){label.left + lbl_rad, label.top + line, label.right - lbl_rad, label.top + lbl_h / 3},
	                    df_monitor_rgb(0xD3u, 0xD5u, 0xD9u, 1.0f));

	/* Title, commodore, rainbow, 64. */
	const int32_t pad = df_max_i32(line * 3, lbl_w / 14);
	const int32_t text_w = df_max_i32(1, lbl_w - pad * 2);
	const draw_font title_font = df_monitor_font_title(p->text, scale);
	const draw_font dlg_font = df_monitor_font_dialog(p->text, scale);
	const int32_t title_line = df_monitor_line_height(p->text, title_font);
	const int32_t maker_h = df_monitor_line_height(p->text, dlg_font);
	draw_text_style title_style = DRAW_TEXT_MULTILINE_CENTRE;
	int32_t title_h = df_monitor_measure_text(p->text, title_font, title_style, title, text_w).height;
	if (title_h > title_line * 2 || title_h <= 0)
	{
		title_style = DRAW_TEXT_SINGLE_LINE_CENTRE;
		title_h = title_line;
	}

	const draw_color dark = df_monitor_rgb(0x34u, 0x34u, 0x38u, 1.0f);
	const dd_string maker = df_cs("commodore");
	const dd_string model = df_cs("64");
	const int32_t maker_w = df_monitor_measure_text(p->text, dlg_font, DRAW_TEXT_SINGLE_LINE, maker, text_w).width;
	const int32_t model_w = df_monitor_measure_text(p->text, dlg_font, DRAW_TEXT_SINGLE_LINE, model, text_w).width;
	const int32_t stripe_h = df_max_i32(4, (maker_h * 3) / 4);
	const int32_t stripe_w = df_max_i32(line * 2, stripe_h / 5);
	const int32_t slant = stripe_h / 2;
	const int32_t rainbow_w = stripe_w * 5 + slant;
	const int32_t space = df_max_i32(line * 2, pad / 2);

	const bool one_line = maker_w + space + rainbow_w + space + model_w <= text_w;
	const bool own_line = !one_line && maker_w <= text_w;
	const bool with_rainbow = rainbow_w + space + model_w <= text_w;
	const int32_t gap = maker_h / 3;
	const int32_t block = title_h + gap + maker_h * (own_line ? 2 : 1);
	const int32_t text_top = label.top + df_max_i32(pad / 2, (lbl_h - block) / 2);
	const ld_rect title_r = {label.left + pad, text_top, label.right - pad, text_top + title_h};
	const draw_highlight_view no_hl = {NULL, 0};

	df_monitor_draw_text(p, title_font, title_style, title, title_r, df_monitor_rgb(0x16u, 0x7Cu, 0xC4u, 1.0f), no_hl);

	int32_t maker_top = title_r.bottom + gap;
	if (own_line)
	{
		const int32_t ml = label.left + (lbl_w - maker_w) / 2;
		df_monitor_draw_text(p, dlg_font, DRAW_TEXT_SINGLE_LINE, maker,
		                     (ld_rect){ml, maker_top, ml + maker_w, maker_top + maker_h}, dark, no_hl);
		maker_top += maker_h;
	}

	const int32_t whole = (one_line ? maker_w + space : 0) + (with_rainbow ? rainbow_w + space : 0) + model_w;
	int32_t x = label.left + (lbl_w - whole) / 2;

	if (one_line)
	{
		df_monitor_draw_text(p, dlg_font, DRAW_TEXT_SINGLE_LINE, maker,
		                     (ld_rect){x, maker_top, x + maker_w, maker_top + maker_h}, dark, no_hl);
		x += maker_w + space;
	}

	if (with_rainbow)
	{
		const uint32_t rainbow[5][3] = {
			{0xE0u, 0x45u, 0x3Au}, {0xF0u, 0x8Au, 0x2Cu}, {0xF2u, 0xC2u, 0x30u},
			{0x4Au, 0xADu, 0x4Fu}, {0x2Cu, 0x8Eu, 0xD6u},
		};
		const float rtop = (float)(maker_top + (maker_h - stripe_h) / 2);
		const float rbot = rtop + (float)stripe_h;
		for (int i = 0; i < 5; ++i)
		{
			const ld_pointf rq[4] = {{(float)(x + slant), rtop},
			                         {(float)(x + slant + stripe_w), rtop},
			                         {(float)(x + stripe_w), rbot},
			                         {(float)x, rbot}};
			draw_polygon_style rst;
			memset(&rst, 0, sizeof rst);
			rst.fill = draw_paint_solid(df_monitor_rgb(rainbow[i][0], rainbow[i][1], rainbow[i][2], 1.0f));
			rst.crisp = true;
			draw_list_polygon(p->rec, (draw_pointf_view){rq, 4}, &rst);
			x += stripe_w;
		}
		x += slant + space;
	}

	df_monitor_draw_text(p, dlg_font, DRAW_TEXT_SINGLE_LINE, model,
	                     (ld_rect){x, maker_top, x + model_w, maker_top + maker_h}, dark, no_hl);
}

/* ---- Disk / Tape / PRG listing canvas ------------------------------------------------------------------------ */

static const c64_listing* list_from_bytes(dd_view_u8 data, bool* out_allocated)
{
	*out_allocated = false;
	if (data.p == NULL || data.len == 0)
	{
		return NULL;
	}
	const dd_allocator* alloc = df_alloc();
	const size_t scratch_size = 16384;
	uint8_t* scratch_buf = dd_alloc(alloc, scratch_size);
	if (scratch_buf == NULL)
	{
		df_log(df_cs("C64 listing"), df_cs("could not allocate listing scratch"));
		return NULL;
	}
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make(scratch_buf, scratch_size));
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = alloc;
	const c64_listing* out = NULL;
	const dd_status status = c64_list_media(data, &scratch, &pack, &out);
	dd_free(alloc, scratch_buf, scratch_size);
	if (status != DD_OK)
	{
		return NULL;
	}
	*out_allocated = pack.allocated;
	return out;
}

void df_c64_disk_init(df_c64_disk_state* s, struct df_display_state* display, draw_textures* textures)
{
	memset(s, 0, sizeof *s);
	s->canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_SNAPSHOT;
	s->canvas.cursor = UI_CURSOR_ARROW;
	s->display = display;
	s->start_row = -1;
	s->hot = DF_C64_DISK_NO_PART;
	s->tracked = DF_C64_DISK_NO_PART;
	s->scale = 1.0;
	s->layout_scale = 1.0f;
	s->textures = textures;
	df_c64_disk_reload(s, NULL);
}

void df_c64_disk_free_resources(df_c64_disk_state* s)
{
	if (s == NULL)
	{
		return;
	}
	if (s->textures != NULL)
	{
		if (s->texture.generation != 0)
		{
			draw_textures_remove(s->textures, s->texture);
		}
		if (s->reversed.generation != 0)
		{
			draw_textures_remove(s->textures, s->reversed);
		}
	}
	s->texture = (draw_texture_ref){0, 0};
	s->reversed = (draw_texture_ref){0, 0};
	s->tex_extent = (ld_size){0, 0};
}

void df_c64_disk_free(df_c64_disk_state* s)
{
	if (s == NULL)
	{
		return;
	}
	df_c64_disk_free_resources(s);
	if (s->owns_textures && s->textures != NULL)
	{
		draw_textures_destroy(s->textures, df_alloc());
		s->textures = NULL;
		s->owns_textures = false;
	}
	if (s->listing != NULL && s->listing_allocated)
	{
		dd_block_free(&s->listing->block, df_alloc());
	}
	s->listing = NULL;
	s->listing_allocated = false;
	s->cols = 0;
	s->rows = 0;
	s->start_row = -1;
}

void df_c64_disk_reload(df_c64_disk_state* s, ui_view* view)
{
	if (s == NULL)
	{
		return;
	}
	df_c64_disk_free_resources(s);
	if (s->listing != NULL && s->listing_allocated)
	{
		dd_block_free(&s->listing->block, df_alloc());
	}
	s->listing = NULL;
	s->listing_allocated = false;
	s->cols = 0;
	s->rows = 0;
	s->start_row = -1;
	s->hot = DF_C64_DISK_NO_PART;
	s->tracked = DF_C64_DISK_NO_PART;
	s->pressed = false;

	if (s->display != NULL && s->display->selected_item_data.count > 0)
	{
		const dd_view_u8 data = df_array_bytes(&s->display->selected_item_data);
		s->listing = list_from_bytes(data, &s->listing_allocated);
		if (s->listing != NULL)
		{
			const c64_listing_row_list rows = c64_listing_rows(s->listing);
			s->cols = (int32_t)s->listing->columns;
			s->rows = (int32_t)df_min_size(rows.len, C64_LISTING_MAX_ROWS);
			for (int32_t i = 0; i < s->rows; ++i)
			{
				s->runs[i] = rows.p[i].runs != 0 ? 1u : 0u;
				if (s->runs[i] && (s->start_row < 0 || s->display->disk_selection == i + 1))
				{
					s->start_row = i;
				}
			}
			s->first_row = s->display->disk_first_row;
		}
	}

	if (view != NULL && s->canvas.control.row != 0)
	{
		s->canvas.updates += 1;
		ui_update(view, s->canvas.control.row);
	}
}

static double disk_fit_scale(const df_c64_disk_state* s, int32_t inner_width, double scale_factor)
{
	const int32_t tex_w = s->cols * 8;
	if (tex_w <= 0)
	{
		return 1.0;
	}
	double sc = (double)df_max_i32(1, df_round_i32(scale_factor * 2.0));
	if ((double)tex_w * sc > (double)inner_width)
	{
		sc = (double)df_max_i32(8, inner_width) / (double)tex_w;
	}
	return sc;
}

int32_t df_c64_disk_measure_height(const df_c64_disk_state* s, draw_text_cache* text, float scale, int32_t width_limit)
{
	if (s == NULL || s->cols <= 0 || s->rows <= 0)
	{
		return 0;
	}
	const int32_t pad2 = df_px(4.0, (double)scale);
	const double sc = disk_fit_scale(s, width_limit - pad2 * 4, (double)scale);
	int32_t h = df_max_i32(1, df_round_i32((double)(s->rows * 8) * sc)) + pad2 * 4;
	if (s->start_row >= 0 || has_back(s->display))
	{
		h += pad2 * 2 + button_height(text, scale);
	}
	return h;
}

static ld_rect disk_part_bounds(const df_c64_disk_state* s, int32_t part)
{
	if (part == DF_C64_DISK_START_PART)
	{
		return s->start_bounds;
	}
	if (part == DF_C64_DISK_BACK_PART)
	{
		return s->back_bounds;
	}
	if (part < 0 || part >= s->rows)
	{
		return (ld_rect){0, 0, 0, 0};
	}
	part -= s->first_row;
	const int32_t top = s->listing_bounds.top + df_round_i32((double)(part * 8) * s->scale);
	const int32_t bottom = s->listing_bounds.top + df_round_i32((double)((part + 1) * 8) * s->scale);
	return (ld_rect){s->listing_bounds.left, top, s->listing_bounds.right, bottom};
}

static int32_t disk_part_at(const df_c64_disk_state* s, ld_point pt)
{
	if (s->start_row >= 0 && c64_rect_contains(s->start_bounds, pt))
	{
		return DF_C64_DISK_START_PART;
	}
	if (has_back(s->display) && c64_rect_contains(s->back_bounds, pt))
	{
		return DF_C64_DISK_BACK_PART;
	}
	if (s->rows <= 0 || s->scale <= 0.0 || !c64_rect_contains(s->listing_bounds, pt))
	{
		return DF_C64_DISK_NO_PART;
	}
	const int32_t guess = s->first_row + (int32_t)((double)(pt.y - s->listing_bounds.top) / (8.0 * s->scale));
	const int32_t lo = df_max_i32(0, guess - 1);
	const int32_t hi = df_min_i32(s->rows - 1, guess + 1);
	for (int32_t r = lo; r <= hi; ++r)
	{
		if (c64_rect_contains(disk_part_bounds(s, r), pt))
		{
			return s->runs[r] != 0 ? r : DF_C64_DISK_NO_PART;
		}
	}
	return DF_C64_DISK_NO_PART;
}

static draw_texture_ref upload_listing_texture(df_c64_disk_state* s, uint32_t fg, uint32_t bg)
{
	draw_texture_ref none = {0, 0};
	if (s->listing == NULL)
	{
		return none;
	}
	if (s->textures == NULL)
	{
		draw_textures_config cfg;
		cfg.slots = 4;
		cfg.alloc = df_alloc();
		if (draw_textures_create(&cfg, df_alloc(), &s->textures) != DD_OK)
		{
			return none;
		}
		s->owns_textures = true;
	}

	const uint32_t w = c64_listing_width(s->listing);
	const uint32_t h = c64_listing_height(s->listing);
	if (w == 0 || h == 0)
	{
		return none;
	}
	df_image* img = df_image_create(DD_PIXEL_BGRX8, (int32_t)w, (int32_t)h);
	if (img == NULL)
	{
		return none;
	}
	const c64_roms roms = c64_roms_builtin();
	if (c64_draw_listing(s->listing, roms.characters, fg, bg, img->pixels) != DD_OK)
	{
		df_image_release(img);
		return none;
	}

	draw_texture_ref ref = {0, 0};
	if (draw_textures_put(s->textures, df_image_view(img), &ref) == DD_OK)
	{
		s->tex_extent = (ld_size){(int32_t)w, (int32_t)h};
	}
	df_image_release(img);
	return ref;
}

void df_c64_disk_paint(df_c64_disk_state* s, const ui_paint_event* p)
{
	if (s == NULL || p == NULL || p->rec == NULL || s->cols <= 0 || s->rows <= 0)
	{
		return;
	}

	const float scale = p->scale > 0.0f ? p->scale : 1.0f;
	const int32_t pad2 = df_px(4.0, (double)scale);
	s->bounds = p->pixels;
	s->layout_scale = scale;
	s->scale = disk_fit_scale(s, (p->pixels.right - p->pixels.left) - pad2 * 4, (double)scale);

	const int32_t w = df_max_i32(1, df_round_i32((double)(s->cols * 8) * s->scale));
	const bool back = has_back(s->display);
	const int32_t available = p->pixels.bottom - p->pixels.top - pad2 * 4 -
	                          (s->start_row >= 0 || back ? button_height(p->text, scale) + pad2 * 2 : 0);
	s->visible_rows = df_min_i32(s->rows, df_max_i32(1, (int32_t)(available / (8.0 * s->scale))));
	s->first_row = df_min_i32(s->first_row, s->rows - s->visible_rows);
	const int32_t h = df_max_i32(1, df_round_i32((double)(s->visible_rows * 8) * s->scale));
	const int32_t left = p->pixels.left + ((p->pixels.right - p->pixels.left) - w) / 2;
	const int32_t top = p->pixels.top + pad2 * 2;
	s->listing_bounds = (ld_rect){left, top, left + w, top + h};

	int32_t start_width = 0;
	if (s->start_row >= 0)
	{
		const draw_font dlg = df_monitor_font_dialog(p->text, scale);
		const int32_t lh4 = df_monitor_line_height(p->text, dlg) * 4;
		start_width = df_max_i32(button_width(p->text, scale, df_tt(DF_T_C64_START)), lh4);
	}
	place_buttons(p, scale, s->listing_bounds.bottom + pad2 * 4, back, start_width, &s->back_bounds, &s->start_bounds);

	if (s->texture.generation == 0 || draw_textures_get(s->textures, s->texture) == NULL)
	{
		s->texture = upload_listing_texture(s, DF_C64_LIGHT_BLUE_BGRX, DF_C64_BLUE_BGRX);
	}
	if (s->texture.generation == 0)
	{
		return;
	}

	const ld_rect bg_bounds = c64_rect_inflate(s->listing_bounds, pad2, pad2);
	const draw_color bg_col = df_monitor_rgb(33u, 27u, 174u, 1.0f);
	const draw_color border_col = df_monitor_rgb(95u, 83u, 254u, 1.0f);
	const bool integer_scale = fabs(s->scale - floor(s->scale + 0.5)) < 0.01;
	const draw_sampler sampler = integer_scale ? DRAW_SAMPLER_POINT : DRAW_SAMPLER_BILINEAR;

	draw_list_fill_rect(p->rec, bg_bounds, bg_col);
	draw_list_fill_border(p->rec, bg_bounds, c64_rect_inflate(bg_bounds, pad2, pad2), border_col, border_col);
	draw_list_image(p->rec, s->texture, s->listing_bounds,
	                (ld_rect){0, s->first_row * 8, s->tex_extent.width, (s->first_row + s->visible_rows) * 8}, 0, 1.0f,
	                sampler);

	if (s->rows > s->visible_rows)
	{
		const int32_t y = top + h * s->first_row / s->rows;
		draw_list_fill_rect(p->rec,
		                    (ld_rect){left + w, y, left + w + pad2,
		                              y + df_max_i32(pad2, h * s->visible_rows / s->rows)},
		                    border_col);
	}
	const int32_t highlighted = s->hot >= 0 ? s->hot : s->start_row;
	if (highlighted >= s->first_row && highlighted < s->first_row + s->visible_rows)
	{
		if (s->reversed.generation == 0 || draw_textures_get(s->textures, s->reversed) == NULL)
		{
			s->reversed = upload_listing_texture(s, DF_C64_BLUE_BGRX, DF_C64_LIGHT_BLUE_BGRX);
		}
		if (s->reversed.generation != 0)
		{
			draw_list_image(p->rec, s->reversed, disk_part_bounds(s, highlighted),
			                (ld_rect){0, highlighted * 8, s->tex_extent.width, highlighted * 8 + 8}, 0, 1.0f, sampler);
		}
	}

	df_monitor_colors colors;
	df_monitor_colors_resolve(df_ui_app() != NULL ? df_ui_app()->theme : NULL, &colors);
	if (back)
	{
		draw_c64_button(p, df_tt(DF_T_COMMAND_BROWSE_BACK), s->back_bounds, s->hot == DF_C64_DISK_BACK_PART,
		                s->pressed && s->hot == DF_C64_DISK_BACK_PART, &colors);
	}
	if (s->start_row >= 0)
	{
		draw_c64_button(p, df_tt(DF_T_C64_START), s->start_bounds, s->hot == DF_C64_DISK_START_PART,
		                s->pressed && s->hot == DF_C64_DISK_START_PART, &colors);
	}
}

uint32_t df_c64_disk_pointer(df_c64_disk_state* s, ui_view* view, const ui_input* in)
{
	if (s == NULL || in == NULL)
	{
		return UI_DEFAULT;
	}
	const float scale = (view != NULL && view->scale > 0.0f) ? view->scale : s->layout_scale;
	const ld_point pt = {s->bounds.left + df_round_i32((double)in->at.x * (double)scale),
	                     s->bounds.top + df_round_i32((double)in->at.y * (double)scale)};

	if (in->kind == UI_IN_WHEEL && s->rows > s->visible_rows && in->delta.y != 0.0f)
	{
		s->first_row = df_max_i32(0, df_min_i32(s->rows - s->visible_rows, s->first_row + (in->delta.y > 0 ? 3 : -3)));
		s->display->disk_first_row = s->first_row;
		s->hot = s->tracked = DF_C64_DISK_NO_PART;
		s->pressed = false;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_LEAVE)
	{
		s->hot = DF_C64_DISK_NO_PART;
		s->tracked = DF_C64_DISK_NO_PART;
		s->pressed = false;
		s->canvas.cursor = UI_CURSOR_ARROW;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_MOVE)
	{
		const int32_t under = disk_part_at(s, pt);
		s->hot = under;
		s->canvas.cursor = under != DF_C64_DISK_NO_PART ? UI_CURSOR_LINK : UI_CURSOR_ARROW;
		if (view != NULL && s->canvas.control.row != 0)
		{
			ui_update(view, s->canvas.control.row);
		}
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_DOWN && in->button == (uint16_t)UI_POINTER_LEFT)
	{
		s->tracked = disk_part_at(s, pt);
		s->pressed = true;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_UP && in->button == (uint16_t)UI_POINTER_LEFT)
	{
		const bool was_pressed = s->pressed;
		const int32_t tracked = s->tracked;
		s->pressed = false;
		s->tracked = DF_C64_DISK_NO_PART;
		if (was_pressed && tracked != DF_C64_DISK_NO_PART)
		{
			const int32_t under = disk_part_at(s, pt);
			if (under == tracked)
			{
				if (under == DF_C64_DISK_START_PART && s->start_row >= 0)
				{
					df_view_state_start_c64(df_view_state_instance(), (size_t)s->start_row);
				}
				else if (under == DF_C64_DISK_BACK_PART)
				{
					df_display_state_close_archive_member(s->display);
				}
				else if (under >= 0)
				{
					s->start_row = under;
					s->display->disk_selection = under + 1;
				}
			}
		}
		return UI_DONE;
	}
	return UI_DEFAULT;
}

uint32_t df_c64_disk_tooltip(const df_c64_disk_state* s, float scale, ld_pointf at, ui_reply* reply)
{
	if (s == NULL || reply == NULL)
	{
		return UI_DEFAULT;
	}
	const float sc = scale > 0.0f ? scale : s->layout_scale;
	const ld_point pt = {s->bounds.left + df_round_i32((double)at.x * (double)sc),
	                     s->bounds.top + df_round_i32((double)at.y * (double)sc)};
	const int32_t part = disk_part_at(s, pt);
	if (part == DF_C64_DISK_NO_PART || part == DF_C64_DISK_BACK_PART)
	{
		return UI_DEFAULT;
	}
	(void)ui_reply_text(reply, df_tt(DF_T_C64_RUN_TOOLTIP));
	return UI_ANSWERED;
}

uint32_t df_c64_disk_snapshot(const df_c64_disk_state* s, ui_reply* reply)
{
	if (s == NULL || reply == NULL)
	{
		return UI_DEFAULT;
	}
	const float sc = s->layout_scale > 0.0f ? s->layout_scale : 1.0f;
	uint64_t next_key = 1;
	const c64_listing_row_list rows = s->listing != NULL ? c64_listing_rows(s->listing)
	                                                     : (c64_listing_row_list){NULL, 0};

	for (int32_t r = 0; r < s->rows; ++r)
	{
		if (s->runs[r] == 0)
		{
			continue;
		}
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = next_key++;
		n.name = (size_t)r < rows.len ? c64_listing_row_text(s->listing, &rows.p[r]) : df_cs("Program");
		n.bounds = c64_rect_to_dips(disk_part_bounds(s, r), sc);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
	}
	if (s->start_row >= 0 && !c64_rect_empty(s->start_bounds))
	{
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = next_key++;
		n.name = df_tt(DF_T_C64_START);
		n.bounds = c64_rect_to_dips(s->start_bounds, sc);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
	}
	if (has_back(s->display) && !c64_rect_empty(s->back_bounds))
	{
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = next_key++;
		n.name = df_tt(DF_T_COMMAND_BROWSE_BACK);
		n.bounds = c64_rect_to_dips(s->back_bounds, sc);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
	}
	return UI_ANSWERED;
}

/* ---- Cartridge canvas ---------------------------------------------------------------------------------------- */

void df_c64_cartridge_init(df_c64_cartridge_state* s, struct df_display_state* display)
{
	memset(s, 0, sizeof *s);
	s->canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_SNAPSHOT;
	s->canvas.cursor = UI_CURSOR_ARROW;
	s->display = display;
	s->row = -1;
	s->layout_scale = 1.0f;
	df_c64_cartridge_reload(s, NULL);
}

void df_c64_cartridge_reload(df_c64_cartridge_state* s, ui_view* view)
{
	if (s == NULL)
	{
		return;
	}
	s->title[0] = 0;
	s->row = -1;
	s->hot = DF_C64_CART_PART_NONE;
	s->tracked = DF_C64_CART_PART_NONE;
	s->pressed = false;

	if (s->display != NULL && s->display->selected_item_data.count > 0)
	{
		bool allocated = false;
		const c64_listing* listing = list_from_bytes(df_array_bytes(&s->display->selected_item_data), &allocated);
		const df_view_state* vs = df_view_state_instance();
		const df_item* item1 = (vs != NULL && s->display->item1_key != 0)
		                           ? df_listing_find(&vs->listing, s->display->item1_key)
		                           : NULL;
		dd_string name_no_ext = item1 != NULL ? df_path_stem(item1->name) : df_string_empty();
		if (s->display->c64_media != DF_C64_MEDIA_NONE)
		{
			name_no_ext = df_path_stem(df_cs(s->display->c64_name));
		}
		(void)df_c64_cartridge_title(listing, name_no_ext, dd_slice_u8_make((uint8_t*)s->title, sizeof s->title));
		if (listing != NULL)
		{
			const c64_listing_row_list rows = c64_listing_rows(listing);
			if (rows.len == 1 && rows.p->runs != 0)
			{
				s->row = 0;
			}
			if (allocated)
			{
				dd_block_free(&listing->block, df_alloc());
			}
		}
	}

	if (view != NULL && s->canvas.control.row != 0)
	{
		s->canvas.updates += 1;
		ui_update(view, s->canvas.control.row);
	}
}

int32_t df_c64_cartridge_measure_height(const df_c64_cartridge_state* s, draw_text_cache* text, float scale,
                                        int32_t width_limit)
{
	if (s == NULL)
	{
		return 0;
	}
	const int32_t pad = df_px((double)DF_MONITOR_PANEL_PADDING, (double)scale);
	const int32_t pad2 = df_px(4.0, (double)scale);
	const int32_t w = cartridge_width(scale, df_max_i32(0, width_limit - pad * 2));
	const int32_t h = cartridge_height(w);
	const int32_t gap = df_max_i32(pad2 * 2, cartridge_shadow((ld_rect){0, 0, w, h}) * 2);
	return pad * 2 + h + (s->row >= 0 || has_back(s->display) ? gap + button_height(text, scale) : 0);
}

static df_c64_cartridge_part cart_part_at(const df_c64_cartridge_state* s, ld_point pt)
{
	if (has_back(s->display) && c64_rect_contains(s->back, pt))
	{
		return DF_C64_CART_PART_BACK;
	}
	if (s->row < 0)
	{
		return DF_C64_CART_PART_NONE;
	}
	if (c64_rect_contains(s->start, pt))
	{
		return DF_C64_CART_PART_START;
	}
	if (c64_rect_contains(s->cartridge, pt))
	{
		return DF_C64_CART_PART_CARTRIDGE;
	}
	return DF_C64_CART_PART_NONE;
}

void df_c64_cartridge_paint(df_c64_cartridge_state* s, const ui_paint_event* p)
{
	if (s == NULL || p == NULL || p->rec == NULL)
	{
		return;
	}
	const float scale = p->scale > 0.0f ? p->scale : 1.0f;
	s->bounds = p->pixels;
	s->layout_scale = scale;

	const int32_t pad = df_px((double)DF_MONITOR_PANEL_PADDING, (double)scale);
	const int32_t pad2 = df_px(4.0, (double)scale);
	const int32_t bounds_w = p->pixels.right - p->pixels.left;
	const int32_t bounds_h = p->pixels.bottom - p->pixels.top;
	const int32_t ideal_w = cartridge_width(scale, df_max_i32(0, bounds_w - pad * 2));
	const int32_t bh = button_height(p->text, scale);
	const int32_t ideal_gap = df_max_i32(pad2 * 2, cartridge_shadow((ld_rect){0, 0, ideal_w, 0}) * 2);
	const bool back = has_back(s->display);
	const bool buttons = s->row >= 0 || back;
	/* Leave room for the buttons even in the shorter Items canvas. */
	const int32_t room = df_max_i32(0, bounds_h - pad * 2 - (buttons ? ideal_gap + bh : 0));
	const int32_t w = df_min_i32(ideal_w, (int32_t)floor((double)room / cartridge_aspect()));
	const int32_t h = cartridge_height(w);
	const int32_t gap = df_max_i32(pad2 * 2, cartridge_shadow((ld_rect){0, 0, w, h}) * 2);
	const int32_t block = h + (buttons ? gap + bh : 0);
	const int32_t left = p->pixels.left + (bounds_w - w) / 2;
	const int32_t top = p->pixels.top + df_max_i32(pad, (bounds_h - block) / 2);
	s->cartridge = (ld_rect){left, top, left + w, top + h};

	int32_t start_width = 0;
	if (s->row >= 0)
	{
		const draw_font dlg = df_monitor_font_dialog(p->text, scale);
		const int32_t lh5 = df_monitor_line_height(p->text, dlg) * 5;
		start_width = df_max_i32(start_button_width(p->text, scale), lh5);
	}
	place_buttons(p, scale, s->cartridge.bottom + gap, back, start_width, &s->back, &s->start);
	const bool start_hot = s->hot == DF_C64_CART_PART_CARTRIDGE || s->hot == DF_C64_CART_PART_START;

	df_monitor_colors colors;
	df_monitor_colors_resolve(df_ui_app() != NULL ? df_ui_app()->theme : NULL, &colors);
	df_monitor_draw_panel(p, p->pixels, &colors, 1.0f);
	df_draw_c64_cartridge(p, s->cartridge, dd_string_cstr(s->title), start_hot);

	if (s->row >= 0)
	{
		draw_start_button(p, s->start, start_hot, s->pressed && start_hot, &colors);
	}
	if (back)
	{
		draw_c64_button(p, df_tt(DF_T_COMMAND_BROWSE_BACK), s->back, s->hot == DF_C64_CART_PART_BACK,
		                s->pressed && s->hot == DF_C64_CART_PART_BACK, &colors);
	}
}

uint32_t df_c64_cartridge_pointer(df_c64_cartridge_state* s, ui_view* view, const ui_input* in)
{
	if (s == NULL || in == NULL)
	{
		return UI_DEFAULT;
	}
	const float scale = (view != NULL && view->scale > 0.0f) ? view->scale : s->layout_scale;
	const ld_point pt = {s->bounds.left + df_round_i32((double)in->at.x * (double)scale),
	                     s->bounds.top + df_round_i32((double)in->at.y * (double)scale)};

	if (in->kind == (uint16_t)UI_IN_POINTER_LEAVE)
	{
		s->hot = DF_C64_CART_PART_NONE;
		s->tracked = DF_C64_CART_PART_NONE;
		s->pressed = false;
		s->canvas.cursor = UI_CURSOR_ARROW;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_MOVE)
	{
		const df_c64_cartridge_part under = cart_part_at(s, pt);
		s->hot = under;
		s->canvas.cursor = under != DF_C64_CART_PART_NONE ? UI_CURSOR_LINK : UI_CURSOR_ARROW;
		if (view != NULL && s->canvas.control.row != 0)
		{
			ui_update(view, s->canvas.control.row);
		}
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_DOWN && in->button == (uint16_t)UI_POINTER_LEFT)
	{
		s->tracked = cart_part_at(s, pt);
		s->pressed = true;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_UP && in->button == (uint16_t)UI_POINTER_LEFT)
	{
		const bool was_pressed = s->pressed;
		const df_c64_cartridge_part tracked = s->tracked;
		s->pressed = false;
		s->tracked = DF_C64_CART_PART_NONE;
		if (!was_pressed || tracked == DF_C64_CART_PART_NONE || cart_part_at(s, pt) != tracked)
		{
			return UI_DONE;
		}
		if (tracked == DF_C64_CART_PART_BACK)
		{
			df_display_state_close_archive_member(s->display);
		}
		else if (s->row >= 0)
		{
			df_view_state_start_c64(df_view_state_instance(), (size_t)s->row);
		}
		return UI_DONE;
	}
	return UI_DEFAULT;
}

uint32_t df_c64_cartridge_tooltip(const df_c64_cartridge_state* s, float scale, ld_pointf at, ui_reply* reply)
{
	if (s == NULL || reply == NULL)
	{
		return UI_DEFAULT;
	}
	const float sc = scale > 0.0f ? scale : s->layout_scale;
	const ld_point pt = {s->bounds.left + df_round_i32((double)at.x * (double)sc),
	                     s->bounds.top + df_round_i32((double)at.y * (double)sc)};
	const df_c64_cartridge_part part = cart_part_at(s, pt);
	if (part == DF_C64_CART_PART_NONE || part == DF_C64_CART_PART_BACK)
	{
		return UI_DEFAULT;
	}
	(void)ui_reply_text(reply, df_tt(DF_T_C64_RUN_TOOLTIP));
	return UI_ANSWERED;
}

uint32_t df_c64_cartridge_snapshot(const df_c64_cartridge_state* s, ui_reply* reply)
{
	if (s == NULL || reply == NULL)
	{
		return UI_DEFAULT;
	}
	const float sc = s->layout_scale > 0.0f ? s->layout_scale : 1.0f;
	if (s->row >= 0 && !c64_rect_empty(s->start))
	{
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = 1;
		n.name = df_tt(DF_T_C64_START);
		n.bounds = c64_rect_to_dips(s->start, sc);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
	}
	if (has_back(s->display) && !c64_rect_empty(s->back))
	{
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = 2;
		n.name = df_tt(DF_T_COMMAND_BROWSE_BACK);
		n.bounds = c64_rect_to_dips(s->back, sc);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
	}
	return UI_ANSWERED;
}

/* ---- Running C64 screen -------------------------------------------------------------------------------------- */

void df_c64_screen_init(df_c64_screen_state* s, struct df_display_state* display, bool other_screen)
{
	memset(s, 0, sizeof *s);
	s->controls.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_KEYS | UI_CANVAS_STEP | UI_CANVAS_SNAPSHOT;
	s->controls.cursor = UI_CURSOR_ARROW;
	s->display = display;
	s->other_screen = other_screen;
	s->layout_scale = 1.0f;
}

void df_c64_picture_clear(df_c64_picture_state* s, ui_view* view, uint32_t fb_id)
{
	if (s->frame_number != 0)
	{
		ui_unbind(view, fb_id);
	}
	if (s->session_generation != 0 || s->frame_number != 0)
	{
		memset(s, 0, sizeof *s);
	}
}

bool df_c64_picture_sync(df_c64_picture_state* s, ui_view* view, uint32_t fb_id, df_display_state* display)
{
	c64_session* session = display != NULL ? display->c64 : NULL;
	if (session == NULL || view->window == NULL)
	{
		df_c64_picture_clear(s, view, fb_id);
		return false;
	}
	const bool new_session = s->session_generation != display->c64_generation;
	if (new_session)
	{
		df_c64_picture_clear(s, view, fb_id);
		s->session_generation = display->c64_generation;
	}

	c64_host_keys_sync(&display->c64_keyboard, session);
	const c64_session_status status = c64_session_state(session);
	const bool status_changed = status != s->status;
	if (status_changed)
	{
		if (status == C64_SESSION_FAILED)
		{
			df_c64_picture_clear(s, view, fb_id);
			s->session_generation = display->c64_generation;
		}
		s->status = status;
		df_frame_invalidate_view(DF_VIEW_INVALID_SCREEN_SAVER);
	}
	const uint64_t number = status != C64_SESSION_FAILED ? c64_session_picture_number(session) : 0;
	if (number == 0 || number == s->frame_number)
	{
		return new_session || status_changed;
	}

	const dd_image_slice dst = {.format = DD_PIXEL_BGRX8,
	                            .width = C64_FRAME_WIDTH,
	                            .height = C64_FRAME_HEIGHT,
	                            .pixels = (uint8_t*)s->pixels,
	                            .stride = C64_FRAME_WIDTH * 4};
	uint64_t read_number = 0;
	const dd_status read_status = c64_session_read_picture(session, dst, &read_number);
	if (read_status != DD_OK)
	{
		df_log_once(df_cs("C64 screen picture"), dd_status_name(read_status));
	}
	else if (s->frame_number == 0)
	{
		const ui_pixels px = {.image = {.format = DD_PIXEL_BGRX8,
		                                .width = C64_FRAME_WIDTH,
		                                .height = C64_FRAME_HEIGHT,
		                                .pixels = dst.pixels,
		                                .stride = dst.stride},
		                      .aspect = 1.0f,
		                      .generation = 1};
		const dd_status bind_status = ui_bind_pixels(view, fb_id, px);
		if (bind_status == DD_OK)
		{
			s->frame_number = read_number;
		}
		else
		{
			df_log_once(df_cs("C64 screen binding"), dd_status_name(bind_status));
		}
	}
	else
	{
		s->frame_number = read_number;
		ui_changed(view, fb_id, 0);
	}
	return new_session || status_changed;
}

void df_c64_screen_paint_controls(df_c64_screen_state* s, const ui_paint_event* p)
{
	if (s == NULL || p == NULL || p->rec == NULL || s->other_screen)
	{
		return;
	}
	const float scale = p->scale > 0.0f ? p->scale : 1.0f;
	s->controls_bounds = p->pixels;
	s->layout_scale = scale;

	const int32_t gap = df_px(4.0, (double)scale);
	const int32_t row_h = button_height(p->text, scale);
	const int32_t back_w = button_width(p->text, scale, df_tt(DF_T_COMMAND_BROWSE_BACK));
	char p2_buf[64];
	const int32_t port_w = button_width(p->text, scale,
	                                    port_label(2, dd_slice_u8_make((uint8_t*)p2_buf, sizeof p2_buf)));

	const int32_t row_top = p->pixels.top + df_max_i32(0, (p->pixels.bottom - p->pixels.top - row_h) / 2);
	const int32_t left = p->pixels.left + df_max_i32(0, (p->pixels.right - p->pixels.left - back_w - gap - port_w) / 2);
	s->back = (ld_rect){left, row_top, left + back_w, row_top + row_h};
	s->port = (ld_rect){s->back.right + gap, row_top, s->back.right + gap + port_w, row_top + row_h};

	const draw_font dlg = df_monitor_font_dialog(p->text, scale);
	const int32_t hint_w =
		df_monitor_measure_text(p->text, dlg, DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_C64_KEYS_HELP), 10000).width;
	s->hint = (p->pixels.right - s->port.right - gap * 2 >= hint_w)
	              ? (ld_rect){p->pixels.right - hint_w, row_top, p->pixels.right, row_top + row_h}
	              : (ld_rect){0, 0, 0, 0};

	df_monitor_colors colors;
	df_monitor_colors_resolve(df_ui_app() != NULL ? df_ui_app()->theme : NULL, &colors);
	const draw_highlight_view no_hl = {NULL, 0};

	draw_c64_button(p, df_tt(DF_T_COMMAND_BROWSE_BACK), s->back, s->hot == DF_C64_SCREEN_PART_BACK,
	                s->pressed && s->hot == DF_C64_SCREEN_PART_BACK, &colors);

	c64_session* session = s->display != NULL ? s->display->c64 : NULL;
	const bool failed = session != NULL && c64_session_state(session) == C64_SESSION_FAILED;
	const bool running = session != NULL && !failed;

	if (running)
	{
		char pbuf[64];
		const dd_string plbl = port_label(c64_session_joystick_port(session),
		                                  dd_slice_u8_make((uint8_t*)pbuf, sizeof pbuf));
		draw_c64_button(p, plbl, s->port, s->hot == DF_C64_SCREEN_PART_PORT,
		                s->pressed && s->hot == DF_C64_SCREEN_PART_PORT, &colors);

		if (!c64_rect_empty(s->hint))
		{
			df_monitor_draw_text(p, dlg, DRAW_TEXT_SINGLE_LINE_FAR, df_tt(DF_T_C64_KEYS_HELP), s->hint,
			                     colors.text_muted, no_hl);
		}
	}
	else if (failed)
	{
		df_monitor_draw_text(p, dlg, DRAW_TEXT_SINGLE_LINE, df_tt(DF_T_C64_FAILED),
		                     (ld_rect){s->back.right + gap, row_top, p->pixels.right, row_top + row_h}, colors.red,
		                     no_hl);
	}
}

static df_c64_screen_part screen_part_at(const df_c64_screen_state* s, ld_point pt)
{
	if (c64_rect_contains(s->back, pt))
	{
		return DF_C64_SCREEN_PART_BACK;
	}
	c64_session* session = s->display != NULL ? s->display->c64 : NULL;
	if (session != NULL && c64_session_state(session) != C64_SESSION_FAILED && c64_rect_contains(s->port, pt))
	{
		return DF_C64_SCREEN_PART_PORT;
	}
	return DF_C64_SCREEN_PART_NONE;
}

uint32_t df_c64_screen_pointer(df_c64_screen_state* s, ui_view* view, const ui_input* in)
{
	if (s == NULL || in == NULL || s->other_screen)
	{
		return UI_DEFAULT;
	}
	const float scale = (view != NULL && view->scale > 0.0f) ? view->scale : s->layout_scale;
	const ld_point pt = {s->controls_bounds.left + df_round_i32((double)in->at.x * (double)scale),
	                     s->controls_bounds.top + df_round_i32((double)in->at.y * (double)scale)};

	if (in->kind == (uint16_t)UI_IN_POINTER_LEAVE)
	{
		s->hot = DF_C64_SCREEN_PART_NONE;
		s->tracked = DF_C64_SCREEN_PART_NONE;
		s->pressed = false;
		s->controls.cursor = UI_CURSOR_ARROW;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_MOVE)
	{
		const df_c64_screen_part under = screen_part_at(s, pt);
		s->hot = under;
		s->controls.cursor = under != DF_C64_SCREEN_PART_NONE ? UI_CURSOR_LINK : UI_CURSOR_ARROW;
		if (view != NULL && s->controls.control.row != 0)
		{
			ui_update(view, s->controls.control.row);
		}
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_DOWN && in->button == (uint16_t)UI_POINTER_LEFT)
	{
		s->tracked = screen_part_at(s, pt);
		s->pressed = true;
		return UI_DONE;
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_UP && in->button == (uint16_t)UI_POINTER_LEFT)
	{
		const bool was_pressed = s->pressed;
		const df_c64_screen_part tracked = s->tracked;
		s->pressed = false;
		s->tracked = DF_C64_SCREEN_PART_NONE;
		if (was_pressed && tracked != DF_C64_SCREEN_PART_NONE && screen_part_at(s, pt) == tracked)
		{
			if (tracked == DF_C64_SCREEN_PART_BACK)
			{
				df_view_state_stop_c64(df_view_state_instance());
			}
			else if (tracked == DF_C64_SCREEN_PART_PORT && s->display != NULL && s->display->c64 != NULL)
			{
				const uint32_t cur = c64_session_joystick_port(s->display->c64);
				df_view_state_c64_joystick_port(df_view_state_instance(), (int32_t)(cur == 1u ? 2u : 1u));
			}
		}
		return UI_DONE;
	}
	return UI_DEFAULT;
}

uint32_t df_c64_screen_snapshot(const df_c64_screen_state* s, ui_reply* reply)
{
	if (s == NULL || reply == NULL)
	{
		return UI_DEFAULT;
	}
	const float sc = s->layout_scale > 0.0f ? s->layout_scale : 1.0f;
	uint64_t next_key = 1;
	if (!c64_rect_empty(s->back))
	{
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = next_key++;
		n.name = df_tt(DF_T_COMMAND_BROWSE_BACK);
		n.bounds = c64_rect_to_dips(s->back, sc);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
	}
	c64_session* session = s->display != NULL ? s->display->c64 : NULL;
	if (session != NULL && c64_session_state(session) != C64_SESSION_FAILED && !c64_rect_empty(s->port))
	{
		char pbuf[64];
		ui_access_node n;
		memset(&n, 0, sizeof n);
		n.key = next_key++;
		n.name = port_label(c64_session_joystick_port(session), dd_slice_u8_make((uint8_t*)pbuf, sizeof pbuf));
		n.bounds = c64_rect_to_dips(s->port, sc);
		n.role = UI_ROLE_BUTTON;
		n.parent = UINT32_MAX;
		(void)ui_reply_node(reply, &n);
	}
	return UI_ANSWERED;
}
