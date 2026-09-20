// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Out-of-line implementations for bar controls and shared control helpers declared in ui_controls.h.

#include "ui_controls.h"

#include "app.h"
#include "app_text.h"
#include "av_player.h"
#include "model_display.h"
#include "model_property.h"
#include "ui_view.h"
#include "view_faces.h"

/* ---- Address / search box ------------------------------------------------------------------------------------ */

void df_address_box_init(df_address_box_state* s)
{
	if (s == NULL)
	{
		return;
	}
	memset(s, 0, sizeof *s);
}

void df_address_box_set_text(df_address_box_state* s, ui_view* view, uint32_t id, dd_string text)
{
	if (s == NULL)
	{
		return;
	}
	df_text_copy(dd_slice_of(s->text, sizeof s->text), text);
	if (view != NULL && ui_view_shown(view))
	{
		(void)ui_set_text(view, id, text);
	}
}

void df_address_box_begin_edit(df_address_box_state* s, dd_string current_text)
{
	if (s == NULL)
	{
		return;
	}
	s->editing = true;
	s->previewing = false;
	df_text_copy(dd_slice_of(s->original_text, sizeof s->original_text), current_text);
	df_text_copy(dd_slice_of(s->typed_text, sizeof s->typed_text), current_text);
	df_text_copy(dd_slice_of(s->text, sizeof s->text), current_text);
}

void df_address_box_on_change(df_address_box_state* s, dd_string text)
{
	if (s == NULL)
	{
		return;
	}
	s->editing = true;
	df_text_copy(dd_slice_of(s->text, sizeof s->text), text);
	if (!s->previewing)
	{
		df_text_copy(dd_slice_of(s->typed_text, sizeof s->typed_text), text);
	}
}

void df_address_box_on_commit(df_address_box_state* s, df_view_state* vs, ui_view* view, uint32_t id, dd_string text)
{
	if (s == NULL)
	{
		return;
	}
	s->editing = false;
	s->previewing = false;
	df_text_copy(dd_slice_of(s->text, sizeof s->text), text);
	df_text_copy(dd_slice_of(s->typed_text, sizeof s->typed_text), text);
	if (view != NULL && ui_view_shown(view))
	{
		(void)ui_set_text(view, id, text);
	}
	if (vs != NULL)
	{
		df_view_state_open_text(vs, text);
	}
	df_frame_focus_view();
}

df_address_escape_result df_address_box_escape(df_address_box_state* s, ui_view* view, uint32_t id)
{
	df_address_escape_result res = {false, false, false, false};
	if (s == NULL)
	{
		return res;
	}
	res.handled = true;
	if (s->previewing)
	{
		s->previewing = false;
		const dd_string typed = df_text_of(dd_view_of(s->typed_text, sizeof s->typed_text));
		df_text_copy(dd_slice_of(s->text, sizeof s->text), typed);
		if (view != NULL && ui_view_shown(view))
		{
			(void)ui_set_text(view, id, typed);
		}
		res.select_first_completion = true;
		return res;
	}
	s->editing = false;
	const dd_string orig = df_text_of(dd_view_of(s->original_text, sizeof s->original_text));
	df_text_copy(dd_slice_of(s->text, sizeof s->text), orig);
	if (view != NULL && ui_view_shown(view))
	{
		(void)ui_set_text(view, id, orig);
	}
	df_frame_focus_view();
	res.close_popup = true;
	res.focus_view = true;
	return res;
}

bool df_address_box_on_cancel(df_address_box_state* s, ui_view* view, uint32_t id)
{
	return df_address_box_escape(s, view, id).handled;
}

df_address_end_result df_address_box_end(df_address_box_state* s, ui_view* view, uint32_t id)
{
	df_address_end_result res = {false};
	if (s == NULL)
	{
		return res;
	}
	if (s->previewing)
	{
		s->previewing = false;
		const dd_string typed = df_text_of(dd_view_of(s->typed_text, sizeof s->typed_text));
		df_text_copy(dd_slice_of(s->text, sizeof s->text), typed);
		if (view != NULL && ui_view_shown(view))
		{
			(void)ui_set_text(view, id, typed);
		}
		res.set_edit_text = true;
	}
	return res;
}

void df_address_box_accept(df_address_box_state* s, dd_string text)
{
	if (s == NULL)
	{
		return;
	}
	s->previewing = false;
	df_text_copy(dd_slice_of(s->typed_text, sizeof s->typed_text), text);
	df_text_copy(dd_slice_of(s->text, sizeof s->text), text);
}

dd_status df_address_box_fill_completions(df_match_candidate_view candidates, ui_reply* reply)
{
	if (reply == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	char text_buf[DF_PATH_CAP];
	char detail_buf[DF_LINE_CAP];

	for (size_t i = 0; i < candidates.len; ++i)
	{
		dd_status st = df_match_reply_choice(reply, &candidates.p[i], (uint64_t)(i + 1),
		                                     dd_slice_of(text_buf, sizeof text_buf),
		                                     dd_slice_of(detail_buf, sizeof detail_buf));
		if (st != DD_OK)
		{
			return st;
		}
	}
	return DD_OK;
}

df_icon df_address_icon(const df_search* search)
{
	if (search == NULL)
	{
		return DF_ICON_SEARCH;
	}
	if (df_search_has_recursive_selector(search))
	{
		return DF_ICON_RECURSIVE;
	}
	if (df_search_has_selector(search))
	{
		return DF_ICON_FOLDER;
	}
	if (df_search_has_terms(search))
	{
		df_prop_id first = df_search_first_type(search);
		if (first != DF_PROP_NONE)
		{
			df_icon icon = df_prop_key_of(first)->icon;
			if (icon != DF_ICON_STAR && icon != DF_ICON_NONE)
			{
				return icon;
			}
		}
	}
	return DF_ICON_SEARCH;
}

/* ---- Filter box ---------------------------------------------------------------------------------------------- */

void df_filter_box_init(df_filter_box_state* s, dd_string initial_text)
{
	if (s == NULL)
	{
		return;
	}
	memset(s, 0, sizeof *s);
	df_text_copy(dd_slice_of(s->text, sizeof s->text), initial_text);
	df_text_copy(dd_slice_of(s->original_text, sizeof s->original_text), initial_text);
}

void df_filter_box_focus(df_filter_box_state* s, bool has_focus, dd_string current_filter)
{
	if (s == NULL)
	{
		return;
	}
	if (has_focus && !s->focused)
	{
		s->focused = true;
		df_text_copy(dd_slice_of(s->original_text, sizeof s->original_text), current_filter);
	}
	else if (!has_focus && s->focused)
	{
		s->focused = false;
	}
}

void df_filter_box_on_change(df_filter_box_state* s, df_view_state* vs, dd_string text, bool is_faces)
{
	if (s == NULL)
	{
		return;
	}
	df_text_copy(dd_slice_of(s->text, sizeof s->text), text);
	if (is_faces)
	{
		df_view_faces_filter_people(vs, text);
	}
	else if (vs != NULL)
	{
		df_filter_wildcard(&vs->filter, text);
		df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
	}
}

bool df_filter_box_on_commit(df_filter_box_state* s)
{
	(void)s;
	/* The filter applies as it is typed, so Enter hands the keyboard back to the list it filtered. */
	df_frame_focus_view();
	return true;
}

bool df_filter_box_on_cancel(df_filter_box_state* s, df_view_state* vs, ui_view* view, uint32_t id, bool is_faces)
{
	if (s == NULL)
	{
		return false;
	}
	dd_string orig = df_text_of(dd_view_of(s->original_text, sizeof s->original_text));
	df_filter_box_set_text(s, view, id, orig);
	df_filter_box_on_change(s, vs, orig, is_faces);
	df_frame_focus_view();
	return true;
}

void df_filter_box_set_text(df_filter_box_state* s, ui_view* view, uint32_t id, dd_string text)
{
	if (s == NULL)
	{
		return;
	}
	df_text_copy(dd_slice_of(s->text, sizeof s->text), text);
	if (view != NULL && ui_view_shown(view))
	{
		(void)ui_set_text(view, id, text);
	}
}

/* ---- Item size and face size sliders ------------------------------------------------------------------------- */

void df_item_size_slider_init(df_item_size_slider_state* s)
{
	if (s == NULL)
	{
		return;
	}
	memset(s, 0, sizeof *s);
	s->slider.value = (double)df_settings_item_scale_slider_position(df_setting());
}

void df_item_size_slider_on_change(df_item_size_slider_state* s, double value, bool tracking)
{
	if (s == NULL)
	{
		return;
	}
	int32_t pos = (int32_t)llround(value);
	if (pos < DF_ITEM_SIZE_SLIDER_MIN)
	{
		pos = DF_ITEM_SIZE_SLIDER_MIN;
	}
	if (pos > DF_ITEM_SIZE_SLIDER_MAX)
	{
		pos = DF_ITEM_SIZE_SLIDER_MAX;
	}

	s->slider.value = (double)pos;
	df_settings_set_item_scale_position(df_setting(), pos);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT);

	if (tracking)
	{
		s->dragging = true;
	}
	else if (s->dragging)
	{
		s->dragging = false;
		/* A drag is pointer work, and the keyboard still belongs to the list it resized. */
		df_frame_focus_view();
	}
}

void df_item_size_slider_sync(df_item_size_slider_state* s, ui_view* view, uint32_t id)
{
	if (s == NULL || s->dragging)
	{
		return;
	}
	double pos = (double)df_settings_item_scale_slider_position(df_setting());
	if (s->slider.value != pos)
	{
		s->slider.value = pos;
		if (view != NULL && ui_view_shown(view))
		{
			ui_update(view, id);
		}
	}
}

void df_face_size_slider_init(df_face_size_slider_state* s)
{
	if (s == NULL)
	{
		return;
	}
	memset(s, 0, sizeof *s);
	s->slider.value = (double)df_setting()->faces.tile_size;
}

void df_face_size_slider_on_change(df_face_size_slider_state* s, double value, bool tracking)
{
	if (s == NULL)
	{
		return;
	}
	int32_t size = (int32_t)llround(value);
	if (size < DF_FACE_SIZE_SLIDER_MIN)
	{
		size = DF_FACE_SIZE_SLIDER_MIN;
	}
	if (size > DF_FACE_SIZE_SLIDER_MAX)
	{
		size = DF_FACE_SIZE_SLIDER_MAX;
	}

	df_settings* cfg = df_setting();
	if (cfg->faces.tile_size != size)
	{
		cfg->faces.tile_size = size;
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT);
	}
	if (tracking)
	{
		s->dragging = true;
	}
	else
	{
		if (s->dragging)
		{
			s->dragging = false;
			df_frame_focus_view();
		}
		df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE);
	}
}

void df_face_size_slider_sync(df_face_size_slider_state* s, ui_view* view, uint32_t id)
{
	if (s == NULL || s->dragging)
	{
		return;
	}
	double size = (double)df_setting()->faces.tile_size;
	if (s->slider.value != size)
	{
		s->slider.value = size;
		if (view != NULL && ui_view_shown(view))
		{
			ui_update(view, id);
		}
	}
}

/* ---- Totals label -------------------------------------------------------------------------------------------- */

void df_totals_init(df_totals_state* s)
{
	if (s == NULL)
	{
		return;
	}
	memset(s, 0, sizeof *s);
}

void df_totals_update(df_totals_state* s, ui_view* view, uint32_t id, const df_file_group_histogram* summary,
                      bool is_init_complete)
{
	if (s == NULL || summary == NULL)
	{
		return;
	}
	dd_string formatted = df_format_items_totals(summary, is_init_complete, dd_slice_of(s->text, sizeof s->text));
	if (view != NULL && ui_view_shown(view))
	{
		(void)ui_set_text(view, id, formatted);
	}
}

/* ---- Title controls ------------------------------------------------------------------------------------------ */

void df_title_controls_init(df_title_controls_state* s)
{
	if (s == NULL)
	{
		return;
	}
	memset(s, 0, sizeof *s);
}

df_icon df_volume_icon(int32_t media_volume)
{
	if (media_volume <= 0)
	{
		return DF_ICON_MUTE;
	}
	if (media_volume <= 250)
	{
		return DF_ICON_VOLUME0;
	}
	if (media_volume <= 500)
	{
		return DF_ICON_VOLUME1;
	}
	if (media_volume <= 750)
	{
		return DF_ICON_VOLUME2;
	}
	return DF_ICON_VOLUME3;
}

/* ---- Shared control helpers ---------------------------------------------------------------------------------- */

dd_string df_orientation_to_string(dd_orientation o)
{
	switch (o)
	{
	case DD_ORIENTATION_TOP_LEFT: return df_tt(DF_T_ORIENTATION_TOP_LEFT);
	case DD_ORIENTATION_TOP_RIGHT: return df_tt(DF_T_ORIENTATION_TOP_RIGHT);
	case DD_ORIENTATION_BOTTOM_RIGHT: return df_tt(DF_T_ORIENTATION_BOTTOM_RIGHT);
	case DD_ORIENTATION_BOTTOM_LEFT: return df_tt(DF_T_ORIENTATION_BOTTOM_LEFT);
	case DD_ORIENTATION_LEFT_TOP: return df_tt(DF_T_ORIENTATION_LEFT_TOP);
	case DD_ORIENTATION_RIGHT_TOP: return df_tt(DF_T_ORIENTATION_RIGHT_TOP);
	case DD_ORIENTATION_RIGHT_BOTTOM: return df_tt(DF_T_ORIENTATION_RIGHT_BOTTOM);
	case DD_ORIENTATION_LEFT_BOTTOM: return df_tt(DF_T_ORIENTATION_LEFT_BOTTOM);
	case DD_ORIENTATION_NONE: break;
	}
	return (dd_string){NULL, 0};
}

int32_t df_rating_from_point(ld_rectf rating_bounds, ld_pointf loc)
{
	float cell_w = rating_bounds.width / (float)DF_RATING_STAR_COUNT;
	if (cell_w < 1.0f)
	{
		cell_w = 1.0f;
	}
	int32_t star = (int32_t)floorf((loc.x - rating_bounds.x) / cell_w) + 1;
	if (star < 1)
	{
		star = 1;
	}
	if (star > DF_RATING_STAR_COUNT)
	{
		star = DF_RATING_STAR_COUNT;
	}
	return star;
}

int32_t df_rating_edit_cell_to_rating(int32_t cell)
{
	return cell <= 0 ? -1 : cell;
}

ld_rectf df_scrubber_track_bounds(ld_rectf logical_bounds, float time_width)
{
	if (logical_bounds.width <= 0.0f || logical_bounds.height <= 0.0f)
	{
		return (ld_rectf){0.0f, 0.0f, 0.0f, 0.0f};
	}
	if (logical_bounds.width <= time_width * 4.0f)
	{
		return (ld_rectf){logical_bounds.x, logical_bounds.y, logical_bounds.width, logical_bounds.height * 0.5f};
	}
	return (ld_rectf){logical_bounds.x + time_width, logical_bounds.y, logical_bounds.width - time_width * 2.0f,
	                  logical_bounds.height};
}

float df_scrubber_x_of_time(ld_rectf track, double t, double media_start, double media_end)
{
	double length = media_end - media_start;
	if (length <= 0.0)
	{
		return track.x;
	}
	double x = (double)track.x + (t - media_start) * (double)track.width / length;
	if (x < (double)track.x)
	{
		x = (double)track.x;
	}
	if (x > (double)(track.x + track.width))
	{
		x = (double)(track.x + track.width);
	}
	return (float)x;
}

double df_scrubber_time_moved(double t, float dx, float track_width, double media_start, double media_end)
{
	if (track_width <= 0.0f || media_end <= media_start)
	{
		return t;
	}
	double next = t + (double)dx * (media_end - media_start) / (double)track_width;
	if (next < media_start)
	{
		next = media_start;
	}
	if (next > media_end)
	{
		next = media_end;
	}
	return next;
}

void df_scrubber_kept_range(double trim_start, double trim_end, double media_start, double media_end, double* out_start,
                            double* out_end)
{
	double max_end = media_end > media_start ? media_end : media_start;
	double start = trim_start;
	if (start < media_start)
	{
		start = media_start;
	}
	if (start > max_end)
	{
		start = max_end;
	}

	double end = media_end;
	if (trim_end > 0.0)
	{
		end = trim_end;
		if (end < start)
		{
			end = start;
		}
		if (end > max_end)
		{
			end = max_end;
		}
	}

	if (out_start != NULL)
	{
		*out_start = start;
	}
	if (out_end != NULL)
	{
		*out_end = end;
	}
}

bool df_scrubber_wheel(ld_rect bounds, ld_point loc, int32_t delta, int32_t* wheel_pending,
                       const struct df_display_state* display, struct df_av_player* player)
{
	if (loc.x < bounds.left || loc.x >= bounds.right || loc.y < bounds.top || loc.y >= bounds.bottom)
	{
		return false;
	}
	int32_t local_pending = 0;
	int32_t* pending = wheel_pending != NULL ? wheel_pending : &local_pending;
	*pending += delta;
	const int32_t notches = *pending / 60;
	*pending -= notches * 60;
	if (notches != 0 && display != NULL && df_display_state_can_seek_steps(display) && player != NULL)
	{
		df_av_player_seek(player, display->session, df_display_state_seek_steps_target(display, notches, df_av_now()),
		                  false);
	}
	return true;
}
