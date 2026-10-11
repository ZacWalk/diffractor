// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Selection panel row builders, day counts, on-this-day, visit timeline refresh,
// navigation/open, texture_state lifecycle and drawing, display loading, and tick loop.

#include "model.h"

#include "app.h"
#include "app_colors.h"
#include "app_util.h"
#include "av_format.h"
#include "av_player.h"
#include "av_tracker.h"
#include "crypto.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "libfiles/exif.h"
#include "metadata.h"
#include "model_bulk_change.h"
#include "model_display.h"
#include "model_index.h"
#include "model_internal.h"
#include "model_location.h"
#include "model_property.h"
#include "model_related.h"
#include "model_search.h"
#include "model_tags.h"
#include "model_visits.h"
#include "util_interfaces.h"
#include "view_items.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Selection row helpers ----------------------------------------------------------------------------------- */

static dd_status push_row(df_array* out_rows, df_icon icon, df_command command, dd_string label, dd_string value,
                          const df_search* link, bool important)
{
	df_selection_row* row = (df_selection_row*)df_array_push(out_rows);
	if (row == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(row, 0, sizeof *row);
	row->key = out_rows->count;
	row->icon = icon;
	row->command = command;
	row->label = df_intern(label);
	row->value = df_intern(value);
	if (link != NULL)
	{
		row->link = *link;
		row->has_link = true;
	}
	row->important = important;
	return DD_OK;
}

static void group_rows(df_array* rows, size_t first)
{
	for (size_t i = first; i < rows->count; ++i)
	{
		df_selection_row* row = df_array_at(rows, i);
		row->group = (uint32_t)first + 1u;
	}
}

static df_search_result search_item_match(const df_view_state* self, const df_item* item)
{
	if (self == NULL || item == NULL || item->file == NULL || df_search_is_empty(&self->search))
	{
		return df_search_result_none();
	}
	df_search_matcher matcher;
	df_location_cache* locs = self->item_index != NULL ? self->item_index->locations : NULL;
	if (df_search_matcher_init(&matcher, &self->search, 0, locs, NULL) != DD_OK)
	{
		return df_search_result_none();
	}
	char path_buf[DF_PATH_CAP];
	const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
	const df_search_result res = df_search_matcher_match_item(&matcher, path, item->file);
	df_search_matcher_free(&matcher);
	return res;
}

static bool search_result_is_match(df_search_result sr, df_prop_id prop)
{
	return sr.type == DF_SEARCH_RESULT_MATCH_PROP && sr.key == prop;
}

static inline int64_t utc_to_local(int64_t utc)
{
	int64_t local = utc;
	(void)sys_utc_to_local(utc, &local);
	return local;
}

static dd_string format_item_date_text(const df_item* item, dd_slice_u8 out)
{
	if (item->media_created != 0)
	{
		const dd_string s = df_format_date(item->media_created, out);
		if (s.len > 0)
		{
			return s;
		}
	}
	return df_format_date(utc_to_local(item->modified), out);
}

static dd_status add_selected_day(const df_search* search, const df_item* item, df_array* rows)
{
	const int64_t created = df_item_file_or_metadata_created(item);
	const int64_t modified = utc_to_local(item->modified);
	const bool by_created = df_date_is_valid(created) && df_search_is_match_date(search, DF_PROP_CREATED_UTC, created);
	const bool by_modified = !by_created && df_date_is_valid(modified) &&
	                         df_search_is_match_date(search, DF_PROP_MODIFIED, modified);
	const int64_t date = by_created ? created : by_modified ? modified : item->media_created;
	if (!df_date_is_valid(date))
	{
		return DD_OK;
	}
	const txt_day day = txt_date_to_day((txt_date){(uint64_t)date});
	const df_date_parts_prop target = by_created    ? DF_DATE_PARTS_CREATED
	                                  : by_modified ? DF_DATE_PARTS_MODIFIED
	                                                : DF_DATE_PARTS_ORIGINAL;
	const df_text_id label = by_created    ? DF_T_PROP_NAME_CREATED
	                         : by_modified ? DF_T_PROP_NAME_MODIFIED
	                                       : DF_T_PROP_NAME_ORIGINAL;
	df_search link;
	df_search_init(&link);
	const dd_status result = df_search_add_day(&link, day.day, day.month, day.year, target);
	if (result != DD_OK)
	{
		return result;
	}
	const bool matched = by_created || by_modified || df_search_is_match_date(search, DF_PROP_CREATED_EXIF, date);
	uint8_t buf[DF_SHORT_TEXT_CAP];
	const dd_slice_u8 storage = dd_slice_of(buf, sizeof buf);
	size_t len = 0;
	const dd_status formatted = pf_format_calendar_day(date, storage, &len);
	if (formatted != DD_OK && formatted != DD_UNSUPPORTED)
	{
		return formatted;
	}
	const int64_t midnight = (int64_t)txt_date_from_days(txt_date_to_days((txt_date){(uint64_t)date})).intervals;
	const dd_string text = formatted == DD_OK ? dd_string_make(buf, len) : df_format_date(midnight, storage);
	return push_row(rows, DF_ICON_TIME, DF_CMD_NONE, df_tt_prep(df_tt(label)), text, &link, matched);
}

static dd_string format_size_text(uint64_t bytes, dd_slice_u8 out)
{
	const df_fmt_arg arg = df_arg_size(bytes);
	return df_format(df_cs("{}"), (df_fmt_args){&arg, 1}, out);
}

static bool is_shown_folder(const df_search* search, dd_string folder)
{
	if (search == NULL || folder.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < search->selector_count; ++i)
	{
		if (df_text_ieq(search->selectors[i].folder, folder))
		{
			return true;
		}
	}
	return false;
}

static dd_status add_on_this_day_row(df_view_state* self, const df_item* item, df_array* out_rows)
{
	if (item->ft->group != &df_file_group_photo && item->ft->group != &df_file_group_video)
	{
		return DD_OK;
	}
	if (item->media_created == 0)
	{
		return DD_OK;
	}
	const txt_day day = txt_date_to_day((txt_date){(uint64_t)item->media_created});
	const df_array* years = df_view_state_on_this_day_years(self, day.month, day.day);
	if (years == NULL || years->count == 0)
	{
		return DD_OK;
	}
	bool all_same = true;
	for (size_t i = 0; i < years->count; ++i)
	{
		if (*(const int32_t*)df_array_at(years, i) != day.year)
		{
			all_same = false;
			break;
		}
	}
	if (all_same)
	{
		return DD_OK;
	}

	char plural_buf[DF_LINE_CAP];
	const dd_string years_text = df_format_plural(DF_P_ON_THIS_DAY_YEARS_FMT, (int64_t)years->count, 0,
	                                              dd_slice_of(plural_buf, sizeof plural_buf));
	char text_buf[DF_LINE_CAP];
	const dd_string heading = df_tt(DF_T_RELATED_GROUP_ON_THIS_DAY);
	const int n = snprintf(text_buf, sizeof text_buf, "%.*s \xC2\xB7 %.*s", (int)heading.len, (const char*)heading.p,
	                       (int)years_text.len, (const char*)years_text.p);
	const dd_string text = n > 0 ? dd_string_make((const uint8_t*)text_buf, (size_t)n) : heading;

	df_search link;
	df_search_init(&link);
	const df_on_this_day_exclusions* ex = df_current_on_this_day_exclusions();
	(void)df_on_this_day_search(day.month, day.day, ex, &link);
	if (ex != NULL)
	{
		df_shared_release(&ex->shared);
	}
	return push_row(out_rows, DF_ICON_TIME, DF_CMD_NONE, df_tt(DF_T_RELATED_GROUP_ON_THIS_DAY), text, &link, false);
}

static dd_status add_dims_rows(uint32_t width, uint32_t height, df_file_type_ref ft, bool is_rank, dd_string label,
                               df_array* out_rows)
{
	if (width == 0 || height == 0)
	{
		return DD_OK;
	}
	const uint64_t area = (uint64_t)width * (uint64_t)height;
	if (area > (uint64_t)INT32_MAX)
	{
		return DD_OK;
	}

	const ld_size dims = {(int32_t)width, (int32_t)height};
	char buf[DF_SHORT_TEXT_CAP];
	const dd_string dims_str = df_format_dimensions(dims, dd_slice_of(buf, sizeof buf));
	dd_status st = push_row(out_rows, ft->icon, DF_CMD_NONE, label, dims_str, NULL, is_rank);
	if (st != DD_OK)
	{
		return st;
	}

	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_AV))
	{
		const dd_string vres = df_format_video_resolution(dims);
		if (vres.len > 0)
		{
			st = push_row(out_rows, ft->icon, DF_CMD_NONE, label, vres, NULL, false);
		}
	}
	else
	{
		const double mp = ((double)dims.width * (double)dims.height) / 1000000.0;
		if (mp > 0.9)
		{
			const dd_string px = df_format_pixels(dims, ft, dd_slice_of(buf, sizeof buf));
			st = push_row(out_rows, ft->icon, DF_CMD_NONE, label, px, NULL, false);
		}
	}
	return st;
}

static dd_status add_prop_link(df_icon icon, df_prop_id prop, dd_string text, df_search_result sr, df_array* out_rows)
{
	if (text.len == 0)
	{
		return DD_OK;
	}
	df_search link;
	df_search_init(&link);
	(void)df_search_add_prop_text(&link, prop, text);
	const dd_string label = df_prop_key_text(df_prop_key_of(prop));
	return push_row(out_rows, icon, DF_CMD_NONE, label, text, &link, search_result_is_match(sr, prop));
}

static dd_status add_coding_rows(const df_item_metadata* md, df_search_result sr, df_array* out_rows)
{
	char buf[DF_SHORT_TEXT_CAP];
	if (md->frame_rate > 0.0f)
	{
		const dd_string fr = df_format_frame_rate(md->frame_rate, dd_slice_of(buf, sizeof buf));
		df_search link;
		df_search_init(&link);
		(void)df_search_add_prop_double(&link, DF_PROP_FRAME_RATE, (double)md->frame_rate);
		const dd_status st = push_row(out_rows, DF_ICON_VIDEO, DF_CMD_NONE,
		                              df_prop_key_text(df_prop_key_of(DF_PROP_FRAME_RATE)), fr, &link,
		                              search_result_is_match(sr, DF_PROP_FRAME_RATE));
		if (st != DD_OK)
		{
			return st;
		}
	}
	if (df_item_metadata_is_hdr(md))
	{
		const dd_string kind = df_format_hdr((df_hdr_kind)md->hdr);
		char hdr_buf[DF_SHORT_TEXT_CAP];
		const int n = snprintf(hdr_buf, sizeof hdr_buf, "HDR %.*s", (int)kind.len, (const char*)kind.p);
		const dd_string hdr_text = n > 0 ? dd_string_make((const uint8_t*)hdr_buf, (size_t)n) : kind;
		df_search link;
		df_search_init(&link);
		(void)df_search_add_prop_text(&link, DF_PROP_HDR, kind);
		const dd_status st = push_row(out_rows, DF_ICON_PHOTO, DF_CMD_NONE,
		                              df_prop_key_text(df_prop_key_of(DF_PROP_HDR)), hdr_text, &link,
		                              search_result_is_match(sr, DF_PROP_HDR));
		if (st != DD_OK)
		{
			return st;
		}
	}
	return add_prop_link(DF_ICON_PHOTO, DF_PROP_COLOR_PROFILE, df_interned_text(df_item_details_of(md)->color_profile),
	                     sr, out_rows);
}

static dd_status add_camera_rows(const df_item_metadata* md, df_search_result sr, df_array* out_rows)
{
	char buf[DF_SHORT_TEXT_CAP];
	dd_status st = add_prop_link(DF_ICON_CAMERA, DF_PROP_CAMERA_MODEL, df_interned_text(md->camera_model), sr,
	                             out_rows);
	if (st != DD_OK)
	{
		return st;
	}
	if (fabs(md->exposure_time) > 1e-9)
	{
		const dd_string exp = df_format_exposure(md->exposure_time, dd_slice_of(buf, sizeof buf));
		df_search link;
		df_search_init(&link);
		(void)df_search_add_prop_double(&link, DF_PROP_EXPOSURE_TIME, (double)md->exposure_time);
		st = push_row(out_rows, DF_ICON_CAMERA, DF_CMD_NONE, df_prop_key_text(df_prop_key_of(DF_PROP_EXPOSURE_TIME)),
		              exp, &link, search_result_is_match(sr, DF_PROP_EXPOSURE_TIME));
		if (st != DD_OK)
		{
			return st;
		}
	}
	if (fabs(md->f_number) > 1e-9)
	{
		const dd_string fn = df_format_f_num(md->f_number, dd_slice_of(buf, sizeof buf));
		df_search link;
		df_search_init(&link);
		(void)df_search_add_prop_double(&link, DF_PROP_F_NUMBER, (double)md->f_number);
		st = push_row(out_rows, DF_ICON_CAMERA, DF_CMD_NONE, df_prop_key_text(df_prop_key_of(DF_PROP_F_NUMBER)), fn,
		              &link, search_result_is_match(sr, DF_PROP_F_NUMBER));
		if (st != DD_OK)
		{
			return st;
		}
	}
	if (md->iso_speed != 0)
	{
		const dd_string iso = df_format_iso(md->iso_speed, dd_slice_of(buf, sizeof buf));
		df_search link;
		df_search_init(&link);
		(void)df_search_add_prop_int(&link, DF_PROP_ISO_SPEED, md->iso_speed);
		st = push_row(out_rows, DF_ICON_CAMERA, DF_CMD_NONE, df_prop_key_text(df_prop_key_of(DF_PROP_ISO_SPEED)), iso,
		              &link, search_result_is_match(sr, DF_PROP_ISO_SPEED));
		if (st != DD_OK)
		{
			return st;
		}
	}
	if (fabs(md->focal_length) > 1e-9)
	{
		const dd_string fl = df_format_focal_length(md->focal_length, md->focal_length_35mm_equivalent,
		                                            dd_slice_of(buf, sizeof buf));
		df_search link;
		df_search_init(&link);
		(void)df_search_add_prop_double(&link, DF_PROP_FOCAL_LENGTH, (double)md->focal_length);
		st = push_row(out_rows, DF_ICON_CAMERA, DF_CMD_NONE, df_prop_key_text(df_prop_key_of(DF_PROP_FOCAL_LENGTH)), fl,
		              &link, search_result_is_match(sr, DF_PROP_FOCAL_LENGTH));
		if (st != DD_OK)
		{
			return st;
		}
	}
	return add_prop_link(DF_ICON_CAMERA, DF_PROP_LENS, df_interned_text(md->lens), sr, out_rows);
}

static dd_status add_album_rows(const df_item_metadata* md, df_search_result sr, df_array* out_rows)
{
	const df_item_details* details = df_item_details_of(md);
	dd_status st = add_prop_link(DF_ICON_DISK, DF_PROP_ALBUM, df_interned_text(details->album), sr, out_rows);
	if (st != DD_OK)
	{
		return st;
	}
	st = add_prop_link(DF_ICON_DISK, DF_PROP_SHOW, df_interned_text(details->show), sr, out_rows);
	if (st != DD_OK)
	{
		return st;
	}
	if (md->year != 0)
	{
		char buf[32];
		const int n = snprintf(buf, sizeof buf, "%" PRId32, md->year);
		const dd_string ys = n > 0 ? dd_string_make((const uint8_t*)buf, (size_t)n) : df_cs("");
		df_search link;
		df_search_init(&link);
		(void)df_search_add_prop_int(&link, DF_PROP_YEAR, md->year);
		st = push_row(out_rows, DF_ICON_DISK, DF_CMD_NONE, df_prop_key_text(df_prop_key_of(DF_PROP_YEAR)), ys, &link,
		              search_result_is_match(sr, DF_PROP_YEAR));
		if (st != DD_OK)
		{
			return st;
		}
	}
	return add_prop_link(DF_ICON_DISK, DF_PROP_GENRE, df_interned_text(details->genre), sr, out_rows);
}

static dd_status add_artist_rows(const df_item_metadata* md, df_search_result sr, df_array* out_rows)
{
	const df_item_details* md_details = df_item_details_of(md);
	dd_status st = add_prop_link(DF_ICON_PERSON, DF_PROP_ARTIST, df_interned_text(md_details->artist), sr, out_rows);
	if (st != DD_OK)
	{
		return st;
	}
	return add_prop_link(DF_ICON_PERSON, DF_PROP_ALBUM_ARTIST, df_interned_text(md_details->album_artist), sr,
	                     out_rows);
}

static dd_status add_retro_rows(const df_item_metadata* md, df_search_result sr, df_array* out_rows)
{
	const df_item_details* md_details = df_item_details_of(md);
	dd_status st = add_prop_link(DF_ICON_RETRO, DF_PROP_SYSTEM, df_interned_text(md_details->system), sr, out_rows);
	if (st != DD_OK)
	{
		return st;
	}
	return add_prop_link(DF_ICON_RETRO, DF_PROP_GAME, df_interned_text(md_details->game), sr, out_rows);
}

static dd_status add_people_rows(const df_item_metadata* md, df_search_result sr, df_array* out_rows)
{
	if (md == NULL || df_interned_text(md->people).len == 0)
	{
		return DD_OK;
	}
	enum
	{
		MAX_PEOPLE = 6
	};
	size_t count = 0;
	size_t more = 0;
	size_t start = 0;
	for (size_t i = 0; i <= df_interned_text(md->people).len; ++i)
	{
		if (i == df_interned_text(md->people).len || df_interned_text(md->people).p[i] == ';' ||
		    df_interned_text(md->people).p[i] == ',' || df_interned_text(md->people).p[i] == '\t')
		{
			const dd_string name = txt_str_trim(dd_string_make(df_interned_text(md->people).p + start, i - start));
			start = i + 1;
			if (name.len == 0)
			{
				continue;
			}
			if (count < MAX_PEOPLE)
			{
				const dd_status st = add_prop_link(DF_ICON_ALBUM_ARTIST, DF_PROP_PERSON, name, sr, out_rows);
				if (st != DD_OK)
				{
					return st;
				}
				++count;
			}
			else
			{
				++more;
			}
		}
	}
	if (more > 0)
	{
		char buf[32];
		const int n = snprintf(buf, sizeof buf, "+%zu", more);
		const dd_string text = n > 0 ? dd_string_make((const uint8_t*)buf, (size_t)n) : df_cs("");
		return push_row(out_rows, DF_ICON_ALBUM_ARTIST, DF_CMD_NONE, df_prop_key_text(df_prop_key_of(DF_PROP_PERSON)),
		                text, NULL, false);
	}
	return DD_OK;
}

static dd_status add_location_rows(df_view_state* self, const df_item_metadata* md, df_search_result sr,
                                   bool inline_actions, df_array* out_rows)
{
	if (md == NULL)
	{
		return DD_OK;
	}
	const dd_string loc_label = df_tt(DF_T_LOCATION_TITLE);
	const df_command cmd = inline_actions ? DF_CMD_NONE : DF_CMD_TOOL_LOCATE;
	const dd_string place_label = inline_actions ? df_tt(DF_T_PROP_NAME_PLACE) : loc_label;
	const dd_string state_label = inline_actions ? df_tt(DF_T_PROP_NAME_STATE) : loc_label;
	dd_string country_label = inline_actions ? df_tt(DF_T_PROP_NAME_COUNTRY) : loc_label;
	size_t context;
	if (inline_actions && txt_ifind(country_label, df_cs("//"), &context))
	{
		country_label.len = context;
	}
	size_t added = 0;

	if (df_interned_text(md->location_place).len > 0)
	{
		df_search link;
		df_search_init(&link);
		(void)df_search_add_location_name(&link, df_interned_text(md->location_place), DF_LOCATION_LEVEL_PLACE);
		const dd_status st = push_row(out_rows, DF_ICON_LOCATION, cmd, place_label,
		                              df_interned_text(md->location_place), &link,
		                              search_result_is_match(sr, DF_PROP_LOCATION_PLACE));
		if (st != DD_OK)
		{
			return st;
		}
		++added;
	}
	if (df_interned_text(md->location_state).len > 0)
	{
		df_search link;
		df_search_init(&link);
		(void)df_search_add_location_name(&link, df_interned_text(md->location_state), DF_LOCATION_LEVEL_STATE);
		const dd_status st = push_row(out_rows, DF_ICON_LOCATION, cmd, state_label,
		                              df_interned_text(md->location_state), &link,
		                              search_result_is_match(sr, DF_PROP_LOCATION_STATE));
		if (st != DD_OK)
		{
			return st;
		}
		++added;
	}
	if (df_interned_text(md->location_country).len > 0)
	{
		df_search link;
		df_search_init(&link);
		(void)df_search_add_location_name(&link, df_interned_text(md->location_country), DF_LOCATION_LEVEL_COUNTRY);
		const dd_status st = push_row(out_rows, DF_ICON_LOCATION, cmd, country_label,
		                              df_interned_text(md->location_country), &link,
		                              search_result_is_match(sr, DF_PROP_LOCATION_COUNTRY));
		if (st != DD_OK)
		{
			return st;
		}
		++added;
	}

	if (added == 0 && df_gps_is_valid(md->coordinate))
	{
		const df_located_place* derived = df_view_state_derived_location(self, md->coordinate);
		if (derived == NULL)
		{
			const dd_status st = push_row(out_rows, DF_ICON_LOCATION, cmd, loc_label, df_tt(DF_T_LOADING), NULL, false);
			if (st != DD_OK)
			{
				return st;
			}
			++added;
		}
		else if (df_located_place_is_located(derived))
		{
			const bool has_place = derived->place.place.len > 0;
			const dd_string search_text = has_place ? derived->place.place : derived->place.country;
			char name_buf[DF_LINE_CAP];
			const dd_string display = df_attributed_name(derived, dd_slice_of(name_buf, sizeof name_buf));
			if (search_text.len == 0)
			{
				const dd_status st = push_row(out_rows, DF_ICON_LOCATION, cmd, loc_label, display, NULL, false);
				if (st != DD_OK)
				{
					return st;
				}
			}
			else
			{
				df_search link;
				df_search_init(&link);
				(void)df_search_add_location_name(&link, search_text,
				                                  has_place ? DF_LOCATION_LEVEL_PLACE : DF_LOCATION_LEVEL_COUNTRY);
				const df_prop_id pid = has_place ? DF_PROP_LOCATION_PLACE : DF_PROP_LOCATION_COUNTRY;
				const dd_string label = has_place ? place_label : country_label;
				const dd_status st = push_row(out_rows, DF_ICON_LOCATION, cmd, label, display, &link,
				                              search_result_is_match(sr, pid));
				if (st != DD_OK)
				{
					return st;
				}
			}
			++added;
		}
	}

	if (added > 0 && df_gps_is_valid(md->coordinate))
	{
		const dd_string label = inline_actions ? df_tt(DF_T_COMMAND_EXPLORE_ITEM) : loc_label;
		return push_row(out_rows, DF_ICON_WORLD, DF_CMD_EXPLORE_ITEM, label, df_cs(""), NULL, false);
	}
	return DD_OK;
}

static dd_status add_copyright_rows(const df_item_metadata* md, df_search_result sr, df_array* out_rows)
{
	const df_item_details* md_details = df_item_details_of(md);
	dd_status st = add_prop_link(DF_ICON_COPYRIGHT, DF_PROP_COPYRIGHT_NOTICE,
	                             df_interned_text(md_details->copyright_notice), sr, out_rows);
	if (st != DD_OK)
	{
		return st;
	}
	st = add_prop_link(DF_ICON_COPYRIGHT, DF_PROP_COPYRIGHT_CREATOR, df_interned_text(md_details->copyright_creator),
	                   sr, out_rows);
	if (st != DD_OK)
	{
		return st;
	}
	st = add_prop_link(DF_ICON_COPYRIGHT, DF_PROP_COPYRIGHT_CREDIT, df_interned_text(md_details->copyright_credit), sr,
	                   out_rows);
	if (st != DD_OK)
	{
		return st;
	}
	st = add_prop_link(DF_ICON_COPYRIGHT, DF_PROP_COPYRIGHT_SOURCE, df_interned_text(md_details->copyright_source), sr,
	                   out_rows);
	if (st != DD_OK)
	{
		return st;
	}
	return add_prop_link(DF_ICON_COPYRIGHT, DF_PROP_COPYRIGHT_URL, df_interned_text(md_details->copyright_url), sr,
	                     out_rows);
}

static dd_status add_tag_rows(const df_item_metadata* md, df_search_result sr, bool bounded, df_array* out_rows)
{
	if (md == NULL || df_interned_text(md->tags).len == 0)
	{
		return DD_OK;
	}
	df_tag_set tags;
	df_tag_set_init(&tags);
	if (df_tag_set_parse(&tags, df_interned_text(md->tags)) != DD_OK)
	{
		df_tag_set_free(&tags);
		return DD_NO_MEMORY;
	}
	enum
	{
		MAX_TAGS = 6
	};
	const size_t total = df_tag_set_size(&tags);
	const size_t limit = bounded && total > MAX_TAGS ? MAX_TAGS : total;
	dd_status st = DD_OK;
	for (size_t i = 0; i < limit; ++i)
	{
		const dd_string t = df_tag_set_at(&tags, i);
		df_search link;
		df_search_init(&link);
		(void)df_search_add_prop_text(&link, DF_PROP_TAG, t);
		const bool match = sr.type == DF_SEARCH_RESULT_MATCH_PROP && sr.key == DF_PROP_TAG && df_text_ieq(sr.text, t);
		st = push_row(out_rows, DF_ICON_TAG, DF_CMD_TOOL_TAG, df_tt(DF_T_TAGS_TITLE), t, &link, match);
		if (st != DD_OK)
		{
			break;
		}
	}
	if (st == DD_OK && bounded && total > MAX_TAGS)
	{
		char buf[32];
		const int n = snprintf(buf, sizeof buf, "+%zu", total - MAX_TAGS);
		const dd_string more = n > 0 ? dd_string_make((const uint8_t*)buf, (size_t)n) : df_cs("");
		st = push_row(out_rows, DF_ICON_TAG, DF_CMD_TOOL_TAG, df_tt(DF_T_TAGS_TITLE), more, NULL, false);
	}
	df_tag_set_free(&tags);
	return st;
}

dd_status df_view_state_populate_single_media_controls(df_view_state* self, const struct df_display_state* d,
                                                       bool compact, df_array* out_rows)
{
	if (self == NULL || d == NULL || out_rows == NULL || d->item1_key == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const df_item* item = df_listing_find(&self->listing, d->item1_key);
	if (item == NULL)
	{
		return DD_NOT_FOUND;
	}

	const df_file_type_ref ft = item->ft;
	const df_item_metadata* md = df_item_metadata_of(item);
	const df_item_details* md_details = df_item_details_of(md);
	const df_av_media_info* info = &d->player_media_info;
	const df_search_result sr = search_item_match(self, item);
	dd_status st = DD_OK;

	/* 1. Identity */
	const dd_string stem = df_path_stem(item->name);
	const dd_string title_text = (md != NULL && df_interned_text(md->title).len > 0) ? df_interned_text(md->title)
	                                                                                 : stem;
	st = push_row(out_rows, ft->icon, DF_CMD_NONE, df_tt(DF_T_SORT_BY_NAME), title_text, NULL, false);
	if (st != DD_OK)
	{
		return st;
	}

	/* 2. Viewing controls; Play and Playback options stand on the transport */
	st = push_row(out_rows, DF_ICON_NONE, DF_CMD_SLIDESHOW, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}
	st = push_row(out_rows, DF_ICON_PIN, DF_CMD_PIN_ITEM, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}
	if (md != NULL && md->orientation != DD_ORIENTATION_TOP_LEFT && md->orientation != DD_ORIENTATION_NONE)
	{
		st = push_row(out_rows, DF_ICON_ORIENTATION, DF_CMD_OPTION_SHOW_ROTATED, df_cs(""), df_cs(""), NULL, false);
		if (st != DD_OK)
		{
			return st;
		}
	}
	st = push_row(out_rows, DF_ICON_NONE, DF_CMD_OPTION_SCALE_UP, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}
	st = push_row(out_rows, DF_ICON_NONE, DF_CMD_VIEW_FULLSCREEN, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}

	/* 3. Item actions */
	st = push_row(out_rows, DF_ICON_NONE, DF_CMD_TOOL_ROTATE_ANTICLOCKWISE, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}
	st = push_row(out_rows, DF_ICON_NONE, DF_CMD_TOOL_ROTATE_CLOCKWISE, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}
	st = push_row(out_rows, DF_ICON_NONE, DF_CMD_TOOL_EDIT, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}
	st = push_row(out_rows, DF_ICON_NONE, DF_CMD_MENU_OPEN, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}
	st = push_row(out_rows, DF_ICON_NONE, DF_CMD_MENU_TOOLS_TOOLBAR, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}

	/* 4. File facts */
	if (compact)
	{
		const size_t time_first = out_rows->count;
		st = add_selected_day(&self->search, item, out_rows);
		if (st != DD_OK)
		{
			return st;
		}
		st = add_on_this_day_row(self, item, out_rows);
		if (st != DD_OK)
		{
			return st;
		}
		group_rows(out_rows, time_first);
	}
	else
	{
		if (!is_shown_folder(&self->search, item->folder->path))
		{
			st = push_row(out_rows, DF_ICON_FOLDER, DF_CMD_BROWSE_OPEN_CONTAININGFOLDER, df_tt(DF_T_FOLDER_TITLE),
			              item->folder->path, NULL, false);
			if (st != DD_OK)
			{
				return st;
			}
		}
		const size_t file_first = out_rows->count;
		st = push_row(out_rows, DF_ICON_DOCUMENT, DF_CMD_BROWSE_OPEN_IN_FILE_BROWSER, df_tt(DF_T_SORT_BY_NAME),
		              item->name, NULL, search_result_is_match(sr, DF_PROP_FILE_NAME));
		if (st != DD_OK)
		{
			return st;
		}
		st = add_selected_day(&self->search, item, out_rows);
		if (st != DD_OK)
		{
			return st;
		}
		st = add_on_this_day_row(self, item, out_rows);
		if (st != DD_OK)
		{
			return st;
		}
		char size_buf[DF_SHORT_TEXT_CAP];
		const dd_string size_text = format_size_text(item->size, dd_slice_of(size_buf, sizeof size_buf));
		st = push_row(out_rows, DF_ICON_DOCUMENT, DF_CMD_NONE, df_tt(DF_T_SIZE_TITLE), size_text, NULL,
		              search_result_is_match(sr, DF_PROP_FILE_SIZE));
		if (st != DD_OK)
		{
			return st;
		}
		group_rows(out_rows, file_first);
	}

	/* 5. Media facts */
	if (md != NULL)
	{
		const bool overlay_is_presentation = !compact || df_file_type_has_trait(ft, DF_FILE_TRAIT_MUSIC_METADATA);
		const size_t picture_first = out_rows->count;
		st = add_dims_rows(md->width, md->height, ft, false, df_tt(DF_T_PIXELS_TITLE), out_rows);
		if (st != DD_OK)
		{
			return st;
		}
		if (compact)
		{
			group_rows(out_rows, picture_first);
		}
		else
		{
			const dd_string vcodec = info->video_codec.len > 0 ? info->video_codec
			                                                   : df_interned_text(md_details->video_codec);
			const dd_string pfmt = info->pixel_format.len > 0 ? info->pixel_format
			                                                  : df_interned_text(md_details->pixel_format);
			char br_buf[DF_SHORT_TEXT_CAP];
			const dd_string br = info->bitrate > 0
			                         ? df_format_bit_rate(info->bitrate, dd_slice_of(br_buf, sizeof br_buf))
			                         : df_interned_text(md_details->bitrate);
			st = add_prop_link(ft->icon, DF_PROP_VIDEO_CODEC, vcodec, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			st = add_prop_link(ft->icon, DF_PROP_PIXEL_FORMAT, pfmt, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			st = add_prop_link(ft->icon, DF_PROP_BITRATE, br, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			st = add_coding_rows(md, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			group_rows(out_rows, picture_first);

			const size_t sound_first = out_rows->count;
			const uint32_t sr_hz = info->audio_sample_rate != 0 ? (uint32_t)info->audio_sample_rate
			                                                    : md_details->audio_sample_rate;
			const df_audio_sample_t s_type = info->audio_sample_type != DF_AUDIO_SAMPLE_NONE
			                                     ? info->audio_sample_type
			                                     : (df_audio_sample_t)md_details->audio_sample_type;
			const int32_t ch = info->audio_channels != 0 ? info->audio_channels : md_details->audio_channels;
			const dd_string acodec = info->audio_codec.len > 0 ? info->audio_codec
			                                                   : df_interned_text(md_details->audio_codec);
			if (sr_hz != 0)
			{
				char sbuf[DF_SHORT_TEXT_CAP];
				const dd_string sstr = df_format_audio_sample_rate(sr_hz, dd_slice_of(sbuf, sizeof sbuf));
				df_search link;
				df_search_init(&link);
				(void)df_search_add_prop_int(&link, DF_PROP_AUDIO_SAMPLE_RATE, (int32_t)sr_hz);
				st = push_row(out_rows, DF_ICON_AUDIO, DF_CMD_NONE,
				              df_prop_key_text(df_prop_key_of(DF_PROP_AUDIO_SAMPLE_RATE)), sstr, &link,
				              search_result_is_match(sr, DF_PROP_AUDIO_SAMPLE_RATE));
				if (st != DD_OK)
				{
					return st;
				}
			}
			if (s_type != DF_AUDIO_SAMPLE_NONE)
			{
				const dd_string tstr = df_format_audio_sample_type(s_type);
				df_search link;
				df_search_init(&link);
				(void)df_search_add_prop_int(&link, DF_PROP_AUDIO_SAMPLE_TYPE, (int32_t)s_type);
				st = push_row(out_rows, DF_ICON_AUDIO, DF_CMD_NONE,
				              df_prop_key_text(df_prop_key_of(DF_PROP_AUDIO_SAMPLE_TYPE)), tstr, &link,
				              search_result_is_match(sr, DF_PROP_AUDIO_SAMPLE_TYPE));
				if (st != DD_OK)
				{
					return st;
				}
			}
			if (ch != 0)
			{
				char cbuf[DF_SHORT_TEXT_CAP];
				const dd_string cstr = df_format_audio_channels(ch, dd_slice_of(cbuf, sizeof cbuf));
				df_search link;
				df_search_init(&link);
				(void)df_search_add_prop_int(&link, DF_PROP_AUDIO_CHANNELS, ch);
				st = push_row(out_rows, DF_ICON_AUDIO, DF_CMD_NONE,
				              df_prop_key_text(df_prop_key_of(DF_PROP_AUDIO_CHANNELS)), cstr, &link,
				              search_result_is_match(sr, DF_PROP_AUDIO_CHANNELS));
				if (st != DD_OK)
				{
					return st;
				}
			}
			st = add_prop_link(DF_ICON_AUDIO, DF_PROP_AUDIO_CODEC, acodec, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			group_rows(out_rows, sound_first);
			const size_t camera_first = out_rows->count;
			st = add_camera_rows(md, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			group_rows(out_rows, camera_first);
		}

		if (overlay_is_presentation)
		{
			const size_t album_first = out_rows->count;
			st = add_album_rows(md, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			group_rows(out_rows, album_first);
			const size_t artist_first = out_rows->count;
			st = add_artist_rows(md, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			group_rows(out_rows, artist_first);
			const size_t retro_first = out_rows->count;
			st = add_retro_rows(md, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			group_rows(out_rows, retro_first);
		}

		if (compact)
		{
			const size_t people_first = out_rows->count;
			st = add_people_rows(md, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			group_rows(out_rows, people_first);
			const size_t place_first = out_rows->count;
			st = add_location_rows(self, md, sr, false, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			group_rows(out_rows, place_first);
		}
		else
		{
			const size_t copyright_first = out_rows->count;
			st = add_copyright_rows(md, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			group_rows(out_rows, copyright_first);
		}
	}

	/* 6. Who, Where, Tags, Description */
	if (!compact)
	{
		if (md != NULL)
		{
			const size_t people_first = out_rows->count;
			st = add_people_rows(md, sr, out_rows);
			if (st != DD_OK)
			{
				return st;
			}
			group_rows(out_rows, people_first);
		}
		const size_t place_first = out_rows->count;
		st = push_row(out_rows, DF_ICON_LOCATION, DF_CMD_TOOL_LOCATE, df_tt(DF_T_COMMAND_LOCATE), df_cs(""), NULL,
		              false);
		if (st != DD_OK)
		{
			return st;
		}
		st = add_location_rows(self, md, sr, true, out_rows);
		if (st != DD_OK)
		{
			return st;
		}
		group_rows(out_rows, place_first);
		const size_t tags_first = out_rows->count;
		st = add_tag_rows(md, sr, true, out_rows);
		if (st != DD_OK)
		{
			return st;
		}
		group_rows(out_rows, tags_first);
		if (md == NULL || df_interned_text(md->description).len == 0)
		{
			st = push_row(out_rows, DF_ICON_NONE, DF_CMD_TOOL_EDIT_DESCRIPTION, df_tt(DF_T_PROP_NAME_DESCRIPTION),
			              df_cs(""), NULL, false);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}

	return DD_OK;
}

dd_status df_view_state_populate_single_file_controls(df_view_state* self, const df_item* item, df_array* out_rows)
{
	if (self == NULL || item == NULL || out_rows == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	const df_search_result sr = search_item_match(self, item);
	dd_status st = push_row(out_rows, item->ft->icon, DF_CMD_NONE, df_tt(DF_T_SORT_BY_NAME), item->name, NULL, false);
	if (st != DD_OK)
	{
		return st;
	}
	st = push_row(out_rows, DF_ICON_PIN, DF_CMD_PIN_ITEM, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}
	st = push_row(out_rows, DF_ICON_NONE, DF_CMD_MENU_OPEN, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}
	st = push_row(out_rows, DF_ICON_NONE, DF_CMD_MENU_TOOLS_TOOLBAR, df_cs(""), df_cs(""), NULL, false);
	if (st != DD_OK)
	{
		return st;
	}

	if (!is_shown_folder(&self->search, item->folder->path))
	{
		st = push_row(out_rows, DF_ICON_FOLDER, DF_CMD_BROWSE_OPEN_CONTAININGFOLDER, df_tt(DF_T_FOLDER_TITLE),
		              item->folder->path, NULL, false);
		if (st != DD_OK)
		{
			return st;
		}
	}

	const df_item_metadata* md = df_item_metadata_of(item);
	const df_item_details* details = df_item_details_of(md);
	if (md != NULL)
	{
		const size_t retro_first = out_rows->count;
		st = add_prop_link(DF_ICON_RETRO, DF_PROP_TITLE, df_interned_text(md->title), sr, out_rows);
		if (st != DD_OK)
		{
			return st;
		}
		st = add_prop_link(DF_ICON_RETRO, DF_PROP_SYSTEM, df_interned_text(details->system), sr, out_rows);
		if (st != DD_OK)
		{
			return st;
		}
		if (df_interned_text(details->contents).len > 0)
		{
			enum
			{
				MAX_NAMES = 8
			};
			size_t count = 0;
			size_t more = 0;
			size_t start = 0;
			for (size_t i = 0; i <= df_interned_text(details->contents).len; ++i)
			{
				if (i == df_interned_text(details->contents).len || df_interned_text(details->contents).p[i] == '\n')
				{
					const dd_string name = txt_str_trim(
						dd_string_make(df_interned_text(details->contents).p + start, i - start));
					start = i + 1;
					if (name.len == 0)
					{
						continue;
					}
					if (count < MAX_NAMES)
					{
						st = add_prop_link(DF_ICON_RETRO, DF_PROP_CONTENTS, name, sr, out_rows);
						if (st != DD_OK)
						{
							return st;
						}
						++count;
					}
					else
					{
						++more;
					}
				}
			}
			if (more > 0)
			{
				char buf[32];
				const int n = snprintf(buf, sizeof buf, "+%zu", more);
				const dd_string mtext = n > 0 ? dd_string_make((const uint8_t*)buf, (size_t)n) : df_cs("");
				st = push_row(out_rows, DF_ICON_RETRO, DF_CMD_NONE, df_prop_key_text(df_prop_key_of(DF_PROP_CONTENTS)),
				              mtext, NULL, false);
				if (st != DD_OK)
				{
					return st;
				}
			}
		}
		group_rows(out_rows, retro_first);
	}

	const size_t file_first = out_rows->count;
	char size_buf[DF_SHORT_TEXT_CAP];
	const dd_string size_text = format_size_text(item->size, dd_slice_of(size_buf, sizeof size_buf));
	st = push_row(out_rows, DF_ICON_DOCUMENT, DF_CMD_NONE, df_tt(DF_T_SIZE_TITLE), size_text, NULL,
	              search_result_is_match(sr, DF_PROP_FILE_SIZE));
	if (st != DD_OK)
	{
		return st;
	}

	char created_buf[DF_SHORT_TEXT_CAP];
	const dd_string created_text = df_format_date(item->media_created, dd_slice_of(created_buf, sizeof created_buf));
	st = push_row(out_rows, DF_ICON_TIME, DF_CMD_NONE, df_tt(DF_T_PROP_NAME_ORIGINAL), created_text, NULL,
	              sr.type == DF_SEARCH_RESULT_MATCH_DATE);
	if (st != DD_OK)
	{
		return st;
	}

	char mod_buf[DF_SHORT_TEXT_CAP];
	const dd_string mod_text = df_format_date(utc_to_local(item->modified), dd_slice_of(mod_buf, sizeof mod_buf));
	st = push_row(out_rows, DF_ICON_TIME, DF_CMD_NONE, df_tt(DF_T_PROP_NAME_MODIFIED), mod_text, NULL,
	              sr.type == DF_SEARCH_RESULT_MATCH_DATE);
	group_rows(out_rows, file_first);
	return st;
}

static dd_status push_comparison(df_array* rows, dd_string label, dd_string first, dd_string second, bool show_both)
{
	if (first.len == 0 && second.len == 0)
	{
		return DD_OK;
	}
	const dd_status st = push_row(rows, DF_ICON_NONE, DF_CMD_NONE, df_tt_prep(label), first, NULL, false);
	if (st == DD_OK)
	{
		df_selection_row* row = df_array_at(rows, rows->count - 1);
		row->other_value = !show_both && dd_string_eq(first, second) ? df_cs("=") : df_intern(second);
	}
	return st;
}

static dd_string comparison_group_text(const df_array* rows, dd_slice_u8 out)
{
	txt_str_out text = txt_str_out_make(out);
	for (size_t i = 0; i < rows->count; ++i)
	{
		const df_selection_row* row = df_array_at(rows, i);
		if (row->value.len > 0)
		{
			txt_str_join(&text, row->value, df_cs(" / "), false);
		}
	}
	return txt_str_out_text(&text);
}

typedef dd_status (*comparison_group_fn)(const df_item_metadata*, df_search_result, df_array*);

static dd_status comparison_tag_rows(const df_item_metadata* md, df_search_result sr, df_array* rows)
{
	return add_tag_rows(md, sr, false, rows);
}

static dd_status comparison_group(df_array* rows, dd_string label, comparison_group_fn fn,
                                  const df_item_metadata* first, const df_item_metadata* second)
{
	df_array facts;
	df_array_init(&facts, sizeof(df_selection_row));
	const df_search_result match = df_search_result_none();
	uint8_t a[DF_LINE_CAP], b[DF_LINE_CAP];
	dd_status st = fn(first, match, &facts);
	const dd_string left = comparison_group_text(&facts, dd_slice_of(a, sizeof a));
	df_array_clear(&facts);
	if (st == DD_OK)
	{
		st = fn(second, match, &facts);
	}
	if (st == DD_OK)
	{
		st = push_comparison(rows, label, left, comparison_group_text(&facts, dd_slice_of(b, sizeof b)), false);
	}
	df_array_free(&facts);
	return st;
}

dd_status df_view_state_populate_comparison_controls(df_view_state* self, const struct df_display_state* d,
                                                     bool compact, df_array* out_rows)
{
	if (self == NULL || d == NULL || out_rows == NULL || d->item1_key == 0 || d->item2_key == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const df_item* i1 = df_listing_find(&self->listing, d->item1_key);
	const df_item* i2 = df_listing_find(&self->listing, d->item2_key);
	if (i1 == NULL || i2 == NULL)
	{
		return DD_NOT_FOUND;
	}

	const df_item_metadata empty_md = {0};
	const df_item_metadata* md1 = df_item_metadata_of(i1);
	const df_item_details* md1_details = df_item_details_of(md1);
	const df_item_metadata* md2 = df_item_metadata_of(i2);
	const df_item_details* md2_details = df_item_details_of(md2);
	md1 = md1 != NULL ? md1 : &empty_md;
	md2 = md2 != NULL ? md2 : &empty_md;
	const bool folders = !compact && (!is_shown_folder(&self->search, i1->folder->path) ||
	                                  !is_shown_folder(&self->search, i2->folder->path));
	uint8_t size1[64], size2[64], date1[64], date2[64], mod1[64], mod2[64], dims1[64], dims2[64], time1[64], time2[64];
	uint8_t rating1[32], rating2[32];
	uint8_t rate1[32], rate2[32], channels1[32], channels2[32];
	const dd_string pixels1 = md1->width && md1->height ? df_format_dimensions(df_item_metadata_dimensions(md1),
	                                                                           dd_slice_of(dims1, sizeof dims1))
	                                                    : df_string_empty();
	const dd_string pixels2 = md2->width && md2->height ? df_format_dimensions(df_item_metadata_dimensions(md2),
	                                                                           dd_slice_of(dims2, sizeof dims2))
	                                                    : df_string_empty();
	const struct
	{
		df_text_id label;
		dd_string a;
		dd_string b;
		bool both;
	} facts[] = {
		{DF_T_SORT_BY_NAME, i1->name, i2->name, true},
		{DF_T_PROP_NAME_RATING,
	     i1->rating != 0 ? df_format_rating(i1->rating, dd_slice_of(rating1, sizeof rating1)) : df_string_empty(),
	     i2->rating != 0 ? df_format_rating(i2->rating, dd_slice_of(rating2, sizeof rating2)) : df_string_empty(),
	     false},
		{DF_T_PROP_NAME_LABEL,
	     df_interned_text(md1_details->label).len != 0 ? df_format_label(df_interned_text(md1_details->label))
	                                                   : df_string_empty(),
	     df_interned_text(md2_details->label).len != 0 ? df_format_label(df_interned_text(md2_details->label))
	                                                   : df_string_empty(),
	     false},
		{DF_T_FOLDER_TITLE, folders ? i1->folder->path : df_string_empty(),
	     folders ? i2->folder->path : df_string_empty(), false},
		{DF_T_SIZE_TITLE, format_size_text(i1->size, dd_slice_of(size1, sizeof size1)),
	     format_size_text(i2->size, dd_slice_of(size2, sizeof size2)), true},
		{DF_T_PROP_NAME_ORIGINAL, format_item_date_text(i1, dd_slice_of(date1, sizeof date1)),
	     format_item_date_text(i2, dd_slice_of(date2, sizeof date2)), true},
		{DF_T_PROP_NAME_MODIFIED, df_format_date(utc_to_local(i1->modified), dd_slice_of(mod1, sizeof mod1)),
	     df_format_date(utc_to_local(i2->modified), dd_slice_of(mod2, sizeof mod2)), true},
		{DF_T_PIXELS_TITLE, pixels1, pixels2, true},
		{DF_T_PROP_NAME_DURATION,
	     md1->duration ? df_format_duration(md1->duration, dd_slice_of(time1, sizeof time1)) : df_string_empty(),
	     md2->duration ? df_format_duration(md2->duration, dd_slice_of(time2, sizeof time2)) : df_string_empty(), true},
		{DF_T_PROP_NAME_VIDEOCODEC, df_interned_text(md1_details->video_codec),
	     df_interned_text(md2_details->video_codec), false},
		{DF_T_PROP_NAME_AUDIOCODEC, df_interned_text(md1_details->audio_codec),
	     df_interned_text(md2_details->audio_codec), false},
		{DF_T_PROP_NAME_PIXELFORMAT, df_interned_text(md1_details->pixel_format),
	     df_interned_text(md2_details->pixel_format), false},
		{DF_T_PROP_NAME_PLACE, df_interned_text(md1->location_place), df_interned_text(md2->location_place), false},
		{DF_T_PROP_NAME_STATE, df_interned_text(md1->location_state), df_interned_text(md2->location_state), false},
		{DF_T_PROP_NAME_COUNTRY, df_interned_text(md1->location_country), df_interned_text(md2->location_country),
	     false},
		{DF_T_PROP_NAME_DESCRIPTION, df_interned_text(md1->description), df_interned_text(md2->description), false},
		{DF_T_PROP_NAME_COMMENT, df_interned_text(md1_details->comment), df_interned_text(md2_details->comment), false},
		{DF_T_PROP_NAME_SYNOPSIS, df_interned_text(md1_details->synopsis), df_interned_text(md2_details->synopsis),
	     false},
	};
	dd_status st = DD_OK;
	for (size_t i = 0; i < sizeof facts / sizeof facts[0] && st == DD_OK; ++i)
	{
		st = push_comparison(out_rows, df_tt(facts[i].label), facts[i].a, facts[i].b, facts[i].both);
	}
	const struct
	{
		df_prop_id prop;
		dd_string a;
		dd_string b;
	} audio[] = {
		{DF_PROP_AUDIO_SAMPLE_RATE,
	     md1_details->audio_sample_rate
	         ? df_format_audio_sample_rate(md1_details->audio_sample_rate, dd_slice_of(rate1, sizeof rate1))
	         : df_string_empty(),
	     md2_details->audio_sample_rate
	         ? df_format_audio_sample_rate(md2_details->audio_sample_rate, dd_slice_of(rate2, sizeof rate2))
	         : df_string_empty()},
		{DF_PROP_AUDIO_CHANNELS,
	     md1_details->audio_channels
	         ? df_format_audio_channels(md1_details->audio_channels, dd_slice_of(channels1, sizeof channels1))
	         : df_string_empty(),
	     md2_details->audio_channels
	         ? df_format_audio_channels(md2_details->audio_channels, dd_slice_of(channels2, sizeof channels2))
	         : df_string_empty()},
		{DF_PROP_AUDIO_SAMPLE_TYPE, df_format_audio_sample_type((df_audio_sample_t)md1_details->audio_sample_type),
	     df_format_audio_sample_type((df_audio_sample_t)md2_details->audio_sample_type)},
	};
	for (size_t i = 0; i < sizeof audio / sizeof audio[0] && st == DD_OK; ++i)
	{
		st = push_comparison(out_rows, df_prop_key_text(df_prop_key_of(audio[i].prop)), audio[i].a, audio[i].b, false);
	}
	const struct
	{
		df_text_id label;
		comparison_group_fn fn;
	} groups[] = {
		{DF_T_PROP_NAME_CAMERA, add_camera_rows},   {DF_T_PROP_NAME_ALBUM, add_album_rows},
		{DF_T_PROP_NAME_ARTIST, add_artist_rows},   {DF_T_RETRO_TITLE, add_retro_rows},
		{DF_T_COPYRIGHT_TITLE, add_copyright_rows}, {DF_T_TAGS_TITLE, comparison_tag_rows},
	};
	for (size_t i = 0; i < sizeof groups / sizeof groups[0] && st == DD_OK; ++i)
	{
		st = comparison_group(out_rows, df_tt(groups[i].label), groups[i].fn, md1, md2);
	}
	return st;
}

dd_status df_view_state_populate_multi_selection_controls(df_view_state* self, const df_item_set* selected,
                                                          bool compact, df_array* out_rows)
{
	if (self == NULL || selected == NULL || out_rows == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	int64_t folder_count = 0;
	int64_t item_count = 0;
	const df_item* first_folder = NULL;
	const df_item* first_item = NULL;

	for (size_t i = 0; i < df_item_set_count(selected); ++i)
	{
		const df_item* it = df_item_set_at(selected, i);
		if (df_item_is_folder(it))
		{
			++folder_count;
			if (first_folder == NULL)
			{
				first_folder = it;
			}
		}
		else
		{
			++item_count;
			if (first_item == NULL)
			{
				first_item = it;
			}
		}
	}

	dd_status st = DD_OK;
	const df_icon group_icon = item_count > 0 ? DF_ICON_SET : DF_ICON_FOLDER;
	if (compact && df_item_set_count(selected) != 0)
	{
		char buf[DF_LINE_CAP];
		const dd_string heading = df_format_plural(DF_P_ITEMS_SELECTED_FMT, (int64_t)df_item_set_count(selected), 0,
		                                           dd_slice_of(buf, sizeof buf));
		st = push_row(out_rows, group_icon, DF_CMD_NONE, df_cs(""), heading, NULL, false);
		if (st != DD_OK)
		{
			return st;
		}
	}

	if (folder_count > 0)
	{
		char buf[DF_LINE_CAP];
		dd_string title = df_cs("");
		if (folder_count == 1 && first_folder != NULL)
		{
			title = df_format1(df_tt(DF_T_TITLE_FOLDER), first_folder->name, dd_slice_of(buf, sizeof buf));
		}
		else
		{
			title = df_format_plural(DF_P_TITLE_FOLDER_COUNT_FMT, folder_count, 0, dd_slice_of(buf, sizeof buf));
		}
		st = push_row(out_rows, DF_ICON_FOLDER, DF_CMD_NONE, df_tt(DF_T_FOLDER_TITLE), title, NULL, false);
		if (st != DD_OK)
		{
			return st;
		}
	}

	if (item_count > 0)
	{
		char buf[DF_LINE_CAP];
		dd_string title = df_cs("");
		if (item_count == 1 && first_item != NULL)
		{
			const int n = snprintf(buf, sizeof buf, "%.*s:%.*s", (int)first_item->ft->group->name.len,
			                       (const char*)first_item->ft->group->name.p, (int)first_item->name.len,
			                       (const char*)first_item->name.p);
			title = n > 0 ? dd_string_make((const uint8_t*)buf, (size_t)n) : first_item->name;
		}
		else
		{
			title = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, item_count, 0, dd_slice_of(buf, sizeof buf));
		}
		st = push_row(out_rows, DF_ICON_SET, DF_CMD_NONE, df_tt(DF_T_GROUP_TITLE_ITEMS), title, NULL, false);
		if (st != DD_OK)
		{
			return st;
		}
	}

	/* Distinct folders not shown, up to 3 + remainder */
	dd_string folders[4];
	size_t folder_list_count = 0;
	size_t extra_folders = 0;
	for (size_t i = 0; i < df_item_set_count(selected); ++i)
	{
		const df_item* it = df_item_set_at(selected, i);
		const dd_string folder = df_item_is_folder(it) ? sys_path_folder(it->folder->path) : it->folder->path;
		if (folder.len == 0 || is_shown_folder(&self->search, folder))
		{
			continue;
		}
		bool dup = false;
		for (size_t j = 0; j < folder_list_count; ++j)
		{
			if (df_text_ieq(folders[j], folder))
			{
				dup = true;
				break;
			}
		}
		if (dup)
		{
			continue;
		}
		if (folder_list_count < 3)
		{
			folders[folder_list_count++] = folder;
		}
		else
		{
			++extra_folders;
		}
	}

	const size_t folders_first = out_rows->count;
	for (size_t i = 0; i < folder_list_count; ++i)
	{
		df_search link;
		df_search_init(&link);
		const df_item_selector sel = df_item_selector_make(folders[i], false, df_cs(""));
		(void)df_search_add_selector(&link, &sel);
		st = push_row(out_rows, DF_ICON_FOLDER, DF_CMD_NONE, df_tt(DF_T_FOLDER_TITLE), folders[i], &link, false);
		if (st != DD_OK)
		{
			return st;
		}
	}
	if (extra_folders > 0)
	{
		char buf[32];
		const int n = snprintf(buf, sizeof buf, "+%zu", extra_folders);
		const dd_string more = n > 0 ? dd_string_make((const uint8_t*)buf, (size_t)n) : df_cs("");
		st = push_row(out_rows, DF_ICON_FOLDER, DF_CMD_NONE, df_tt(DF_T_FOLDER_TITLE), more, NULL, false);
		if (st != DD_OK)
		{
			return st;
		}
	}
	group_rows(out_rows, folders_first);

	static const df_command multi_cmds[6] = {
		DF_CMD_TOOL_ROTATE_ANTICLOCKWISE,
		DF_CMD_TOOL_ROTATE_CLOCKWISE,
		DF_CMD_TOOL_EDIT,
		DF_CMD_TOOL_TAG,
		DF_CMD_MENU_OPEN,
		DF_CMD_MENU_TOOLS_TOOLBAR,
	};
	for (size_t i = 0; i < 6; ++i)
	{
		st = push_row(out_rows, DF_ICON_NONE, multi_cmds[i], df_cs(""), df_cs(""), NULL, false);
		if (st != DD_OK)
		{
			return st;
		}
	}

	if (self->pin_item_key != 0)
	{
		const df_item* pin = df_listing_find(&self->listing, self->pin_item_key);
		if (pin != NULL)
		{
			st = push_row(out_rows, DF_ICON_PIN, DF_CMD_PIN_ITEM, df_cs(""), pin->name, NULL, false);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}

	return DD_OK;
}

dd_status df_view_state_create_selection_controls(df_view_state* self, bool compact, df_array* out_rows)
{
	if (self == NULL || out_rows == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	df_array_clear(out_rows);
	const df_display_state* d = self->display;
	if (d == NULL)
	{
		return DD_OK;
	}
	if (df_display_state_is_one(d))
	{
		const df_item* item1 = d->item1_key != 0 ? df_listing_find(&self->listing, d->item1_key) : NULL;
		if (item1 == NULL)
		{
			return DD_OK;
		}
		if (df_file_type_is_media(item1->ft))
		{
			return df_view_state_populate_single_media_controls(self, d, compact, out_rows);
		}
		return df_view_state_populate_single_file_controls(self, item1, out_rows);
	}
	if (df_display_state_is_comparison(d))
	{
		return df_view_state_populate_comparison_controls(self, d, compact, out_rows);
	}
	if (!df_item_set_is_empty(&self->selected))
	{
		return df_view_state_populate_multi_selection_controls(self, &self->selected, compact, out_rows);
	}
	return DD_OK;
}

dd_string df_view_state_create_selection_description(const df_view_state* self, dd_slice_u8 out_title,
                                                     dd_slice_u8 out_text)
{
	if (self == NULL || self->display == NULL || !df_display_state_is_one(self->display))
	{
		return df_cs("");
	}
	const df_item* item = self->display->item1_key != 0 ? df_listing_find(&self->listing, self->display->item1_key)
	                                                    : NULL;
	const df_item_metadata* md = item != NULL ? df_item_metadata_of(item) : NULL;
	if (md == NULL)
	{
		return df_cs("");
	}
	df_text_field fields[8];
	const size_t count = df_descriptive_fields(md, (df_text_field_slice){fields, 8});
	if (count == 0)
	{
		return df_cs("");
	}
	(void)df_text_copy(out_title, fields[0].name);
	return df_text_copy(out_text, fields[0].text);
}

/* ---- Derived location, day counts, on-this-day, visits ------------------------------------------------------- */

/* Each answer asked for is marked while it is worked out, so a paint asks for it once. The mark goes when the
   answer comes back - or at once when the work never started, so the next paint asks again. */
static void forget_resolving_place(df_view_state* s, df_gps coord)
{
	for (size_t i = 0; i < s->resolving_places.count; ++i)
	{
		const df_gps* g = (const df_gps*)df_array_at(&s->resolving_places, i);
		if (df_gps_equal(*g, coord))
		{
			df_array_remove(&s->resolving_places, i);
			return;
		}
	}
}

static void forget_counting_key(df_array* counting, uint32_t key)
{
	for (size_t i = 0; i < counting->count; ++i)
	{
		if (*(const uint32_t*)df_array_at(counting, i) == key)
		{
			df_array_remove(counting, i);
			return;
		}
	}
}

typedef struct df_derive_loc_msg
{
	df_view_state* state;
	df_gps coord;
	uint32_t generation;
	df_located_place resolved;
} df_derive_loc_msg;

static void derive_loc_msg_release(void* block)
{
	df_derive_loc_msg* msg = (df_derive_loc_msg*)block;
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_derive_loc_msg));
}

static void derive_loc_ui(void* block)
{
	df_derive_loc_msg* msg = (df_derive_loc_msg*)block;
	df_view_state* s = msg->state;
	if (msg->generation == s->resolved_places_generation)
	{
		forget_resolving_place(s, msg->coord);
		const df_attribution_cell cell = df_attribution_cell_from_gps(msg->coord);
		bool updated = false;
		for (size_t i = 0; i < s->resolved_places.count; ++i)
		{
			df_resolved_place_entry* e = (df_resolved_place_entry*)df_array_at(&s->resolved_places, i);
			if (df_attribution_cell_cmp(e->cell, cell) == 0)
			{
				e->place = msg->resolved;
				updated = true;
				break;
			}
		}
		if (!updated)
		{
			df_resolved_place_entry* e = (df_resolved_place_entry*)df_array_push(&s->resolved_places);
			if (e != NULL)
			{
				e->cell = cell;
				e->place = msg->resolved;
			}
		}
		df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_TOOLTIP);
	}
	derive_loc_msg_release(msg);
}

static void derive_loc_worker(void* block)
{
	df_derive_loc_msg* msg = (df_derive_loc_msg*)block;
	df_location_cache* locs = msg->state->item_index != NULL ? msg->state->item_index->locations : NULL;
	if (locs != NULL)
	{
		msg->resolved = df_location_cache_find_attributed(locs, msg->coord.latitude, msg->coord.longitude, NULL);
	}
	/* Refused, the place is released: the UI cannot take it. */
	(void)df_ui_post_owned(derive_loc_ui, msg, derive_loc_msg_release);
}

const df_located_place* df_view_state_derived_location(df_view_state* self, df_gps coord)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || !df_gps_is_valid(coord))
	{
		return NULL;
	}
	const df_attribution_cell cell = df_attribution_cell_from_gps(coord);
	for (size_t i = 0; i < self->resolved_places.count; ++i)
	{
		const df_resolved_place_entry* e = (const df_resolved_place_entry*)df_array_at(&self->resolved_places, i);
		if (df_attribution_cell_cmp(e->cell, cell) == 0)
		{
			return &e->place;
		}
	}

	for (size_t i = 0; i < self->resolving_places.count; ++i)
	{
		const df_gps* g = (const df_gps*)df_array_at(&self->resolving_places, i);
		if (df_gps_equal(*g, coord))
		{
			return NULL;
		}
	}

	df_gps* slot = (df_gps*)df_array_push(&self->resolving_places);
	if (slot != NULL)
	{
		*slot = coord;
		df_derive_loc_msg* msg = (df_derive_loc_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_derive_loc_msg));
		dd_status st = DD_NO_MEMORY;
		if (msg != NULL)
		{
			memset(msg, 0, sizeof *msg);
			msg->state = self;
			msg->coord = coord;
			msg->generation = self->resolved_places_generation;
			/* Refused, the lookup is released before the post returns. */
			st = df_async_post_owned(DF_QUEUE_LOCATION, derive_loc_worker, msg, derive_loc_msg_release);
		}
		if (st != DD_OK)
		{
			forget_resolving_place(self, coord);
		}
	}
	return NULL;
}

typedef struct df_day_count_msg
{
	df_view_state* state;
	uint32_t key;
	txt_day date;
	uint32_t generation;
	uint64_t count;
} df_day_count_msg;

static void day_count_msg_release(void* block)
{
	df_day_count_msg* msg = (df_day_count_msg*)block;
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_day_count_msg));
}

static void day_count_ui(void* block)
{
	df_day_count_msg* msg = (df_day_count_msg*)block;
	df_view_state* s = msg->state;
	if (msg->generation == s->day_counts_generation)
	{
		forget_counting_key(&s->counting_days, msg->key);
		bool updated = false;
		for (size_t i = 0; i < s->day_counts.count; ++i)
		{
			df_day_count_entry* e = (df_day_count_entry*)df_array_at(&s->day_counts, i);
			if (e->day_key == msg->key)
			{
				e->count = msg->count;
				updated = true;
				break;
			}
		}
		if (!updated)
		{
			df_day_count_entry* e = (df_day_count_entry*)df_array_push(&s->day_counts);
			if (e != NULL)
			{
				e->day_key = msg->key;
				e->count = msg->count;
			}
		}
		df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP);
	}
	day_count_msg_release(msg);
}

static void day_count_worker(void* block)
{
	df_day_count_msg* msg = (df_day_count_msg*)block;
	df_search search;
	df_search_init(&search);
	(void)df_search_add_day(&search, msg->date.day, msg->date.month, msg->date.year, DF_DATE_PARTS_ANY);
	const df_file_group_histogram matches = df_index_state_count_matches(msg->state->item_index, &search, NULL, 0,
	                                                                     DF_SEARCH_EXECUTION_AUTOMATIC);
	msg->count = df_file_group_histogram_total_items(&matches).count;
	/* Refused, the count is released: the UI cannot take it. */
	(void)df_ui_post_owned(day_count_ui, msg, day_count_msg_release);
}

const uint64_t* df_view_state_day_item_count(df_view_state* self, int64_t d)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || !df_date_is_valid(d))
	{
		return NULL;
	}
	const txt_day st = txt_date_to_day((txt_date){(uint64_t)d});
	const uint32_t key = ((uint32_t)st.year << 9) | ((uint32_t)st.month << 5) | (uint32_t)st.day;
	for (size_t i = 0; i < self->day_counts.count; ++i)
	{
		const df_day_count_entry* e = (const df_day_count_entry*)df_array_at(&self->day_counts, i);
		if (e->day_key == key)
		{
			return &e->count;
		}
	}

	for (size_t i = 0; i < self->counting_days.count; ++i)
	{
		if (*(const uint32_t*)df_array_at(&self->counting_days, i) == key)
		{
			return NULL;
		}
	}

	uint32_t* slot = (uint32_t*)df_array_push(&self->counting_days);
	if (slot != NULL)
	{
		*slot = key;
		df_day_count_msg* msg = (df_day_count_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_day_count_msg));
		dd_status posted = DD_NO_MEMORY;
		if (msg != NULL)
		{
			memset(msg, 0, sizeof *msg);
			msg->state = self;
			msg->key = key;
			msg->date = st;
			msg->generation = self->day_counts_generation;
			/* Refused, the count is released before the post returns. */
			posted = df_async_post_owned(DF_QUEUE_QUERY, day_count_worker, msg, day_count_msg_release);
		}
		if (posted != DD_OK)
		{
			forget_counting_key(&self->counting_days, key);
		}
	}
	return NULL;
}

void df_view_state_invalidate_day_counts(df_view_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL)
	{
		return;
	}
	df_array_clear(&self->day_counts);
	df_array_clear(&self->counting_days);
	++self->day_counts_generation;

	for (size_t i = 0; i < self->on_this_day.count; ++i)
	{
		df_on_this_day_answer* ans = (df_on_this_day_answer*)df_array_at(&self->on_this_day, i);
		ans->stale = true;
	}
	++self->on_this_day_index_generation;
}

typedef struct df_on_this_day_msg
{
	df_view_state* state;
	uint32_t key;
	df_search search;
	uint32_t generation;
	uint32_t index_generation;
	df_array years; /* int32_t */
} df_on_this_day_msg;

static void on_this_day_msg_release(void* block)
{
	df_on_this_day_msg* msg = (df_on_this_day_msg*)block;
	df_array_free(&msg->years);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_on_this_day_msg));
}

static void on_this_day_ui(void* block)
{
	df_on_this_day_msg* msg = (df_on_this_day_msg*)block;
	df_view_state* s = msg->state;
	if (msg->generation == s->on_this_day_generation)
	{
		forget_counting_key(&s->counting_on_this_day, msg->key);
		df_on_this_day_answer* answer = NULL;
		for (size_t i = 0; i < s->on_this_day.count; ++i)
		{
			df_on_this_day_answer* e = (df_on_this_day_answer*)df_array_at(&s->on_this_day, i);
			if (e->key == msg->key)
			{
				answer = e;
				break;
			}
		}
		if (answer == NULL)
		{
			answer = (df_on_this_day_answer*)df_array_push(&s->on_this_day);
			if (answer != NULL)
			{
				memset(answer, 0, sizeof *answer);
				answer->key = msg->key;
				df_array_init(&answer->years, sizeof(int32_t));
			}
		}
		if (answer != NULL)
		{
			const bool changed = answer->years.count != msg->years.count ||
			                     (answer->years.count > 0 &&
			                      memcmp(answer->years.p, msg->years.p, answer->years.count * sizeof(int32_t)) != 0);
			df_array_free(&answer->years);
			answer->years = msg->years;
			df_array_init(&msg->years, sizeof(int32_t));
			answer->stale = (msg->index_generation != s->on_this_day_index_generation);
			if (changed)
			{
				df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS);
			}
		}
	}
	on_this_day_msg_release(msg);
}

static void on_this_day_worker(void* block)
{
	df_on_this_day_msg* msg = (df_on_this_day_msg*)block;
	(void)df_index_state_years_of_matches(msg->state->item_index, &msg->search, NULL, 0, &msg->years);
	/* Refused, the answer is released: the UI cannot take it. */
	(void)df_ui_post_owned(on_this_day_ui, msg, on_this_day_msg_release);
}

const df_array* df_view_state_on_this_day_years(df_view_state* self, int32_t month, int32_t day)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || month < 1 || month > 12 || day < 1 || day > 31)
	{
		return NULL;
	}
	const uint32_t key = (uint32_t)(month * 32 + day);
	const df_on_this_day_answer* known = NULL;
	for (size_t i = 0; i < self->on_this_day.count; ++i)
	{
		const df_on_this_day_answer* e = (const df_on_this_day_answer*)df_array_at(&self->on_this_day, i);
		if (e->key == key)
		{
			known = e;
			break;
		}
	}
	const bool needs_count = known == NULL || known->stale;
	bool already_counting = false;
	for (size_t i = 0; i < self->counting_on_this_day.count; ++i)
	{
		if (*(const uint32_t*)df_array_at(&self->counting_on_this_day, i) == key)
		{
			already_counting = true;
			break;
		}
	}

	if (needs_count && !already_counting)
	{
		uint32_t* slot = (uint32_t*)df_array_push(&self->counting_on_this_day);
		if (slot != NULL)
		{
			*slot = key;
			df_on_this_day_msg* msg = (df_on_this_day_msg*)df_alloc()->alloc(df_alloc()->ctx,
			                                                                 sizeof(df_on_this_day_msg));
			dd_status posted = DD_NO_MEMORY;
			if (msg != NULL)
			{
				memset(msg, 0, sizeof *msg);
				msg->state = self;
				msg->key = key;
				df_search_init(&msg->search);
				const df_on_this_day_exclusions* ex = df_current_on_this_day_exclusions();
				(void)df_on_this_day_search(month, day, ex, &msg->search);
				if (ex != NULL)
				{
					df_shared_release(&ex->shared);
				}
				msg->generation = self->on_this_day_generation;
				msg->index_generation = self->on_this_day_index_generation;
				df_array_init(&msg->years, sizeof(int32_t));
				/* Refused, the answer is released before the post returns. */
				posted = df_async_post_owned(DF_QUEUE_QUERY, on_this_day_worker, msg, on_this_day_msg_release);
			}
			if (posted != DD_OK)
			{
				forget_counting_key(&self->counting_on_this_day, key);
			}
		}
	}

	return known != NULL ? &known->years : NULL;
}

void df_view_state_forget_on_this_day(df_view_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL)
	{
		return;
	}
	for (size_t i = 0; i < self->on_this_day.count; ++i)
	{
		df_on_this_day_answer* e = (df_on_this_day_answer*)df_array_at(&self->on_this_day, i);
		df_array_free(&e->years);
	}
	df_array_clear(&self->on_this_day);
	df_array_clear(&self->counting_on_this_day);
	++self->on_this_day_generation;
}

typedef struct df_visits_work
{
	df_shared shared;
	df_view_state* state;
	df_location_cache* locations;
	df_visit_request req;
	df_cancel cancel;
	const df_visit_timeline* timeline;
} df_visits_work;

static void visits_release(df_shared* shared)
{
	df_visits_work* work = (df_visits_work*)shared;
	df_visit_timeline_release(work->timeline);
	df_visit_request_free(&work->req);
}

static void visits_cancel_pending(df_view_state* s)
{
	df_visits_work* work = s->visits_pending;
	if (work != NULL)
	{
		s->visits_pending = NULL;
		work->state = NULL;
		(void)df_cancel_begin(&work->cancel);
		df_shared_release(&work->shared);
	}
}

void df_view_state_clear_visits(df_view_state* self)
{
	visits_cancel_pending(self);
	df_visit_timeline_release(self->visits);
	self->visits = NULL;
}

/* A derivation that never starts leaves no timeline rather than the last listing's, whose places are not this one's. */
static void visits_not_started(df_view_state* self, dd_string why)
{
	df_view_state_clear_visits(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE);
	if (!df_app_is_closing())
	{
		df_log(df_cs("visits"), why);
	}
}

static void visits_ui(dd_view_u8 payload)
{
	df_visits_work* work = NULL;
	memcpy(&work, payload.p, sizeof work);
	df_view_state* s = work->state;
	if (s != NULL)
	{
		if (work->timeline != NULL)
		{
			df_visit_timeline_release(s->visits);
			s->visits = work->timeline;
			work->timeline = NULL;
			df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE);
		}
		visits_cancel_pending(s);
	}
	df_shared_release(&work->shared);
}

static void discard_visits(void* ctx, dd_view_u8 payload);

static void visits_worker(dd_view_u8 payload)
{
	df_visits_work* work = NULL;
	memcpy(&work, payload.p, sizeof work);
	if (!df_cancelled(&work->cancel, work->req.cancel_gen))
	{
		work->timeline = df_compute_visits(&work->req, work->locations);
		if (df_ui_post_with_discard(visits_ui, payload, discard_visits) == DD_OK)
		{
			return;
		}
	}
	if (work->timeline != NULL)
	{
		df_visit_timeline_release(work->timeline);
		work->timeline = NULL;
	}
	df_shared_release(&work->shared);
}

static void discard_visits(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	df_visits_work* work;
	memcpy(&work, payload.p, sizeof work);
	df_shared_release(&work->shared);
}

void df_view_state_refresh_visits(df_view_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL)
	{
		return;
	}
	visits_cancel_pending(self);

	df_visits_work* work = (df_visits_work*)df_shared_alloc_in(df_alloc_process(), sizeof *work, DF_SHARED_VISITS_WORK,
	                                                           visits_release);
	if (work == NULL)
	{
		visits_not_started(self, df_cs("Could not allocate visit derivation"));
		return;
	}
	work->state = self;
	work->locations = self->item_index != NULL ? self->item_index->locations : NULL;
	df_visit_request_init(&work->req, &work->cancel, df_cancel_begin(&work->cancel));
	work->req.samples.alloc = df_alloc_process();

	for (size_t i = 0; i < self->search_items.items.count; ++i)
	{
		const df_item* item = df_item_set_at(&self->search_items, i);
		if (df_item_is_folder(item))
		{
			continue;
		}
		const df_item_metadata* md = df_item_metadata_of(item);
		df_visit_sample* s = (df_visit_sample*)df_array_push(&work->req.samples);
		if (s == NULL)
		{
			df_shared_release(&work->shared);
			visits_not_started(self, df_cs("Could not allocate visit samples"));
			return;
		}
		memset(s, 0, sizeof *s);
		if (df_date_is_valid(item->media_created))
		{
			s->days = txt_date_to_days((txt_date){(uint64_t)item->media_created});
		}
		if (md != NULL)
		{
			s->coordinate = md->coordinate;
			s->place = df_interned_text(md->location_place);
			s->state = df_interned_text(md->location_state);
			s->country = df_interned_text(md->location_country);
		}
	}

	self->visits_pending = work;
	(void)df_shared_retain(&work->shared);
	if (df_async_post_with_discard(DF_QUEUE_LOCATION, visits_worker, DF_PAYLOAD(work), discard_visits) != DD_OK)
	{
		visits_not_started(self, df_cs("Could not queue visit derivation"));
		df_shared_release(&work->shared);
	}
}

/* ---- Status, predicates, escape, parent search --------------------------------------------------------------- */

uint64_t df_view_state_count_total(const df_view_state* self, df_file_group_ref fg)
{
	if (self == NULL || fg == NULL || fg->id < 0 || fg->id >= DF_FILE_GROUP_MAX_COUNT)
	{
		return 0;
	}
	return self->summary_total.counts[fg->id].count;
}

df_item* df_view_state_command_item(const df_view_state* self)
{
	if (self == NULL)
	{
		return NULL;
	}
	if (self->display != NULL && df_display_state_is_one(self->display) && self->display->item1_key != 0)
	{
		return df_listing_find(&self->listing, self->display->item1_key);
	}
	return self->focus_key != 0 ? df_listing_find(&self->listing, self->focus_key) : NULL;
}

df_selection_status_result df_view_state_selection_status(const df_view_state* self)
{
	df_selection_status_result result;
	memset(&result, 0, sizeof result);
	if (self == NULL)
	{
		return result;
	}

	const df_display_state* d = self->display;
	if (d != NULL)
	{
		result.is_playing = df_display_state_is_playing(d);
		result.is_playing_media = df_display_state_is_playing_media(d);
		result.is_slideshow = df_display_state_is_slideshow(d);
		result.can_play_media = df_display_state_can_play_media(d);
		result.can_zoom = d->can_zoom;

		if (df_display_state_is_one(d) && df_item_set_count(&self->selected) == 1 && d->item1_key != 0)
		{
			const df_item* item = df_listing_find(&self->listing, d->item1_key);
			if (item != NULL)
			{
				result.has_single_media_selection = df_file_type_is_media(item->ft);
				result.showing_image = df_file_type_has_trait(item->ft, DF_FILE_TRAIT_BITMAP) ||
				                       df_display_state_player_has_video(d);
			}
		}
	}

	result.has_single_folder_selection = df_item_set_count(&self->selected) == 1 &&
	                                     df_item_set_has_folders(&self->selected);
	return result;
}

bool df_view_state_can_edit_media(const df_view_state* self)
{
	if (self == NULL || self->display == NULL || !df_display_state_is_one(self->display) ||
	    df_item_set_count(&self->selected) != 1 || self->display->item1_key == 0)
	{
		return false;
	}
	return df_can_edit_in_edit_view(df_listing_find(&self->listing, self->display->item1_key));
}

bool df_can_edit_in_edit_view(const df_item* item)
{
	if (item == NULL || df_item_is_folder(item))
	{
		return false;
	}
	if (df_file_type_can_edit_photo(item->ft))
	{
		return true;
	}
	return df_file_type_has_trait(item->ft, DF_FILE_TRAIT_AV) &&
	       !df_file_type_has_trait(item->ft, DF_FILE_TRAIT_SID_TUNE) &&
	       !df_is_tracker_extension(sys_path_extension(item->name));
}

bool df_can_edit_metadata_of(const df_item* item)
{
	if (item == NULL || df_item_is_folder(item))
	{
		return false;
	}
	if (!df_file_type_has_trait(item->ft, DF_FILE_TRAIT_EDIT))
	{
		return false;
	}
	return !df_file_type_has_trait(item->ft, DF_FILE_TRAIT_EMBEDDED_XMP) || (item->flags & DF_ITEM_READ_ONLY) == 0;
}

bool df_view_state_should_show_overlays(const df_view_state* self)
{
	if (self == NULL)
	{
		return true;
	}
	if (self->display != NULL && df_display_state_is_zoom_mode(self->display))
	{
		return pf_idle_seconds() < 5.0;
	}
	if (df_item_set_has_folders(&self->selected) || df_item_set_count(&self->selected) != 1)
	{
		return true;
	}
	if (self->view_mode == DF_VIEW_TYPE_ITEMS)
	{
		return true;
	}
	const df_item* only = df_item_set_at(&self->selected, 0);
	if (!df_file_type_has_trait(only->ft, DF_FILE_TRAIT_HIDE_OVERLAYS))
	{
		return true;
	}
	if (self->display != NULL && df_display_state_can_play_media(self->display) &&
	    !df_display_state_is_playing_media(self->display))
	{
		return true;
	}
	return pf_idle_seconds() < 5.0;
}

void df_view_state_stop_slideshow(const df_view_state* self)
{
	if (self != NULL && self->display != NULL)
	{
		df_display_state_stop_slideshow(self->display);
	}
}

void df_view_state_reset_state(df_view_state* self)
{
	if (self == NULL)
	{
		return;
	}
	df_view_state_close(self);
	df_item_set_clear(&self->search_items);
	df_item_set_clear(&self->display_items);
	df_item_set_clear(&self->selected);
	++self->selection_generation;
	self->focus_key = 0;
	df_view_items_unbind_listing(self);
	df_listing_clear(&self->listing);
	df_view_state_set_edit_item(self, NULL);
	self->pin_item_key = 0;
	if (self->display != NULL)
	{
		df_display_state_release(self->display);
		self->display = NULL;
	}
}

static bool calc_search_is_favorite(const df_search* search)
{
	if (search == NULL || df_search_is_empty(search))
	{
		return false;
	}
	const df_settings* s = df_setting();
	for (size_t i = 0; i < s->favorite_searches.count; ++i)
	{
		const df_favorite_search* fav = (const df_favorite_search*)df_array_at(&s->favorite_searches, i);
		if (!fav->heading && fav->path.len > 0 && df_search_can_be_read_from(search, fav->path))
		{
			return true;
		}
	}
	return false;
}

static bool calc_search_is_in_collection(df_index_state* index, const df_search* search)
{
	if (search->selector_count == 0)
	{
		return true;
	}
	for (size_t i = 0; i < search->selector_count; ++i)
	{
		if (!df_index_state_is_in_collection(index, search->selectors[i].folder))
		{
			return false;
		}
	}
	return true;
}

void df_view_state_update_search_is_favorite_or_collection_root(df_view_state* self)
{
	if (self == NULL)
	{
		return;
	}
	self->search_is_favorite = calc_search_is_favorite(&self->search);
	self->search_is_in_collection = calc_search_is_in_collection(self->item_index, &self->search);
}

void df_view_state_update_pixel_difference(const df_view_state* self)
{
	if (self != NULL && self->display != NULL)
	{
		df_display_state_calc_pixel_difference(self->display);
	}
}

bool df_view_state_escape(df_view_state* self)
{
	if (self == NULL)
	{
		return false;
	}
	df_display_state* d = self->display;
	if (d != NULL)
	{
		if (d->c64 != NULL)
		{
			df_view_state_stop_c64(self);
			return true;
		}
		if (d->c64_member != 0)
		{
			df_display_state_close_archive_member(d);
			return true;
		}
		if (df_display_state_is_playing_slideshow(d))
		{
			df_view_state_stop_slideshow(self);
			return true;
		}
		if (df_display_state_is_zoom_mode(d))
		{
			df_display_state_set_zoom(d, false);
			return true;
		}
	}

	if (self->is_full_screen)
	{
		df_frame_toggle_full_screen();
		return true;
	}

	if (self->view_mode != DF_VIEW_TYPE_ITEMS)
	{
		df_view_state_set_view_mode(self, DF_VIEW_TYPE_ITEMS);
		return true;
	}

	if (d != NULL && df_display_state_is_playing(d))
	{
		df_view_state_stop(self);
		return true;
	}

	if (df_view_state_has_error_items(self))
	{
		for (size_t i = 0; i < self->listing.items.count; ++i)
		{
			df_item* item = (df_item*)df_array_at(&self->listing.items, i);
			item->flags &= ~(uint32_t)DF_ITEM_ERROR;
		}
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
		return true;
	}

	if (df_search_has_recursive_selector(&self->search))
	{
		df_search s = self->search;
		df_search_remove_recursive(&s);
		(void)df_view_state_open(self, &s, (dd_view_string){NULL, 0});
		return true;
	}

	if (!df_filter_is_empty(&self->filter))
	{
		df_filter_clear(&self->filter);
		df_view_state_update_item_groups(self);
		return true;
	}

	if (df_search_has_related(&self->search))
	{
		df_view_state_open_file(self, self->search.related.path);
		return true;
	}

	return false;
}

df_search_parent df_find_parent_search(const df_search* search)
{
	df_search_parent result;
	memset(&result, 0, sizeof result);
	if (search == NULL)
	{
		return result;
	}

	if (df_search_has_related(search))
	{
		df_search_init(&result.parent);
		const df_item_selector sel = df_item_selector_make(sys_path_folder(search->related.path), false, df_cs(""));
		(void)df_search_add_selector(&result.parent, &sel);
		result.name = df_intern(sys_path_file_name(search->related.path));
		result.selection_file = search->related.path;
		result.has_parent = true;
		return result;
	}

	if (df_search_has_date(search))
	{
		result.parent = *search;
		df_search_clear_date_properties(&result.parent);
		const df_date_parts parts = df_search_find_date_parts(search);
		if (parts.day != 0 && parts.month != 0)
		{
			if (parts.year != 0)
			{
				(void)df_search_add_day(&result.parent, 0, parts.month, parts.year, parts.target);
			}
			else
			{
				(void)df_search_add_month(&result.parent, parts.month, parts.target);
			}
		}
		else if (parts.year != 0 && parts.month != 0)
		{
			(void)df_search_add_year(&result.parent, parts.year, parts.target);
		}
		result.has_parent = true;
		return result;
	}

	if (df_search_has_media_type(search))
	{
		result.parent = *search;
		df_search_clear_media_type(&result.parent);
		result.has_parent = true;
		return result;
	}

	if (search->term_count > 0)
	{
		const df_location_level level = df_search_broadest_location_level(search);
		if (level != DF_LOCATION_LEVEL_ANY)
		{
			df_search parent = *search;
			df_search_remove_location_terms_below(&parent, level);
			if (parent.term_count != search->term_count)
			{
				result.parent = parent;
				result.has_parent = true;
				return result;
			}
		}
		result.parent = *search;
		df_search_remove_last_term(&result.parent);
		result.has_parent = true;
		return result;
	}

	if (search->selector_count > 0)
	{
		const df_item_selector sel = search->selectors[0];
		const bool has_wc = df_item_selector_has_wildcard(&sel);
		if (has_wc || sel.recursive)
		{
			df_search_init(&result.parent);
			const df_item_selector psel = has_wc ? df_item_selector_make(sel.folder, sel.recursive, df_string_empty())
			                                     : df_item_selector_make(sel.folder, false, df_string_empty());
			(void)df_search_add_selector(&result.parent, &psel);
			result.has_parent = true;
		}
		else
		{
			const dd_string folder = sel.folder;
			const dd_string parent_folder = sys_path_folder(folder);
			if (!df_text_ieq(parent_folder, folder))
			{
				df_search_init(&result.parent);
				const df_item_selector psel = df_item_selector_make(parent_folder, false, df_cs(""));
				(void)df_search_add_selector(&result.parent, &psel);
				result.name = df_intern(sys_path_file_name(folder));
				result.selection_file = folder;
				result.has_parent = true;
			}
		}
	}

	return result;
}

/* ---- Open & Search ------------------------------------------------------------------------------------------- */

void df_view_state_open_text(df_view_state* self, dd_string text)
{
	if (self == NULL)
	{
		return;
	}
	if (text.len > 0)
	{
		df_recent_state_add(&self->recent_searches, text);
	}

	if (self->search.selector_count > 0 && dd_string_eq(text, df_cs("**")))
	{
		df_search search = self->search;
		df_item_selector sel = search.selectors[0];
		sel.recursive = true;
		df_search_clear_selectors(&search);
		(void)df_search_add_selector(&search, &sel);
		(void)df_view_state_open(self, &search, (dd_view_string){NULL, 0});
	}
	else if (dd_string_eq(text, df_cs("..")))
	{
		const df_search_parent p = self->parent_search;
		if (!p.has_parent)
		{
			return;
		}
		dd_string sel_paths[1];
		size_t sel_count = 0;
		if (p.selection_file.len > 0)
		{
			sel_paths[sel_count++] = p.selection_file;
		}
		(void)df_view_state_open(self, &p.parent, (dd_view_string){sel_paths, sel_count});
	}
	else
	{
		df_search search;
		df_search_init(&search);
		(void)df_search_parse_from_input(&self->search, text, &search);
		for (size_t i = 0; i < self->map_locations.count; ++i)
		{
			const df_map_location_area* area = (const df_map_location_area*)df_array_at(&self->map_locations, i);
			df_search_resolve_area(&search, area);
		}
		(void)df_view_state_open(self, &search, (dd_view_string){NULL, 0});
	}
}

void df_view_state_open_file(df_view_state* self, dd_string path)
{
	if (self == NULL || path.len == 0)
	{
		return;
	}
	df_search search;
	df_search_init(&search);
	const df_item_selector sel = df_item_selector_make(sys_path_folder(path), false, df_cs(""));
	(void)df_search_add_selector(&search, &sel);
	const dd_string p = df_intern(path);
	(void)df_view_state_open(self, &search, (dd_view_string){&p, 1});
}

static bool open_search_impl(df_view_state* self, const df_search* new_search, dd_view_string selection,
                             bool external_file);

bool df_view_state_open_external_file(df_view_state* self, dd_string path)
{
	if (self == NULL || path.len == 0)
	{
		return false;
	}
	df_search search;
	df_search_init(&search);
	const df_item_selector sel = df_item_selector_make(sys_path_folder(path), false, df_cs(""));
	(void)df_search_add_selector(&search, &sel);
	const dd_string p = df_intern(path);
	return open_search_impl(self, &search, (dd_view_string){&p, 1}, true);
}

bool df_view_state_resolve_area_search(const df_view_state* self, df_search* search)
{
	if (self == NULL || search == NULL)
	{
		return false;
	}
	const df_search original = *search;
	for (size_t i = 0; i < self->map_locations.count; ++i)
	{
		const df_map_location_area* area = (const df_map_location_area*)df_array_at(&self->map_locations, i);
		df_search_resolve_area(search, area);
	}
	df_location_cache* locs = self->item_index != NULL ? self->item_index->locations : NULL;
	if (locs == NULL || !df_location_cache_is_index_loaded(locs) ||
	    sys_atomic_load_u32(&self->item_index->thumbnailing_items) != 0)
	{
		return !df_search_eq(search, &original);
	}

	const df_index_histograms* histograms = NULL;
	for (size_t i = 0; i < search->term_count; ++i)
	{
		if (search->terms[i].type == DF_SEARCH_TERM_AREA && search->terms[i].location_cell_span == 0)
		{
			if (histograms == NULL)
			{
				histograms = df_index_state_histograms(self->item_index);
			}
			if (histograms != NULL)
			{
				df_map_location_area area;
				if (df_index_histograms_find_map_location(histograms, search->terms[i].text, locs,
				                                          df_setting()->default_location, &area))
				{
					df_search_resolve_area(search, &area);
				}
			}
		}
	}
	if (histograms != NULL)
	{
		df_index_histograms_release(histograms);
	}
	return !df_search_eq(search, &original);
}

bool df_finding_areas_only_adds(const df_search* search)
{
	if (search == NULL)
	{
		return true;
	}
	for (size_t i = 0; i < search->term_count; ++i)
	{
		if (search->terms[i].type == DF_SEARCH_TERM_AREA && search->terms[i].location_cell_span == 0 &&
		    !search->terms[i].modifiers.positive)
		{
			return false;
		}
	}
	return true;
}

/* One block there and back: the open posts it to the query queue, the query moves what it found into it, and the
   worker posts it back to the UI thread - so the answer, and with it the search's completion, never waits on an
   allocation the worker could not make. */
typedef struct df_query_msg
{
	df_view_state* state;
	df_search search;
	df_array selection;   /* dd_string (interned) */
	df_array query_items; /* df_query_item, moved out of the query's results */
	df_item_set items;
	bool is_complete;
	bool path_changed;
	uint32_t token_gen;
	df_ui_parcel parcel; /* the answer's delivery, which publishes the open */
} df_query_msg;

static void query_msg_release(void* block)
{
	df_query_msg* msg = (df_query_msg*)block;
	df_item_set_free(&msg->items);
	df_query_item_array_free(&msg->query_items);
	df_array_free(&msg->selection);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_query_msg));
}

static void query_batch_ui(void* block)
{
	df_query_msg* msg = (df_query_msg*)block;
	df_view_state* s = msg->state;
	if (df_cancel_current(&s->open_cancel) == msg->token_gen && df_search_eq(&msg->search, &s->search))
	{
		if (msg->query_items.count > 0 && s->item_index != NULL)
		{
			(void)df_index_state_materialize_query_items(s->item_index, &msg->query_items, &s->listing, &msg->items);
		}
		const dd_view_string sel = {(const dd_string*)msg->selection.p, msg->selection.count};
		df_view_state_append_items(s, &msg->items, sel, true, msg->is_complete);
		if (msg->is_complete)
		{
			if (s->has_unpublished_open)
			{
				df_array_free(&s->unpublished_open.selection);
				s->has_unpublished_open = false;
			}
			df_view_state_land_after_history(s, &msg->search);
			df_frame_search_complete(&msg->search, msg->path_changed);
		}
	}
	query_msg_release(msg);
}

static void query_batch_parcel_ui(df_ui_parcel* parcel)
{
	query_batch_ui((uint8_t*)parcel - offsetof(df_query_msg, parcel));
}

/* The query calls back once, with everything it found. */
static void query_items_cb(void* raw_ctx, df_array* results, bool is_complete)
{
	df_query_msg* msg = (df_query_msg*)raw_ctx;
	df_query_item_array_free(&msg->query_items);
	msg->query_items = *results;
	df_array_init(results, sizeof(df_query_item));
	msg->is_complete = is_complete;
}

static void query_worker(void* block)
{
	df_query_msg* msg = (df_query_msg*)block;
	if (df_cancel_current(&msg->state->open_cancel) == msg->token_gen)
	{
		df_index_state_query_items(msg->state->item_index, &msg->search, query_items_cb, msg, &msg->state->open_cancel,
		                           msg->token_gen, DF_SEARCH_EXECUTION_AUTOMATIC);
		/* A parcel, never refused: a lost answer would leave the open unpublished, with nothing to ask again. */
		df_ui_post_parcel(&msg->parcel, query_batch_parcel_ui);
	}
	else
	{
		query_msg_release(msg);
	}
}

/* Asks the query queue for the items of the open the view has taken on: the address already names its search.
   Never started, the view asks again on its next tick, as the search's items are all that is missing. */
static void start_open_query(df_view_state* self)
{
	df_query_msg* msg = (df_query_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_query_msg));
	dd_status st = DD_NO_MEMORY;
	if (msg != NULL)
	{
		memset(msg, 0, sizeof *msg);
		msg->state = self;
		msg->search = self->unpublished_open.search;
		df_array_init(&msg->selection, sizeof(dd_string));
		(void)df_array_copy(&msg->selection, &self->unpublished_open.selection);
		df_array_init(&msg->query_items, sizeof(df_query_item));
		df_item_set_init(&msg->items);
		msg->path_changed = self->unpublished_open.path_changed;
		msg->token_gen = df_cancel_current(&self->open_cancel);
		/* Refused, the query is released before the post returns. */
		st = df_async_post_owned(DF_QUEUE_QUERY, query_worker, msg, query_msg_release);
	}
	if (st != DD_OK && !self->open_query_pending && !df_app_is_closing())
	{
		df_log(df_cs("open search"), dd_status_name(st));
	}
	self->open_query_pending = st != DD_OK;
}

static bool open_validated(df_view_state* self, const df_search* new_search, dd_view_string selection)
{
	/* Parent can pass a selection from parent_search, which is replaced below. */
	df_array publish_selection;
	df_array_init(&publish_selection, sizeof(dd_string));
	for (size_t i = 0; i < selection.len; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(&publish_selection);
		if (slot != NULL)
		{
			*slot = df_intern(selection.p[i]);
		}
	}

	/* A newer open supersedes any query still under way: its answer no longer matches the token. */
	(void)df_cancel_begin(&self->open_cancel);
	const bool path_changed = !df_search_eq(new_search, &self->search);

	if (path_changed)
	{
		df_view_state_stop_slideshow(self);
		self->search = *new_search;
		self->parent_search = df_find_parent_search(&self->search);
		df_view_state_refresh_sibling_folders(self);
		++self->group_title_generation;
		df_view_state_update_search_is_favorite_or_collection_root(self);

		if (self->has_pending_history_move && df_search_eq(&self->pending_history_move.search, new_search))
		{
			const dd_view_string sel = {(const dd_string*)self->pending_history_move.selected.p,
			                            self->pending_history_move.selected.count};
			const dd_view_string around = {self->pending_history_move.around, self->pending_history_move.around_count};
			df_history_state_commit_pos(&self->history, self->pending_history_move.direction, sel, around);
			df_array_free(&self->pending_history_move.selected);
			self->has_pending_history_move = false;
		}
		else
		{
			df_array sel_ids;
			df_array_init(&sel_ids, sizeof(dd_string));
			for (size_t i = 0; i < df_item_set_count(&self->selected); ++i)
			{
				char pbuf[DF_PATH_CAP];
				const dd_string p = df_intern(
					df_item_path(df_item_set_at(&self->selected, i), dd_slice_of(pbuf, sizeof pbuf)));
				dd_string* slot = (dd_string*)df_array_push(&sel_ids);
				if (slot != NULL)
				{
					*slot = p;
				}
			}
			dd_string around[DF_HISTORY_AROUND_MAX];
			size_t around_count = 0;
			df_view_state_selection_surroundings(self, around, &around_count);
			df_history_state_add(&self->history, new_search,
			                     (dd_view_string){(const dd_string*)sel_ids.p, sel_ids.count},
			                     (dd_view_string){around, around_count});
			df_array_free(&sel_ids);
		}
	}
	else if (self->has_pending_history_move && df_search_eq(&self->pending_history_move.search, new_search))
	{
		df_array_free(&self->pending_history_move.selected);
		self->has_pending_history_move = false;
	}

	bool publish_path_changed = path_changed;

	if (self->has_unpublished_open && df_search_eq(&self->unpublished_open.search, new_search))
	{
		if (publish_selection.count == 0)
		{
			(void)df_array_copy(&publish_selection, &self->unpublished_open.selection);
		}
		publish_path_changed = publish_path_changed || self->unpublished_open.path_changed;
	}

	if (self->has_unpublished_open)
	{
		df_array_free(&self->unpublished_open.selection);
	}
	self->unpublished_open.search = *new_search;
	self->unpublished_open.selection = publish_selection;
	self->unpublished_open.path_changed = publish_path_changed;
	self->has_unpublished_open = true;

	df_frame_invalidate_view(DF_VIEW_INVALID_ADDRESS);
	start_open_query(self);
	return true;
}

static bool open_resolved_search(df_view_state* self, const df_search* new_search, dd_view_string selection,
                                 bool external_file, df_search* current)
{
	for (size_t i = 0; i < new_search->selector_count; ++i)
	{
		if (!df_item_selector_can_iterate(new_search->selectors[i].folder))
		{
			df_frame_report_scope_unavailable(new_search);
			return false;
		}
	}

	*current = self->search;
	const bool area_found = df_view_state_resolve_area_search(self, current) && df_search_eq(current, new_search) &&
	                        df_finding_areas_only_adds(&self->search);
	if (!area_found && !df_frame_can_open_search(new_search))
	{
		return false;
	}

	if (self->has_pending_history_move && !df_search_eq(&self->pending_history_move.search, new_search))
	{
		df_array_free(&self->pending_history_move.selected);
		self->has_pending_history_move = false;
	}
	if (self->has_history_landing && !df_search_eq(&self->history_landing.search, new_search))
	{
		self->has_history_landing = false;
	}

	if (external_file)
	{
		df_filter_clear(&self->filter);
		self->pin_item_key = 0;
		df_view_state_stop_slideshow(self);
	}

	const bool opened = open_validated(self, new_search, selection);
	if (opened && external_file)
	{
		df_view_state_set_view_mode(self, DF_VIEW_TYPE_ITEMS);
	}
	return opened;
}

static bool open_search_impl(df_view_state* self, const df_search* new_search, dd_view_string selection,
                             bool external_file)
{
	if (self == NULL || new_search == NULL)
	{
		return false;
	}
	const dd_allocator* alloc = df_alloc();
	struct
	{
		df_search resolved;
		df_search current;
	}* work = dd_alloc(alloc, sizeof *work);
	if (work == NULL)
	{
		df_log(df_cs("search"), df_cs("Could not allocate a workspace to open the search"));
		return false;
	}

	work->resolved = *new_search;
	while (df_view_state_resolve_area_search(self, &work->resolved))
	{
	}
	const bool opened = open_resolved_search(self, &work->resolved, selection, external_file, &work->current);
	dd_free(alloc, work, sizeof *work);
	return opened;
}

bool df_view_state_open(df_view_state* self, const df_search* path, dd_view_string selection)
{
	return open_search_impl(self, path, selection, false);
}

void df_view_state_open_item(df_view_state* self, uint64_t item_key)
{
	if (self == NULL || item_key == 0)
	{
		return;
	}
	df_item* item = df_listing_find(&self->listing, item_key);
	if (item == NULL)
	{
		return;
	}
	if ((item->ui_state & UI_ITEM_SELECTED) == 0)
	{
		df_view_state_select_item(self, item_key, false, false, false);
	}
	if (df_item_is_folder(item))
	{
		df_search s;
		df_search_init(&s);
		const df_item_selector sel = df_item_selector_make(item->folder->path, false, df_cs(""));
		(void)df_search_add_selector(&s, &sel);
		(void)df_view_state_open(self, &s, (dd_view_string){NULL, 0});
	}
	else if (df_file_type_is_media(item->ft))
	{
		(void)df_view_state_update_selection(self);
		if (!self->is_full_screen)
		{
			df_frame_toggle_full_screen();
		}
	}
	else
	{
		char pbuf[DF_PATH_CAP];
		const dd_string path = df_item_path(item, dd_slice_of(pbuf, sizeof pbuf));
		(void)sys_open_path(path, NULL);
	}
}

/* ---- Item navigation helpers --------------------------------------------------------------------------------- */

df_item* df_view_state_next_unselected_item(const df_view_state* self)
{
	if (self == NULL)
	{
		return NULL;
	}
	bool found = false;
	df_item* first = NULL;
	df_item* previous = NULL;
	const bool copies_only = df_search_is_duplicates(&self->search);

	df_hash staying_copies;
	df_hash_init(&staying_copies);
	if (copies_only)
	{
		for (size_t g = 0; g < self->listing.groups.count; ++g)
		{
			const df_item_group* grp = (const df_item_group*)df_array_at(&self->listing.groups, g);
			for (uint32_t j = 0; j < grp->count; ++j)
			{
				const df_item* it = df_listing_at_order(&self->listing, (size_t)grp->first + j);
				if (it != NULL && (it->ui_state & UI_ITEM_SELECTED) == 0 && it->duplicates.group != 0)
				{
					uint64_t cnt = 0;
					(void)df_hash_get(&staying_copies, it->duplicates.group, &cnt);
					(void)df_hash_put(&staying_copies, it->duplicates.group, cnt + 1);
				}
			}
		}
	}

	for (size_t g = 0; g < self->listing.groups.count; ++g)
	{
		const df_item_group* grp = (const df_item_group*)df_array_at(&self->listing.groups, g);
		for (uint32_t j = 0; j < grp->count; ++j)
		{
			df_item* it = df_listing_at_order(&self->listing, (size_t)grp->first + j);
			if (it == NULL)
			{
				continue;
			}
			bool stays = (it->ui_state & UI_ITEM_SELECTED) == 0;
			if (stays && copies_only && it->duplicates.group != 0)
			{
				uint64_t cnt = 0;
				(void)df_hash_get(&staying_copies, it->duplicates.group, &cnt);
				stays = cnt > 1;
			}

			if (found && stays)
			{
				df_hash_free(&staying_copies);
				return it;
			}
			if (stays)
			{
				if (first == NULL)
				{
					first = it;
				}
				if (!found)
				{
					previous = it;
				}
			}
			if (it->key == self->focus_key)
			{
				found = true;
			}
		}
	}

	df_hash_free(&staying_copies);
	return found ? previous : first;
}

df_item* df_view_state_end_item(const df_view_state* self, bool forward)
{
	if (self == NULL || self->listing.order.count == 0)
	{
		return NULL;
	}
	return df_listing_at_order(&self->listing, forward ? self->listing.order.count - 1 : 0);
}

df_item* df_view_state_next_item(const df_view_state* self, bool forward)
{
	return df_view_state_next_item_where(self, forward, !df_setting()->stop_at_ends, NULL, NULL);
}

typedef struct df_episode_key
{
	int32_t season;
	int32_t episode;
	int64_t created;
} df_episode_key;

static df_episode_key episode_key_of(const df_item_metadata* m)
{
	const df_item_details* details = df_item_details_of(m);
	const bool numbered = !m->is_special && df_item_details_of(m)->episode.x != 0;
	df_episode_key k;
	k.season = details->season;
	k.episode = m->is_special ? 0 : (int32_t)details->episode.x;
	k.created = numbered ? 0 : df_item_metadata_created(m);
	return k;
}

static int32_t episode_key_cmp(df_episode_key a, df_episode_key b)
{
	if (a.season != b.season)
	{
		return a.season < b.season ? -1 : 1;
	}
	if (a.episode != b.episode)
	{
		return a.episode < b.episode ? -1 : 1;
	}
	if (a.created != b.created)
	{
		return a.created < b.created ? -1 : 1;
	}
	return 0;
}

df_item* df_view_state_next_episode(const df_view_state* self, const df_item* current)
{
	if (self == NULL || current == NULL)
	{
		return NULL;
	}
	const df_item_metadata* md = df_item_metadata_of(current);
	if (md == NULL || md->kind != DF_MEDIA_KIND_EPISODE || df_interned_text(df_item_details_of(md)->show).len == 0)
	{
		return NULL;
	}
	const df_episode_key current_key = episode_key_of(md);
	df_item* best = NULL;
	df_episode_key best_key = {0, 0, 0};

	for (size_t i = 0; i < self->listing.order.count; ++i)
	{
		df_item* it = df_listing_at_order(&self->listing, i);
		if (it == NULL || it->key == current->key)
		{
			continue;
		}
		const df_item_metadata* other = df_item_metadata_of(it);
		if (other == NULL || other->kind != DF_MEDIA_KIND_EPISODE ||
		    !df_text_ieq(df_interned_text(df_item_details_of(other)->show),
		                 df_interned_text(df_item_details_of(md)->show)))
		{
			continue;
		}
		const df_episode_key k = episode_key_of(other);
		if (episode_key_cmp(k, current_key) <= 0)
		{
			continue;
		}
		if (best == NULL || episode_key_cmp(k, best_key) < 0)
		{
			best = it;
			best_key = k;
		}
	}
	return best;
}

static bool is_media_eligible(void* ctx, const df_item* item)
{
	(void)ctx;
	return df_file_type_is_media(item->ft);
}

df_item* df_view_state_next_media_item(const df_view_state* self, bool forward, bool wrap)
{
	return df_view_state_next_item_where(self, forward, wrap, is_media_eligible, NULL);
}

df_item* df_view_state_next_item_where(const df_view_state* self, bool forward, bool wrap,
                                       bool (*eligible)(void* ctx, const df_item* item), void* ctx)
{
	if (self == NULL || self->listing.order.count == 0)
	{
		return NULL;
	}
	const size_t n = self->listing.order.count;
	ptrdiff_t pos = forward ? -1 : (ptrdiff_t)n;
	for (size_t i = 0; i < n; ++i)
	{
		const df_item* it = df_listing_at_order(&self->listing, i);
		if (it != NULL && it->key == self->focus_key)
		{
			pos = (ptrdiff_t)i;
			break;
		}
	}

	for (size_t step = 0; step < n; ++step)
	{
		pos += forward ? 1 : -1;
		if (pos < 0 || pos >= (ptrdiff_t)n)
		{
			if (!wrap)
			{
				return NULL;
			}
			pos = forward ? 0 : (ptrdiff_t)(n - 1);
		}
		df_item* it = df_listing_at_order(&self->listing, (size_t)pos);
		if (it != NULL && (eligible == NULL || eligible(ctx, it)))
		{
			return it;
		}
	}
	return NULL;
}

bool df_view_state_can_slideshow(const df_view_state* self)
{
	if (self == NULL)
	{
		return false;
	}
	if (self->display != NULL && df_display_state_is_one(self->display) && self->display->item1_key != 0)
	{
		const df_item* disp = df_listing_find(&self->listing, self->display->item1_key);
		if (disp != NULL && df_file_type_is_media(disp->ft))
		{
			return true;
		}
	}
	for (size_t i = 0; i < self->listing.order.count; ++i)
	{
		const df_item* it = df_listing_at_order(&self->listing, i);
		if (it != NULL && df_file_type_is_media(it->ft))
		{
			return true;
		}
	}
	return false;
}

df_item* df_view_state_next_group_item(const df_view_state* self, bool forward)
{
	if (self == NULL || self->listing.groups.count == 0)
	{
		return NULL;
	}
	const df_group_and_item focus = df_view_state_selected_item_group(self);
	const df_item_group* start = focus.item != NULL ? focus.group : NULL;
	const size_t gc = self->listing.groups.count;

	if (gc > 1)
	{
		bool found = (start == NULL);
		if (forward)
		{
			for (size_t i = 0; i < gc; ++i)
			{
				const df_item_group* g = (const df_item_group*)df_array_at(&self->listing.groups, i);
				if (found && g->count > 0)
				{
					return df_listing_at_order(&self->listing, g->first);
				}
				if (g == start)
				{
					found = true;
				}
			}
		}
		else
		{
			for (size_t i = gc; i > 0; --i)
			{
				const df_item_group* g = (const df_item_group*)df_array_at(&self->listing.groups, i - 1);
				if (found && g->count > 0)
				{
					return df_listing_at_order(&self->listing, g->first);
				}
				if (g == start)
				{
					found = true;
				}
			}
		}

		if (start != NULL && df_setting()->stop_at_ends)
		{
			return df_view_state_end_item(self, forward);
		}

		if (forward)
		{
			for (size_t i = 0; i < gc; ++i)
			{
				const df_item_group* g = (const df_item_group*)df_array_at(&self->listing.groups, i);
				if (g->count > 0)
				{
					return df_listing_at_order(&self->listing, g->first);
				}
			}
		}
		else
		{
			for (size_t i = gc; i > 0; --i)
			{
				const df_item_group* g = (const df_item_group*)df_array_at(&self->listing.groups, i - 1);
				if (g->count > 0)
				{
					return df_listing_at_order(&self->listing, g->first);
				}
			}
		}
	}
	else
	{
		const df_item_group* g0 = (const df_item_group*)df_array_at(&self->listing.groups, 0);
		if (g0->count > 0)
		{
			return df_listing_at_order(&self->listing, forward ? (size_t)g0->first + g0->count - 1 : (size_t)g0->first);
		}
	}
	return NULL;
}

dd_status df_view_state_selected_tags(const df_view_state* self, df_array* out_counts)
{
	if (self == NULL || out_counts == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (size_t i = 0; i < df_item_set_count(&self->selected); ++i)
	{
		const df_item* item = df_item_set_at(&self->selected, i);
		const df_item_metadata* md = df_item_metadata_of(item);
		if (md == NULL || df_interned_text(md->tags).len == 0)
		{
			continue;
		}
		df_tag_set tags;
		df_tag_set_init(&tags);
		if (df_tag_set_parse(&tags, df_interned_text(md->tags)) == DD_OK)
		{
			for (size_t j = 0; j < df_tag_set_size(&tags); ++j)
			{
				const dd_string t = df_tag_set_at(&tags, j);
				bool found = false;
				for (size_t k = 0; k < out_counts->count; ++k)
				{
					df_string_count* sc = (df_string_count*)df_array_at(out_counts, k);
					if (df_text_ieq(sc->text, t))
					{
						++sc->count;
						found = true;
						break;
					}
				}
				if (!found)
				{
					df_string_count* sc = (df_string_count*)df_array_push(out_counts);
					if (sc != NULL)
					{
						sc->text = t;
						sc->count = 1;
					}
				}
			}
		}
		df_tag_set_free(&tags);
	}
	return DD_OK;
}

/* ---- Display loading, close, tick ---------------------------------------------------------------------------- */

typedef struct df_archive_list_msg
{
	df_display_state* display; /* retained */
	dd_string path;            /* interned */
	df_array items;            /* df_archive_item */
	dd_status status;
	df_array c64; /* uint8_t: the C64 file the archive stands for */
	df_c64_media c64_media;
	dd_string c64_name; /* interned */
} df_archive_list_msg;

/* The listing's end, delivered or dropped: it lets go of the loading hold its post took, too. */
static void archive_list_msg_release(void* block)
{
	df_archive_list_msg* msg = (df_archive_list_msg*)block;
	df_array_free(&msg->items);
	df_array_free(&msg->c64);
	df_loading_media_release();
	df_display_state_release(msg->display);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_archive_list_msg));
}

static void archive_list_ui(void* block)
{
	df_archive_list_msg* msg = (df_archive_list_msg*)block;
	df_display_state* d = msg->display;
	df_array_free(&d->archive_items);
	d->archive_items = msg->items;
	d->archive_loaded = true;
	d->preview_status = msg->status;
	df_array_init(&msg->items, sizeof(df_archive_item)); /* moved out: the release skips it */
	if (msg->c64_media != DF_C64_MEDIA_NONE)
	{
		df_display_state_set_archive_c64(d, &msg->c64, msg->c64_media, 0, msg->c64_name);
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_VIEW_LAYOUT);
	archive_list_msg_release(msg);
}

static void archive_list_worker(void* block)
{
	df_archive_list_msg* msg = (df_archive_list_msg*)block;
	df_array_init(&msg->items, sizeof(df_archive_item));
	df_array_init(&msg->c64, sizeof(uint8_t));
	msg->status = df_files_list_archive(msg->path, &msg->items);
	const df_c64_members c64 = msg->status == DD_OK ? df_c64_archive_sole(&msg->items) : (df_c64_members){0};
	if (c64.count != 0)
	{
		msg->c64_name = df_intern(c64.name);
		/* Not one after all, the archive is shown as its listing. */
		(void)df_c64_read_archive(msg->path, &c64, &msg->c64, &msg->c64_media);
	}
	/* Refused, the listing is released: the UI cannot take it. */
	(void)df_ui_post_owned(archive_list_ui, msg, archive_list_msg_release);
}

typedef struct df_crc_item_req
{
	uint64_t key;
	dd_string path; /* interned */
	uint64_t size;
	int64_t modified;
	df_item_online_status online_status;
	uint32_t existing_crc;
} df_crc_item_req;

typedef struct df_crc_msg
{
	df_index_state* index;
	df_crc_item_req reqs[2];
	size_t count;
} df_crc_msg;

static void crc_msg_release(void* block)
{
	df_crc_msg* msg = (df_crc_msg*)block;
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_crc_msg));
}

static void crc_worker(void* block)
{
	df_crc_msg* msg = (df_crc_msg*)block;
	for (size_t i = 0; i < msg->count; ++i)
	{
		const df_crc_item_req* r = &msg->reqs[i];
		df_loading_media_inc();
		uint32_t crc = 0;
		const bool read = df_file_crc32c_checked(r->path, NULL, 0, &crc);
		df_loading_media_dec();
		if (read && crc != 0)
		{
			df_index_state_publish_crc(msg->index, r->key, r->path, r->size, r->modified, r->online_status,
			                           r->existing_crc, crc);
		}
	}
	crc_msg_release(msg);
}

void df_view_state_load_display_state(df_view_state* self)
{
	if (self == NULL)
	{
		return;
	}
	df_display_state* new_display = df_display_state_create(&self->common_display_state);
	if (new_display == NULL)
	{
		return;
	}
	df_display_state_populate(new_display, self);

	df_display_state* d = self->display;
	if (d != NULL)
	{
		++d->av_generation;
		if (d->session != NULL)
		{
			df_av_player_close(self->player, d->session, NULL, NULL);
			df_av_session_release(d->session);
			d->session = NULL;
		}
		if (d->c64 != NULL)
		{
			c64_session_stop(d->c64);
			c64_session_destroy(d->c64, df_alloc());
			d->c64 = NULL;
		}
		if (d->selected_texture1 != NULL && d->selected_texture1 != new_display->selected_texture1)
		{
			df_texture_state_cancel_pending_decode(d->selected_texture1);
		}
		if (d->selected_texture2 != NULL && d->selected_texture2 != new_display->selected_texture2)
		{
			df_texture_state_cancel_pending_decode(d->selected_texture2);
		}

		if (df_display_state_is_one(new_display) && new_display->item1_key != 0)
		{
			const df_item* display_item = df_listing_find(&self->listing, new_display->item1_key);
			if (display_item != NULL)
			{
				const df_file_type_ref ft = display_item->ft;
				char pbuf[DF_PATH_CAP];
				const dd_string display_path = df_intern(df_item_path(display_item, dd_slice_of(pbuf, sizeof pbuf)));
				const bool is_bitmap = df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP);
				const bool is_av = df_file_type_has_trait(ft, DF_FILE_TRAIT_AV);
				const bool is_playable = df_file_type_is_playable(ft);

				if (is_playable)
				{
					const bool play_view = df_view_state_is_items_or_media_view(self);
					const bool continue_playing = self->common_display_state.is_slideshow || self->play_next_on_open;
					const bool auto_play = (df_setting()->auto_play || continue_playing) && play_view &&
					                       df_file_handles_detached_read() == 0;

					const uint64_t start_lasts_ms = 10000;
					bool has_start_at = false;
					double start_at = 0.0;
					self->has_opened_face = false;
					if (self->has_pending_media_start &&
					    df_now_ms() - self->pending_media_start.asked_ms > start_lasts_ms)
					{
						self->has_pending_media_start = false;
					}
					if (self->has_pending_media_start && df_text_ieq(self->pending_media_start.path, display_path))
					{
						has_start_at = true;
						start_at = self->pending_media_start.time;
						self->has_opened_face = true;
						self->opened_face = self->pending_media_start.face;
						self->has_pending_media_start = false;
					}

					df_view_state_open_av_session(self, new_display, display_item, auto_play, -1, -1,
					                              df_setting()->last_played_pos, NULL, has_start_at, start_at);
				}
				df_display_state_scan_media_info(new_display, self);

				if (!is_bitmap && !is_av)
				{
					if (ft->group == &df_file_group_archive)
					{
						df_archive_list_msg* msg = (df_archive_list_msg*)df_alloc()->alloc(df_alloc()->ctx,
						                                                                   sizeof(df_archive_list_msg));
						if (msg != NULL)
						{
							memset(msg, 0, sizeof *msg);
							(void)df_display_state_retain(new_display);
							msg->display = new_display;
							msg->path = display_path;
							df_loading_media_hold();
							/* Refused, the listing is released with the hold. */
							(void)df_async_post_owned(DF_QUEUE_LOAD, archive_list_worker, msg,
							                          archive_list_msg_release);
						}
					}
					else
					{
						df_display_state_load_selected_item_data(new_display, self);
					}
				}
			}
		}

		if (df_item_set_count(&self->selected) <= 2)
		{
			const df_item* i1 = new_display->item1_key != 0 ? df_listing_find(&self->listing, new_display->item1_key)
			                                                : NULL;
			const df_item* i2 = new_display->item2_key != 0 ? df_listing_find(&self->listing, new_display->item2_key)
			                                                : NULL;
			const bool same_size = i1 != NULL && i2 != NULL && i1->size == i2->size;
			const uint64_t max_load_size = UINT64_C(16) * UINT64_C(1024) * UINT64_C(1024);

			df_crc_msg* cmsg = (df_crc_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_crc_msg));
			if (cmsg != NULL)
			{
				memset(cmsg, 0, sizeof *cmsg);
				cmsg->index = self->item_index;
				const df_item* pair[2] = {i1, i2};
				for (size_t idx = 0; idx < 2; ++idx)
				{
					const df_item* it = pair[idx];
					if (it != NULL && it->crc32c == 0 && it->online_status == DF_ITEM_ONLINE_STATUS_DISK &&
					    (same_size || it->size < max_load_size))
					{
						char pbuf[DF_PATH_CAP];
						df_crc_item_req* req = &cmsg->reqs[cmsg->count++];
						req->key = it->key;
						req->path = df_intern(df_item_path(it, dd_slice_of(pbuf, sizeof pbuf)));
						req->size = it->size;
						req->modified = it->modified;
						req->online_status = (df_item_online_status)it->online_status;
						req->existing_crc = it->crc32c;
					}
				}
				if (cmsg->count == 0)
				{
					crc_msg_release(cmsg);
				}
				else
				{
					/* Refused, the request is released: no checksum is published. */
					(void)df_async_post_owned(DF_QUEUE_CRC, crc_worker, cmsg, crc_msg_release);
				}
			}
		}

		df_display_state_release(d);
	}

	self->display = new_display;
	++self->display_generation;
	self->play_next_on_open = false;

	df_common_display_state_release_undisplayed(&self->common_display_state, new_display->selected_texture1,
	                                            new_display->selected_texture2, self->textures);
	df_frame_display_changed();
}

static void preview_close_worker(dd_view_u8 payload)
{
	(void)payload;
	df_media_preview_state_close(df_media_preview_instance());
}

void df_view_state_close(const df_view_state* self)
{
	if (self == NULL)
	{
		return;
	}
	df_display_state* d = self->display;
	if (d != NULL && d->session != NULL)
	{
		df_av_player_close(self->player, d->session, NULL, NULL);
	}
	if (d != NULL && d->c64 != NULL)
	{
		c64_session_stop(d->c64);
	}
	/* Preview work already queued is superseded rather than dropped: it skips its decode, but still reports back so
	   the flags that guard it clear and what it holds is freed. */
	df_media_preview_supersede();
	const dd_status status = df_async_post(DF_QUEUE_MEDIA_PREVIEW, preview_close_worker, (dd_view_u8){NULL, 0});
	if (status != DD_OK)
	{
		df_log(df_cs("close media preview"), dd_status_name(status));
	}
}

static bool g_menu_open_for_test = false;

void df_view_state_set_menu_open_for_test(bool open)
{
	g_menu_open_for_test = open;
}

void df_view_state_tick(df_view_state* self, double time_now)
{
	if (self != NULL && self->open_query_pending && self->has_unpublished_open)
	{
		start_open_query(self);
	}
	if (self == NULL || self->display == NULL)
	{
		return;
	}
	df_display_state* d = self->display;
	const bool is_media_playing = d->session != NULL && df_av_session_is_playing(d->session);
	const bool is_slideshow = self->common_display_state.is_slideshow;

	if (self->playback_end > 0.0 && d->session != NULL)
	{
		const double pos = df_av_session_pos(d->session, time_now);
		if (is_media_playing && self->playback_end_last_position >= 0.0 &&
		    self->playback_end_last_position < self->playback_end && pos >= self->playback_end)
		{
			df_av_player_pause(self->player, d->session);
		}
		self->playback_end_last_position = is_media_playing ? pos : -1.0;
	}

	if (is_slideshow || is_media_playing)
	{
		const double slideshow_seconds = (double)df_max_i32(1, df_setting()->slideshow_delay);
		const df_item* display_item = d->item1_key != 0 ? df_listing_find(&self->listing, d->item1_key) : NULL;
		const df_file_type_ref display_type = display_item != NULL ? display_item->ft : NULL;
		const bool is_photo = display_type != NULL && df_file_type_has_trait(display_type, DF_FILE_TRAIT_BITMAP);
		const bool is_av = display_type != NULL && df_file_type_has_trait(display_type, DF_FILE_TRAIT_AV);

		if (is_slideshow && !is_photo && !is_av)
		{
			df_view_state_stop(self);
		}
		else
		{
			const bool session_ended = d->session != NULL && (df_av_session_has_ended(d->session, time_now) ||
			                                                  df_display_state_sid_has_ended(d, time_now));
			if (is_slideshow && is_av && df_display_state_can_play_media(d) && !is_media_playing && !session_ended)
			{
				df_av_player_play(self->player, d->session);
			}
			if (is_photo)
			{
				if (d->photo_shown_at > 0.0 && time_now > d->photo_shown_at)
				{
					d->photo_shown_seconds += time_now - d->photo_shown_at;
				}
				d->photo_shown_at = time_now;
				df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
			}

			const bool media_ended = !is_photo && session_ended;
			const bool photo_ended = is_photo && d->photo_shown_seconds >= slideshow_seconds;
			const bool held = g_menu_open_for_test && (media_ended || photo_ended);
			const bool is_media_end = !held && media_ended && !d->media_end_handled;
			if (!held)
			{
				d->media_end_handled = media_ended;
			}
			const bool is_photo_end = !held && photo_ended;

			if (is_media_end && d->session != NULL)
			{
				const double start = d->player_media_info.start;
				df_av_player_pause(self->player, d->session);
				df_av_player_seek(self->player, d->session, start, false);
			}

			if (is_media_end || is_photo_end)
			{
				const bool mode_can_play = df_view_state_is_items_or_media_view(self);
				df_playback_tick t;
				memset(&t, 0, sizeof t);
				t.is_slideshow = is_slideshow;
				t.is_photo = is_photo;
				t.is_av = is_av;
				t.media_ended = is_media_end;
				t.photo_delay_elapsed = is_photo_end;
				t.can_next = display_item != NULL && mode_can_play && !df_item_set_is_empty(&self->display_items);
				t.repeat = df_setting()->repeat;
				t.auto_advance = df_setting()->auto_advance;

				const df_item* next = NULL;
				if (t.can_next && t.repeat != DF_REPEAT_ONE && (is_slideshow || df_setting()->auto_advance))
				{
					next = is_media_end ? df_view_state_next_episode(self, display_item) : NULL;
					if (next == NULL)
					{
						next = df_view_state_next_media_item(self, true, false);
					}
					t.has_next = (next != NULL);
					t.next_is_current = (next == display_item);
					if (next == NULL && t.repeat == DF_REPEAT_ALL)
					{
						next = df_view_state_next_media_item(self, true, true);
						t.has_wrapped_next = (next != NULL);
						t.wrapped_is_current = (next == display_item);
					}
				}

				switch (df_calc_playback_advance(&t))
				{
				case DF_PLAYBACK_HOLD:
					if (is_media_end && d->session != NULL)
					{
						df_av_player_play(self->player, d->session);
					}
					break;
				case DF_PLAYBACK_ADVANCE:
					self->play_next_on_open = true;
					if (next != NULL)
					{
						df_view_state_select_item(self, next->key, false, false, true);
					}
					break;
				case DF_PLAYBACK_STOP:
				case DF_PLAYBACK_NONE: df_view_state_stop(self); break;
				}
				d->photo_shown_seconds = 0.0;
				d->photo_shown_at = 0.0;
			}
		}
	}

	df_display_state_update_scrubber(d, df_view_state_should_show_overlays(self));

	if (d->selected_texture1 != NULL && d->item1_key != 0)
	{
		df_texture_state_refresh(d->selected_texture1, df_listing_find(&self->listing, d->item1_key));
	}
	if (d->selected_texture2 != NULL && d->item2_key != 0)
	{
		df_texture_state_refresh(d->selected_texture2, df_listing_find(&self->listing, d->item2_key));
	}
	df_display_state_refresh_media_info(d, self);
}

/* ---- Process checks, known folders, sibling path navigation, item groups, modify_items ---------------------- */

df_process_result df_view_state_can_process_selection_and_mark_errors(df_view_state* self,
                                                                      df_process_items_type file_types)
{
	return df_view_state_can_process_items_and_mark_errors(self, &self->selected, file_types);
}

df_process_result df_view_state_can_process_items_and_mark_errors(df_view_state* self, const df_item_set* items,
                                                                  df_process_items_type file_types)
{
	if (self == NULL || items == NULL)
	{
		df_process_result r;
		memset(&r, 0, sizeof r);
		return r;
	}
	for (size_t i = 0; i < self->listing.items.count; ++i)
	{
		df_item* it = (df_item*)df_array_at(&self->listing.items, i);
		it->flags &= ~(uint32_t)DF_ITEM_ERROR;
	}
	return df_item_set_can_process(items, file_types, true, &self->listing);
}

bool df_view_state_can_process_selection(const df_view_state* self, df_process_items_type file_types)
{
	if (self == NULL || df_item_set_is_empty(&self->selected))
	{
		return false;
	}
	const df_process_result r = df_item_set_can_process(&self->selected, file_types, false, NULL);
	return r.code == DF_PROCESS_RESULT_OK;
}

df_process_result df_view_state_selection_process_result(const df_view_state* self, df_process_items_type file_types)
{
	if (self == NULL || df_item_set_is_empty(&self->selected))
	{
		df_process_result r;
		memset(&r, 0, sizeof r);
		r.code = DF_PROCESS_RESULT_NOTHING_SELECTED;
		return r;
	}
	return df_item_set_can_process(&self->selected, file_types, false, NULL);
}

/* Adds weight to folder's record in out_counts, found through by_folder (its case-blind hash to the record's index),
   or appends one. */
static dd_status add_folder_weight(df_array* out_counts, df_hash* by_folder, dd_string folder, int32_t weight)
{
	if (folder.len == 0)
	{
		return DD_OK;
	}
	const uint64_t h = df_hash_string_nocase(folder);
	uint64_t at = 0;
	const bool hashed = df_hash_get(by_folder, h, &at) && (size_t)at < out_counts->count;
	if (hashed)
	{
		df_folder_count* fc = (df_folder_count*)df_array_at(out_counts, (size_t)at);
		/* Folders whose hashes collide, vanishingly rare, are told apart by a scan. */
		for (size_t i = 0; fc != NULL && !df_text_ieq(fc->folder, folder); ++i)
		{
			fc = i < out_counts->count ? (df_folder_count*)df_array_at(out_counts, i) : NULL;
		}
		if (fc != NULL)
		{
			fc->count += weight;
			return DD_OK;
		}
	}
	const dd_string interned = df_intern(folder);
	if (interned.len == 0)
	{
		return DD_OK; /* longer than any path df_intern keeps */
	}
	const uint64_t index = (uint64_t)out_counts->count;
	df_folder_count* fc = (df_folder_count*)df_array_push(out_counts);
	if (fc == NULL)
	{
		return DD_NO_MEMORY;
	}
	fc->folder = interned;
	fc->count = weight;
	return hashed ? DD_OK : df_hash_put(by_folder, h, index);
}

dd_status df_view_state_known_folders(const df_view_state* self, df_array* out_counts)
{
	if (self == NULL || out_counts == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	df_hash by_folder;
	df_hash_init(&by_folder);
	dd_status status = DD_OK;
	for (size_t i = 0; i < out_counts->count && status == DD_OK; ++i)
	{
		const df_folder_count* fc = (const df_folder_count*)df_array_at(out_counts, i);
		const uint64_t h = df_hash_string_nocase(fc->folder);
		if (!df_hash_get(&by_folder, h, NULL))
		{
			status = df_hash_put(&by_folder, h, (uint64_t)i);
		}
	}

	const df_folder_set* distinct = self->item_index != NULL ? df_index_state_distinct_folders(self->item_index) : NULL;
	if (distinct != NULL)
	{
		for (size_t i = 0; i < distinct->folders.count && status == DD_OK; ++i)
		{
			const dd_string path = *(const dd_string*)df_array_at(&distinct->folders, i);
			const int32_t len_cap = (int32_t)df_min_size(path.len, 255);
			status = add_folder_weight(out_counts, &by_folder, path, 255 - len_cap);
		}
		df_folder_set_release(distinct);
	}

	for (size_t i = 0; i < df_item_set_count(&self->search_items) && status == DD_OK; ++i)
	{
		const df_item* item = df_item_set_at(&self->search_items, i);
		if (df_item_is_folder(item))
		{
			status = add_folder_weight(out_counts, &by_folder, item->folder->path, 1 << 8);
		}
	}

	for (size_t i = 0; i < self->recent_folders.count && status == DD_OK; ++i)
	{
		const dd_string recent = self->recent_folders.items[i];
		if (df_is_probably_selector(recent))
		{
			status = add_folder_weight(out_counts, &by_folder, recent, 2 << 8);
		}
	}

	for (size_t h = 0; h < self->history.count && status == DD_OK; ++h)
	{
		const df_search* visited = &self->history.entries[h].search;
		for (size_t i = 0; i < visited->selector_count && status == DD_OK; ++i)
		{
			status = add_folder_weight(out_counts, &by_folder, visited->selectors[i].folder, 2 << 8);
		}
	}

	const dd_string write_folder = df_text_of(
		dd_view_of(df_setting()->write_folder, sizeof df_setting()->write_folder));
	const dd_string import_dest = df_text_of(
		dd_view_of(df_setting()->import.destination_path, sizeof df_setting()->import.destination_path));
	if (import_dest.len > 0 && status == DD_OK)
	{
		status = add_folder_weight(out_counts, &by_folder, import_dest, 2 << 8);
	}
	if (write_folder.len > 0 && status == DD_OK)
	{
		status = add_folder_weight(out_counts, &by_folder, write_folder, 2 << 8);
	}
	df_hash_free(&by_folder);
	return status;
}

dd_string df_view_state_next_path(const df_view_state* self, bool forward, dd_slice_u8 out)
{
	if (self == NULL)
	{
		return df_cs("");
	}
	if (self->search.selector_count > 0)
	{
		const dd_string sibling = forward ? self->sibling_folders.next : self->sibling_folders.previous;
		return sibling.len == 0 ? df_cs("") : df_text_copy(out, sibling);
	}
	if (df_search_has_date(&self->search))
	{
		df_search a = self->search;
		df_search_next_date(&a, forward);
		return df_search_text(&a, out);
	}
	return df_cs("");
}

bool df_view_state_has_next_path(const df_view_state* self, bool forward)
{
	if (self == NULL)
	{
		return false;
	}
	if (self->search.selector_count > 0)
	{
		const dd_string sibling = forward ? self->sibling_folders.next : self->sibling_folders.previous;
		return sibling.len > 0;
	}
	return df_search_has_date(&self->search);
}

void df_view_state_open_next_path(df_view_state* self, bool forward)
{
	if (self == NULL)
	{
		return;
	}
	if (self->search.selector_count > 0)
	{
		const dd_string sibling = forward ? self->sibling_folders.next : self->sibling_folders.previous;
		if (sibling.len > 0)
		{
			df_search a = self->search;
			df_search_clear_selectors(&a);
			const df_item_selector sel = df_item_selector_make(sibling, false, df_cs(""));
			(void)df_search_add_selector(&a, &sel);
			(void)df_view_state_open(self, &a, (dd_view_string){NULL, 0});
		}
	}
	else if (df_search_has_date(&self->search))
	{
		df_search a = self->search;
		df_search_next_date(&a, forward);
		(void)df_view_state_open(self, &a, (dd_view_string){NULL, 0});
	}
	df_view_state_stop_slideshow(self);
}

void df_view_state_update_item_groups(df_view_state* self)
{
	if (self == NULL)
	{
		return;
	}
	df_item_set_clear(&self->display_items);
	for (size_t i = 0; i < df_item_set_count(&self->search_items); ++i)
	{
		const df_item* it = df_item_set_at(&self->search_items, i);
		if (df_filter_match(&self->filter, it))
		{
			df_item copy = *it;
			const df_item* prev = df_listing_find(&self->listing, it->key);
			if (prev != NULL && df_item_is_folder(prev) == df_item_is_folder(&copy))
			{
				df_item_carry_runtime_state(&copy, prev);
			}
			(void)df_item_set_add(&self->display_items, &copy);
		}
	}

	self->summary_shown = df_item_set_summary(&self->display_items);
	const df_group_by eff_group = df_view_state_effective_group_order(self);
	df_view_items_unbind_listing(self);
	(void)df_listing_rebuild(&self->listing, &self->display_items, eff_group, self->sort_order, &self->search,
	                         &self->detail_choices);
	if (self->focus_key != 0 && df_listing_find(&self->listing, self->focus_key) == NULL)
	{
		self->focus_key = 0;
	}
	if (self->selection_anchor_key != 0 && df_listing_find(&self->listing, self->selection_anchor_key) == NULL)
	{
		self->selection_anchor_key = 0;
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE | DF_VIEW_INVALID_VIEW_LAYOUT |
	                         DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE);
}

/* ---- Modify items & batch edit ------------------------------------------------------------------------------- */

typedef struct df_modify_single_ctx
{
	df_metadata_edits edits;
} df_modify_single_ctx;

static bool modify_single_make_edits(void* raw_ctx, dd_string path, df_item_edits* out)
{
	(void)path;
	const df_modify_single_ctx* ctx = (const df_modify_single_ctx*)raw_ctx;
	return df_metadata_edits_copy(&out->metadata, &ctx->edits) == DD_OK;
}

static void modify_single_finished(void* raw_ctx, dd_view_string written, dd_view_string skipped)
{
	(void)written;
	(void)skipped;
	df_modify_single_ctx* ctx = (df_modify_single_ctx*)raw_ctx;
	df_metadata_edits_free(&ctx->edits);
	df_alloc()->free(df_alloc()->ctx, ctx, sizeof(df_modify_single_ctx));
}

static void modify_single_submit(df_view_state* self, const df_results* results, df_icon icon, dd_string title,
                                 const df_item_set* items_to_modify, df_modify_single_ctx* ctx,
                                 const df_metadata_edits* edits)
{
	df_batch_edit_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.ctx = ctx;
	spec.make_edits = modify_single_make_edits;
	spec.finished = modify_single_finished;
	spec.process_type = DF_PROCESS_CAN_SAVE_METADATA;
	spec.encode_params.jpeg_save_quality = df_setting()->jpeg_save_quality;
	spec.changes_presentation = df_metadata_edits_changes_presentation(edits);
	spec.change_icon = icon;
	(void)df_describe_edits(edits, title, dd_slice_of(spec.change_title, sizeof spec.change_title));

	df_view_state_modify_items_batch(self, results, items_to_modify, &spec);
}

void df_view_state_modify_items(df_view_state* self, const df_results* results, df_icon icon, dd_string title,
                                const df_item_set* items_to_modify, const df_metadata_edits* edits)
{
	if (self == NULL || items_to_modify == NULL || edits == NULL)
	{
		df_results_complete(results);
		return;
	}
	df_modify_single_ctx* ctx = (df_modify_single_ctx*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_modify_single_ctx));
	if (ctx == NULL)
	{
		df_results_complete(results);
		return;
	}
	df_metadata_edits_init(&ctx->edits);
	if (df_metadata_edits_copy(&ctx->edits, edits) != DD_OK)
	{
		df_metadata_edits_free(&ctx->edits);
		df_alloc()->free(df_alloc()->ctx, ctx, sizeof(df_modify_single_ctx));
		df_results_complete(results);
		return;
	}

	modify_single_submit(self, results, icon, title, items_to_modify, ctx, edits);
}

void df_view_state_toggle_rating(df_view_state* self, const df_results* results, const df_item_set* items, int32_t r)
{
	bool add_rating = false;
	if (r != 0)
	{
		for (size_t i = 0; i < items->items.count; ++i)
		{
			const df_item* item = df_item_set_at(items, i);
			const df_item_metadata* md = df_item_metadata_of(item);
			if (md == NULL || md->rating != r)
			{
				add_rating = true;
			}
		}
	}

	const dd_string title = df_tt(DF_T_TITLE_RATE);
	if (self == NULL || items == NULL)
	{
		df_results_complete(results);
		return;
	}
	df_modify_single_ctx* ctx = (df_modify_single_ctx*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_modify_single_ctx));
	if (ctx == NULL)
	{
		df_results_complete(results);
		return;
	}
	df_metadata_edits_init(&ctx->edits);
	if (add_rating)
	{
		ctx->edits.has_rating = true;
		ctx->edits.rating = r;
	}
	else
	{
		ctx->edits.remove_rating = true;
	}
	modify_single_submit(self, results, DF_ICON_STAR, title, items, ctx, &ctx->edits);
}

typedef struct df_batch_modify_msg
{
	df_ui_parcel parcel;
	df_view_state* state;
	df_results results; /* the batch's own copy: its hold retained until the UI hand-back */
	df_item_set items;
	df_batch_edit_spec spec;
	df_array written; /* dd_string (interned) */
	df_array skipped; /* dd_string (interned) */
	bool aborted;
	df_item_edits edits;
	char err_message[DF_MESSAGE_CAP];
} df_batch_modify_msg;

static void batch_modify_msg_release(void* block)
{
	df_batch_modify_msg* msg = (df_batch_modify_msg*)block;
	df_results_release(&msg->results);
	df_item_set_free(&msg->items);
	df_array_free(&msg->written);
	df_array_free(&msg->skipped);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_batch_modify_msg));
}

static void batch_modify_ui(df_ui_parcel* parcel)
{
	df_batch_modify_msg* msg = (df_batch_modify_msg*)parcel;
	df_view_state* s = msg->state;

	if (msg->written.count > 0)
	{
		const dd_view_string written_view = {(const dd_string*)msg->written.p, msg->written.count};
		df_view_state_record_change(s, msg->spec.change_icon,
		                            df_text_of(dd_view_of(msg->spec.change_title, sizeof msg->spec.change_title)),
		                            written_view);
		df_item_set written_items;
		df_item_set_init(&written_items);
		for (size_t i = 0; i < df_item_set_count(&msg->items); ++i)
		{
			const df_item* item = df_item_set_at(&msg->items, i);
			char pbuf[DF_PATH_CAP];
			const dd_string path = df_item_path(item, dd_slice_of(pbuf, sizeof pbuf));
			for (size_t j = 0; j < msg->written.count; ++j)
			{
				const dd_string w = *(const dd_string*)df_array_at(&msg->written, j);
				if (df_text_ieq(path, w))
				{
					(void)df_item_set_add(&written_items, item);
					break;
				}
			}
		}
		df_index_state_queue_scan_modified_items(s->item_index, &written_items, true);
		df_item_set_free(&written_items);
	}

	if (msg->spec.finished != NULL)
	{
		msg->spec.finished(msg->spec.ctx, (dd_view_string){(const dd_string*)msg->written.p, msg->written.count},
		                   (dd_view_string){(const dd_string*)msg->skipped.p, msg->skipped.count});
	}

	if (!msg->aborted)
	{
		df_results_complete(&msg->results);
	}

	batch_modify_msg_release(msg);
}

static void batch_modify_worker(void* block)
{
	df_batch_modify_msg* msg = (df_batch_modify_msg*)block;
	const df_status_sink sink = msg->results.sink;
	df_files ff;
	df_files_init(&ff);
	msg->err_message[0] = '\0';

	for (size_t i = 0; i < df_item_set_count(&msg->items); ++i)
	{
		const df_item* item = df_item_set_at(&msg->items, i);
		char pbuf[DF_PATH_CAP];
		const dd_string path = df_intern(df_item_path(item, dd_slice_of(pbuf, sizeof pbuf)));
		const dd_string name = sys_path_file_name(path);
		const df_item_metadata* md = df_item_metadata_of(item);
		const dd_string xmp_name = md != NULL ? df_interned_text(md->xmp) : df_cs("");

		if (sink.is_canceled != NULL && sink.is_canceled(sink.ctx))
		{
			if (sink.end_item != NULL)
			{
				sink.end_item(sink.ctx, name, DF_ITEM_CANCEL);
			}
			continue;
		}

		if (sink.start_item != NULL)
		{
			sink.start_item(sink.ctx, name);
		}

		const df_item_status review = msg->spec.check_review != NULL
		                                  ? msg->spec.check_review(msg->spec.ctx, &ff, path, xmp_name)
		                                  : DF_ITEM_SUCCESS;
		if (review != DF_ITEM_SUCCESS)
		{
			if (sink.end_item != NULL)
			{
				sink.end_item(sink.ctx, name, review);
			}
			if (review != DF_ITEM_IGNORE)
			{
				break;
			}
			dd_string* slot = (dd_string*)df_array_push(&msg->skipped);
			if (slot != NULL)
			{
				*slot = path;
			}
			continue;
		}

		df_item_edits* edits = &msg->edits;
		df_item_edits_init(edits);
		if (msg->spec.make_edits == NULL || !msg->spec.make_edits(msg->spec.ctx, path, edits))
		{
			df_item_edits_free(edits);
			/* A reviewed item has a planned edit. Failure to prepare it is not a no-op. */
			const bool reviewed = msg->spec.check_review != NULL;
			if (sink.end_item != NULL)
			{
				sink.end_item(sink.ctx, name, reviewed ? DF_ITEM_FAIL : DF_ITEM_SUCCESS);
			}
			if (reviewed)
			{
				break;
			}
			dd_string* slot = (dd_string*)df_array_push(&msg->skipped);
			if (slot != NULL)
			{
				*slot = path;
			}
			continue;
		}

		const df_file_update_result res = df_files_update_in_place(&ff, path, &edits->metadata, &edits->image,
		                                                           &msg->spec.encode_params, false, xmp_name, NULL);
		df_item_edits_free(edits);

		if (sink.end_item != NULL)
		{
			const df_item_status ist = res.op.code == DF_FILE_OP_OK
			                               ? DF_ITEM_SUCCESS
			                               : (res.op.code == DF_FILE_OP_CANCELLED ? DF_ITEM_CANCEL : DF_ITEM_FAIL);
			sink.end_item(sink.ctx, name, ist);
		}

		if (df_file_op_result_success(&res.op))
		{
			dd_string* slot = (dd_string*)df_array_push(&msg->written);
			if (slot != NULL)
			{
				*slot = path;
			}
		}
		else
		{
			(void)df_text_copy(dd_slice_of((uint8_t*)msg->err_message, sizeof msg->err_message),
			                   df_cs(res.op.error_message));
			/* A failed write, unlike a confirmed change since review, remains eligible for retry. */
			break;
		}
	}

	df_files_free(&ff);

	if (msg->err_message[0] != '\0')
	{
		msg->aborted = true;
		if (sink.abort != NULL)
		{
			sink.abort(sink.ctx, df_cs(msg->err_message));
		}
		if (sink.show_errors != NULL)
		{
			sink.show_errors(sink.ctx);
		}
	}

	/* The UI must finish the edit and release any detached file handles even if the mailbox is full. */
	df_ui_post_parcel(&msg->parcel, batch_modify_ui);
}

/* Reports a batch that never started. results first: spec.finished may let go of what owns results' sink. */
static void batch_modify_refused(const df_results* results, const df_batch_edit_spec* spec, dd_string error)
{
	if (results != NULL && error.len > 0 && results->sink.abort != NULL)
	{
		results->sink.abort(results->sink.ctx, error);
	}
	else
	{
		df_results_complete(results);
	}
	if (spec->finished != NULL)
	{
		spec->finished(spec->ctx, (dd_view_string){NULL, 0}, (dd_view_string){NULL, 0});
	}
}

void df_view_state_modify_items_batch(df_view_state* self, const df_results* results,
                                      const df_item_set* items_to_modify, const df_batch_edit_spec* spec)
{
	if (self == NULL || items_to_modify == NULL || spec == NULL)
	{
		if (spec != NULL)
		{
			batch_modify_refused(results, spec, df_string_empty());
		}
		else
		{
			df_results_complete(results);
		}
		return;
	}

	const df_process_result check = df_view_state_can_process_items_and_mark_errors(self, items_to_modify,
	                                                                                spec->process_type);
	if (check.code != DF_PROCESS_RESULT_OK)
	{
		char msg_buf[DF_MESSAGE_CAP];
		const dd_string err = df_process_result_to_string(&check, dd_slice_of((uint8_t*)msg_buf, sizeof msg_buf));
		batch_modify_refused(results, spec, err);
		return;
	}

	df_batch_modify_msg* msg = (df_batch_modify_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_batch_modify_msg));
	if (msg == NULL)
	{
		batch_modify_refused(results, spec, dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(msg, 0, sizeof *msg);
	msg->state = self;
	df_item_set_init(&msg->items);
	msg->spec = *spec;
	df_array_init(&msg->written, sizeof(dd_string));
	df_array_init(&msg->skipped, sizeof(dd_string));
	dd_status status = df_item_set_copy(&msg->items, items_to_modify);
	if (status == DD_OK)
	{
		status = df_array_reserve(&msg->written, df_item_set_count(&msg->items));
	}
	if (status == DD_OK && spec->check_review != NULL)
	{
		status = df_array_reserve(&msg->skipped, df_item_set_count(&msg->items));
	}
	if (status != DD_OK)
	{
		batch_modify_msg_release(msg);
		batch_modify_refused(results, spec, dd_status_name(status));
		return;
	}
	msg->results = df_results_retain(results);

	status = df_async_post_owned(DF_QUEUE_WORK, batch_modify_worker, msg, batch_modify_msg_release);
	if (status != DD_OK)
	{
		batch_modify_refused(results, spec, dd_status_name(status));
	}
}

/* ---- Texture state, samplers, and badges --------------------------------------------------------------------- */

/* Removes the texture an owned ref names, where there is a table, and forgets the ref. */
static void texture_state_drop(draw_textures* textures, draw_texture_ref* ref)
{
	if (textures != NULL && ref->generation != 0)
	{
		draw_textures_remove(textures, *ref);
	}
	*ref = (draw_texture_ref){0, 0};
}

/* Removes every texture the state put, and forgets the copies of their refs it only borrows. */
static void texture_state_drop_textures(df_texture_state* self, draw_textures* textures)
{
	texture_state_drop(textures, &self->tex);
	texture_state_drop(textures, &self->vid_tex);
	texture_state_drop(textures, &self->zoom_texture);
	texture_state_drop(textures, &self->panorama_tex);
	texture_state_drop(textures, &self->panorama_gpu_tex);
	self->last_draw_tex = (draw_texture_ref){0, 0};
	self->fade_out_tex = (draw_texture_ref){0, 0};
}

/* The last release, on the UI thread while the window runs (df_shared_release hands a worker's to it), so the state's
   textures leave the window's table with it. */
static void texture_state_release_cb(df_shared* s)
{
	df_texture_state* ts = (df_texture_state*)s;
	df_texture_state_cancel_pending_decode(ts);
	texture_state_drop_textures(ts, df_ui_textures());
	df_file_load_result_free(&ts->loaded);
	if (ts->staged_surface != NULL)
	{
		df_image_release(ts->staged_surface);
	}
	if (ts->retained_surface != NULL)
	{
		df_image_release(ts->retained_surface);
	}
	if (ts->zoom_staged_surface != NULL)
	{
		df_image_release(ts->zoom_staged_surface);
	}
	if (ts->panorama_source != NULL)
	{
		df_image_release(ts->panorama_source);
	}
	if (ts->panorama_gpu_source != NULL)
	{
		df_image_release(ts->panorama_gpu_source);
	}
	if (ts->panorama_surface != NULL)
	{
		df_image_release(ts->panorama_surface);
	}
	if (ts->panorama_projection != NULL && ts->panorama_alloc != NULL)
	{
		draw_panorama_source_destroy(ts->panorama_projection, ts->panorama_alloc);
	}
}

df_texture_state* df_texture_state_create(const df_item* item)
{
	df_texture_state* ts = (df_texture_state*)df_shared_alloc(sizeof(df_texture_state), DF_SHARED_TEXTURE_STATE,
	                                                          texture_state_release_cb);
	if (ts == NULL)
	{
		return NULL;
	}
	df_file_load_result_init(&ts->loaded);
	ts->display_alpha = 1.0f;
	ts->display_alpha_start = 1.0f;
	ts->display_alpha_target = 1.0f;
	ts->tex_invalid = true;

	if (item != NULL)
	{
		const df_encoded_image* thumb = df_item_thumbnail(item);
		if (thumb != NULL)
		{
			ts->loaded.i = df_encoded_image_retain(thumb);
			ts->loaded.success = !df_file_load_result_is_empty(&ts->loaded);
			ts->is_placeholder = ts->loaded.success;
		}
		const df_item_metadata* md = df_item_metadata_of(item);
		if (md != NULL)
		{
			ts->display_dimensions = (ld_size){md->width, md->height};
			ts->display_orientation = (dd_orientation)md->orientation;
			ts->display_geometry_known = ts->display_dimensions.width > 0 && ts->display_dimensions.height > 0;
		}
		ts->is_photo = df_file_type_has_trait(item->ft, DF_FILE_TRAIT_BITMAP);
		ts->is_raw = df_file_type_has_trait(item->ft, DF_FILE_TRAIT_RAW);
		if ((ts->display_dimensions.width <= 0 || ts->display_dimensions.height <= 0) &&
		    df_encoded_image_is_valid(ts->loaded.i))
		{
			ts->display_dimensions = ts->loaded.i->dimensions;
			ts->display_orientation = ts->loaded.i->orientation;
		}
	}
	return ts;
}

const df_texture_state* df_texture_state_retain(const df_texture_state* self)
{
	if (self == NULL)
	{
		return NULL;
	}
	LD_CHECK(self->shared.kind == DF_SHARED_TEXTURE_STATE);
	return (const df_texture_state*)df_shared_retain(&self->shared);
}

void df_texture_state_release(const df_texture_state* self)
{
	if (self != NULL)
	{
		LD_CHECK(self->shared.kind == DF_SHARED_TEXTURE_STATE);
		df_shared_release(&self->shared);
	}
}

static df_texture_source_version item_source_version(const df_item* item)
{
	df_texture_source_version v = {0, 0};
	if (item != NULL)
	{
		v.file = item->modified;
	}
	return v;
}

/* Only the UI advances generations. A worker can leave a retry flag for the current claim, but never its result. */
static sys_mutex g_texture_delivery_lock;

static uint64_t texture_next_generation(uint64_t* generation, bool* refused)
{
	sys_mutex_lock_exclusive(&g_texture_delivery_lock);
	const uint64_t next = ++*generation;
	*refused = false;
	sys_mutex_unlock_exclusive(&g_texture_delivery_lock);
	return next;
}

static void texture_note_delivery_refusal(const uint64_t* generation, bool* refused, uint64_t job_generation)
{
	sys_mutex_lock_exclusive(&g_texture_delivery_lock);
	if (*generation == job_generation)
	{
		*refused = true;
	}
	sys_mutex_unlock_exclusive(&g_texture_delivery_lock);
}

static bool texture_take_delivery_refusal(bool* refused)
{
	sys_mutex_lock_exclusive(&g_texture_delivery_lock);
	const bool pending = *refused;
	*refused = false;
	sys_mutex_unlock_exclusive(&g_texture_delivery_lock);
	return pending;
}

typedef struct df_tex_load_msg
{
	df_texture_state* ts; /* retained */
	dd_string path;       /* interned */
	uint64_t generation;
	bool raw;
	df_file_load_result loaded;
} df_tex_load_msg;

/* The newest RAW read: DF_QUEUE_LOAD_RAW keeps only its newest task, so the read it carries waits here, where a newer
   read replaces and frees it. */
static df_latest g_raw_load;

/* The read's end, delivered or dropped: it lets go of the loading hold its post took, too. */
static void tex_load_msg_free(void* block)
{
	df_tex_load_msg* msg = (df_tex_load_msg*)block;
	df_file_load_result_free(&msg->loaded);
	df_loading_media_release();
	df_texture_state_release(msg->ts);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_tex_load_msg));
}

static void tex_load_delivery_refused(void* block)
{
	df_tex_load_msg* msg = (df_tex_load_msg*)block;
	if (!msg->raw)
	{
		texture_note_delivery_refusal(&msg->ts->load_generation, &msg->ts->load_delivery_refused, msg->generation);
	}
	tex_load_msg_free(msg);
}

static void tex_load_ui(void* block)
{
	df_tex_load_msg* msg = (df_tex_load_msg*)block;
	df_texture_state_complete_load(msg->ts, &msg->loaded, msg->generation, msg->raw);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_IMAGE_COMPARE |
	                         DF_VIEW_INVALID_COMMAND_STATE);
	tex_load_msg_free(msg);
}

static void tex_load_run(df_tex_load_msg* msg)
{
	if (msg->raw)
	{
		sys_atomic_add_u32(&msg->ts->preview_rendering, 1);
	}
	df_files loader;
	/* Without its codecs nothing is read, and the empty result is a failed read, which the UI asks again for. */
	if (df_files_init(&loader) == DD_OK)
	{
		msg->loaded = df_files_load(&loader, msg->path, !msg->raw, DF_DECODE_INTENT_DISPLAY);
		df_files_free(&loader);
	}
	if (msg->raw)
	{
		sys_atomic_add_u32(&msg->ts->preview_rendering, UINT32_MAX);
	}

	(void)df_ui_post_owned(tex_load_ui, msg, tex_load_delivery_refused);
}

static void tex_load_worker(void* block)
{
	tex_load_run((df_tex_load_msg*)block);
}

static void tex_load_raw_worker(dd_view_u8 payload)
{
	(void)payload;
	df_tex_load_msg* msg = (df_tex_load_msg*)df_latest_take(&g_raw_load);
	if (msg != NULL)
	{
		tex_load_run(msg);
	}
}

void df_texture_state_clear_pending_raw(void)
{
	df_latest_clear(&g_raw_load, tex_load_msg_free);
}

/* A refused read does not spend a file-failure attempt. */
static void texture_load_not_started(df_texture_state* self)
{
	self->photo_loaded = false;
	self->load_retry_pending = true;
}

void df_texture_state_load_image(df_texture_state* self, const df_item* item)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || item == NULL)
	{
		return;
	}
	char pbuf[DF_PATH_CAP];
	const dd_string path = df_intern(df_item_path(item, dd_slice_of(pbuf, sizeof pbuf)));
	if (!df_text_ieq(self->path, path))
	{
		self->load_retry_count = 0;
	}
	self->photo_loaded = true;
	self->load_retry_pending = false;
	self->photo_version = item_source_version(item);
	self->path = path;
	const uint64_t generation = texture_next_generation(&self->load_generation, &self->load_delivery_refused);

	df_tex_load_msg* msg = (df_tex_load_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_tex_load_msg));
	if (msg == NULL)
	{
		texture_load_not_started(self);
		return;
	}
	memset(msg, 0, sizeof *msg);
	df_file_load_result_init(&msg->loaded);
	(void)df_texture_state_retain(self);
	msg->ts = self;
	msg->path = path;
	msg->generation = generation;
	msg->raw = false;
	df_loading_media_hold();

	/* Refused, the read is released with the hold. */
	if (df_async_post_owned(DF_QUEUE_LOAD, tex_load_worker, msg, tex_load_msg_free) != DD_OK)
	{
		texture_load_not_started(self);
	}
}

void df_texture_state_load_raw(df_texture_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL)
	{
		return;
	}
	const uint64_t generation = texture_next_generation(&self->load_generation, &self->load_delivery_refused);
	df_tex_load_msg* msg = (df_tex_load_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_tex_load_msg));
	if (msg == NULL)
	{
		return;
	}
	memset(msg, 0, sizeof *msg);
	df_file_load_result_init(&msg->loaded);
	(void)df_texture_state_retain(self);
	msg->ts = self;
	msg->path = self->path;
	msg->generation = generation;
	msg->raw = true;
	df_loading_media_hold();

	/* On failure the read is freed; the photo stays as loaded. */
	(void)df_async_post_latest(DF_QUEUE_LOAD_RAW, &g_raw_load, msg, tex_load_msg_free, tex_load_raw_worker,
	                           (dd_view_u8){NULL, 0});
}

void df_texture_state_seed_placeholder(df_texture_state* self, const df_item* item)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || item == NULL || self->tex.generation != 0 || self->staged_surface != NULL ||
	    self->display_problem != DF_DISPLAY_PROBLEM_NONE)
	{
		return;
	}
	const df_image* s = df_item_thumbnail_surface(item);
	if (s != NULL && s->pixels.pixels != NULL && s->pixels.width > 0 && s->pixels.height > 0)
	{
		self->staged_surface = df_image_retain(s);
		self->is_placeholder = true;
	}
}

void df_texture_state_complete_load(df_texture_state* self, df_file_load_result* loaded, uint64_t generation, bool raw)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || loaded == NULL || generation != self->load_generation)
	{
		return;
	}
	if (loaded->success)
	{
		if (raw)
		{
			self->display_geometry_known = false;
		}
		df_texture_state_update_loaded(self, loaded);
		return;
	}

	df_display_problem problem = DF_DISPLAY_PROBLEM_TOO_LARGE;
	if (loaded->reason != DF_LOAD_FAILURE_TOO_LARGE)
	{
		if (raw)
		{
			return;
		}
		self->photo_loaded = false;
		self->load_retry_count += 1;
		self->load_retry_pending = self->load_retry_count < 3;
		if (self->load_retry_pending)
		{
			return;
		}
		problem = DF_DISPLAY_PROBLEM_FAILED;
	}

	df_texture_state_cancel_pending_decode(self);
	texture_next_generation(&self->decode_generation, &self->decode_delivery_refused);
	self->display_problem = problem;
	self->load_retry_pending = false;
	df_file_load_result_clear(&self->loaded);
	if (self->staged_surface != NULL)
	{
		df_image_release(self->staged_surface);
		self->staged_surface = NULL;
	}
	if (self->retained_surface != NULL)
	{
		df_image_release(self->retained_surface);
		self->retained_surface = NULL;
	}
	if (self->zoom_staged_surface != NULL)
	{
		df_image_release(self->zoom_staged_surface);
		self->zoom_staged_surface = NULL;
	}
	/* A terminal failure must not leave the thumbnail looking like the decoded image. */
	draw_textures* textures = df_ui_textures();
	texture_state_drop(textures, &self->tex);
	texture_state_drop(textures, &self->zoom_texture);

	if (loaded->source_dimensions.width > 0 && loaded->source_dimensions.height > 0)
	{
		self->display_dimensions = loaded->source_dimensions;
		self->display_geometry_known = true;
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
}

void df_texture_state_free_graphics_resources(df_texture_state* self, draw_textures* textures)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL)
	{
		return;
	}
	texture_state_drop_textures(self, textures);
	if (self->panorama_gpu_source != NULL)
	{
		df_image_release(self->panorama_gpu_source);
		self->panorama_gpu_source = NULL;
	}
	self->panorama_rendered = false;
	self->tex_invalid = true;
	self->display_alpha = 1.0f;
	self->display_alpha_start = 1.0f;
	self->display_alpha_target = 1.0f;
}

void df_texture_state_release_decoded_surfaces(df_texture_state* self, draw_textures* textures)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL)
	{
		return;
	}
	df_texture_state_cancel_pending_decode(self);
	texture_next_generation(&self->decode_generation, &self->decode_delivery_refused);

	if (self->staged_surface != NULL)
	{
		df_image_release(self->staged_surface);
		self->staged_surface = NULL;
	}
	if (self->retained_surface != NULL)
	{
		df_image_release(self->retained_surface);
		self->retained_surface = NULL;
	}
	if (self->zoom_staged_surface != NULL)
	{
		df_image_release(self->zoom_staged_surface);
		self->zoom_staged_surface = NULL;
	}
	self->zoom_version = (df_texture_source_version){0, 0};

	if (self->panorama_projection != NULL && self->panorama_alloc != NULL)
	{
		draw_panorama_source_destroy(self->panorama_projection, self->panorama_alloc);
		self->panorama_projection = NULL;
	}
	if (self->panorama_source != NULL)
	{
		df_image_release(self->panorama_source);
		self->panorama_source = NULL;
	}
	if (self->panorama_surface != NULL)
	{
		df_image_release(self->panorama_surface);
		self->panorama_surface = NULL;
	}

	df_texture_state_free_graphics_resources(self, textures);
}

void df_texture_state_cancel_pending_decode(df_texture_state* self)
{
	if (self != NULL)
	{
		(void)df_cancel_begin(&self->decode_cancel);
	}
}

static void texture_decode_not_started(df_texture_state* self)
{
	self->tex_invalid = true;
	if (!df_app_is_closing())
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
	}
}

void df_texture_state_refresh(df_texture_state* self, const df_item* item)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL)
	{
		return;
	}
	df_texture_state_seed_placeholder(self, item);

	if (self->is_photo)
	{
		if (texture_take_delivery_refusal(&self->load_delivery_refused))
		{
			texture_load_not_started(self);
		}
		const df_texture_source_version iv = item_source_version(item);
		bool out_of_date = item != NULL && !df_texture_source_version_eq(self->photo_version, iv);

		if (out_of_date && self->retain_visuals_on_modify)
		{
			self->retain_visuals_on_modify = false;
			self->photo_version = iv;
			out_of_date = false;
		}

		const bool reload = self->photo_loaded && out_of_date;
		const ld_size loaded_dims = df_file_load_result_dimensions(&self->loaded);
		const bool first_load_needed = self->load_retry_count == 0 &&
		                               (df_texture_state_decode_extent(self).width > loaded_dims.width || out_of_date);
		const bool load_needed = !self->photo_loaded && (self->load_retry_pending || first_load_needed || out_of_date);

		if (load_needed || reload)
		{
			if (out_of_date)
			{
				self->load_retry_count = 0;
				self->display_geometry_known = false;
			}
			df_texture_state_load_image(self, item);
		}
	}
	/* The selected texture's periodic refresh can request a draw even when the worker could not wake the UI. */
	if (texture_take_delivery_refusal(&self->decode_delivery_refused))
	{
		texture_decode_not_started(self);
	}
}

void df_texture_state_mark_visuals_current(df_texture_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self != NULL)
	{
		self->retain_visuals_on_modify = true;
	}
}

void df_texture_state_publish_written_image(df_texture_state* self, dd_string path, df_file_load_result* loaded,
                                            int64_t modified)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || loaded == NULL || !loaded->success || !df_text_ieq(self->path, path))
	{
		return;
	}
	texture_next_generation(&self->load_generation, &self->load_delivery_refused);
	self->photo_loaded = true;
	self->retain_visuals_on_modify = false;
	self->photo_version = (df_texture_source_version){modified != 0 ? modified : sys_utc_now(), 0};
	self->display_geometry_known = false;
	df_texture_state_update_loaded(self, loaded);
}

void df_texture_state_update_loaded(df_texture_state* self, df_file_load_result* loaded)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || loaded == NULL)
	{
		return;
	}
	texture_next_generation(&self->decode_generation, &self->decode_delivery_refused);
	df_file_load_result_free(&self->loaded);
	self->loaded = *loaded;
	df_file_load_result_init(loaded);
	if (self->retained_surface != NULL)
	{
		df_image_release(self->retained_surface);
		self->retained_surface = NULL;
	}
	self->load_retry_count = 0;
	self->load_retry_pending = false;
	self->is_placeholder = false;
	texture_state_drop(df_ui_textures(), &self->zoom_texture);
	if (self->zoom_staged_surface != NULL)
	{
		df_image_release(self->zoom_staged_surface);
		self->zoom_staged_surface = NULL;
	}
	self->display_problem = DF_DISPLAY_PROBLEM_NONE;
	if (!self->display_geometry_known)
	{
		self->display_dimensions = df_file_load_result_dimensions(&self->loaded);
		self->display_orientation = df_file_load_result_orientation(&self->loaded);
		self->display_geometry_known = self->display_dimensions.width > 0 && self->display_dimensions.height > 0;
	}
	self->tex_invalid = true;

	if (self->loaded.is_preview && !df_setting()->raw_preview)
	{
		df_texture_state_load_raw(self);
	}
	df_texture_state_update_decode(self);
}

typedef struct df_tex_decode_msg
{
	df_texture_state* ts; /* retained */
	df_file_load_result loaded;
	const df_image* retained; /* retained */
	const df_image* surface;  /* retained */
	const df_image* zoom;     /* retained */
	ld_size scale_hint;
	uint64_t generation;
	uint32_t cancel_gen;
	bool placeholder;
	bool can_reuse;
	bool can_use_yuv;
	bool wants_packed;
} df_tex_decode_msg;

/* The decode's end, delivered or dropped: it lets go of the loading hold its post took, too. */
static void tex_decode_msg_release(void* block)
{
	df_tex_decode_msg* msg = (df_tex_decode_msg*)block;
	df_loading_media_release();
	if (msg->surface != NULL)
	{
		df_image_release(msg->surface);
	}
	if (msg->zoom != NULL)
	{
		df_image_release(msg->zoom);
	}
	if (msg->retained != NULL)
	{
		df_image_release(msg->retained);
	}
	df_file_load_result_free(&msg->loaded);
	df_texture_state_release(msg->ts);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_tex_decode_msg));
}

static void tex_decode_delivery_refused(void* block)
{
	df_tex_decode_msg* msg = (df_tex_decode_msg*)block;
	texture_note_delivery_refusal(&msg->ts->decode_generation, &msg->ts->decode_delivery_refused, msg->generation);
	tex_decode_msg_release(msg);
}

static void tex_decode_ui(void* block)
{
	df_tex_decode_msg* msg = (df_tex_decode_msg*)block;
	df_texture_state* t = msg->ts;
	if (msg->generation == t->decode_generation && msg->placeholder == t->is_placeholder)
	{
		if (msg->surface != NULL)
		{
			df_texture_state_update_surface(t, msg->surface);
			if (!msg->can_reuse)
			{
				const bool held_valid = t->retained_surface != NULL;
				const bool keeps_format = !msg->wants_packed || !held_valid ||
				                          draw_pixel_is_packed(t->retained_surface->pixels.format);
				const size_t new_bytes = (size_t)msg->surface->pixels.stride * (size_t)msg->surface->pixels.height;
				const size_t held_bytes = held_valid ? (size_t)t->retained_surface->pixels.stride *
				                                           (size_t)t->retained_surface->pixels.height
				                                     : 0u;
				if (!held_valid || !keeps_format || new_bytes >= held_bytes)
				{
					if (t->retained_surface != NULL)
					{
						df_image_release(t->retained_surface);
					}
					t->retained_surface = df_image_retain(msg->surface);
				}
			}
		}
		else
		{
			t->display_problem = DF_DISPLAY_PROBLEM_FAILED;
		}
		if (msg->zoom != NULL)
		{
			if (t->zoom_staged_surface != NULL)
			{
				df_image_release(t->zoom_staged_surface);
			}
			t->zoom_staged_surface = df_image_retain(msg->zoom);
			texture_state_drop(df_ui_textures(), &t->zoom_texture);
		}
		df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_VIEW_LAYOUT |
		                         DF_VIEW_INVALID_VIEW_REDRAW);
	}
	else if (msg->placeholder && msg->surface != NULL && t->tex.generation == 0 && t->staged_surface == NULL)
	{
		df_texture_state_update_surface(t, msg->surface);
		df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_VIEW_REDRAW);
	}

	tex_decode_msg_release(msg);
}

static void tex_decode_worker(void* block)
{
	df_tex_decode_msg* msg = (df_tex_decode_msg*)block;
	if (!df_cancelled(&msg->ts->decode_cancel, msg->cancel_gen))
	{
		const bool can_reuse = msg->retained != NULL && msg->retained->pixels.width >= msg->scale_hint.width &&
		                       msg->retained->pixels.height >= msg->scale_hint.height &&
		                       (!msg->wants_packed || draw_pixel_is_packed(msg->retained->pixels.format));
		msg->can_reuse = can_reuse;
		if (can_reuse)
		{
			df_files ff;
			if (df_files_init(&ff) == DD_OK)
			{
				msg->surface = df_files_fit_within(&ff, msg->retained, msg->scale_hint);
				df_files_free(&ff);
			}
		}
		else
		{
			msg->surface = df_file_load_result_to_surface(&msg->loaded, msg->scale_hint, msg->can_use_yuv,
			                                              &msg->ts->decode_cancel, msg->cancel_gen,
			                                              DF_DECODE_INTENT_DISPLAY);
		}
		if (msg->surface != NULL)
		{
			df_files ff;
			if (df_files_init(&ff) == DD_OK)
			{
				msg->zoom = df_files_fit_within(&ff, msg->surface,
				                                (ld_size){DF_ZOOM_NAVIGATOR_SURFACE_EXTENT,
				                                          DF_ZOOM_NAVIGATOR_SURFACE_EXTENT});
				df_files_free(&ff);
			}
		}
	}

	(void)df_ui_post_owned(tex_decode_ui, msg, tex_decode_delivery_refused);
}

void df_texture_state_update_decode(df_texture_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL)
	{
		return;
	}
	if (texture_take_delivery_refusal(&self->decode_delivery_refused))
	{
		self->tex_invalid = true;
	}
	const ld_size extent = df_texture_state_decode_extent(self);
	if (extent.width <= 0 || extent.height <= 0)
	{
		return;
	}
	const ld_size scale_hint = df_texture_state_calc_scale_hint(self);
	const bool wants_packed = self->panorama.active;
	if ((self->tex_invalid || self->loading_scale_hint.width != scale_hint.width ||
	     self->loading_scale_hint.height != scale_hint.height || self->loading_packed != wants_packed) &&
	    !df_file_load_result_is_empty(&self->loaded))
	{
		df_texture_state_cancel_pending_decode(self);
		self->loading_scale_hint = scale_hint;
		self->loading_packed = wants_packed;
		self->tex_invalid = false;

		if (df_encoded_image_is_valid(self->loaded.i) &&
		    df_files_estimate_decode_bytes_image(self->loaded.i, scale_hint) > df_render_max_decode_bytes())
		{
			self->display_problem = DF_DISPLAY_PROBLEM_TOO_LARGE;
			return;
		}

		self->display_problem = DF_DISPLAY_PROBLEM_NONE;
		df_tex_decode_msg* msg = (df_tex_decode_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_tex_decode_msg));
		if (msg == NULL)
		{
			texture_decode_not_started(self);
			return;
		}
		memset(msg, 0, sizeof *msg);
		df_file_load_result_init(&msg->loaded);
		if (df_file_load_result_copy(&msg->loaded, &self->loaded) != DD_OK)
		{
			df_file_load_result_free(&msg->loaded);
			df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_tex_decode_msg));
			texture_decode_not_started(self);
			return;
		}
		(void)df_texture_state_retain(self);
		msg->ts = self;
		msg->retained = self->retained_surface != NULL ? df_image_retain(self->retained_surface) : NULL;
		msg->scale_hint = scale_hint;
		msg->generation = texture_next_generation(&self->decode_generation, &self->decode_delivery_refused);
		msg->cancel_gen = df_cancel_begin(&self->decode_cancel);
		msg->placeholder = self->is_placeholder;
		msg->wants_packed = wants_packed;
		msg->can_use_yuv = false;
		df_loading_media_hold();

		const df_queue q = msg->placeholder ? DF_QUEUE_RENDER : DF_QUEUE_RENDER_DISPLAY;
		/* Refused, the decode is released with the hold. */
		if (df_async_post_owned(q, tex_decode_worker, msg, tex_decode_msg_release) != DD_OK)
		{
			texture_decode_not_started(self);
		}
	}
}

void df_texture_state_update_surface(df_texture_state* self, const df_image* staged_surface)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || staged_surface == NULL)
	{
		return;
	}
	/* A fitted decode is not a new source size. */
	if ((!self->is_photo || !self->display_geometry_known) &&
	    (self->display_dimensions.width != staged_surface->pixels.width ||
	     self->display_dimensions.height != staged_surface->pixels.height ||
	     self->display_orientation != staged_surface->orientation))
	{
		self->display_dimensions = (ld_size){staged_surface->pixels.width, staged_surface->pixels.height};
		self->display_orientation = staged_surface->orientation;
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT);
	}
	/* The still replaces the video frame, whose copy goes with it. */
	texture_state_drop(df_ui_textures(), &self->vid_tex);
	if (self->staged_surface != NULL)
	{
		df_image_release(self->staged_surface);
	}
	self->staged_surface = df_image_retain(staged_surface);
	self->display_problem = DF_DISPLAY_PROBLEM_NONE;
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
}

static ld_size clamp_to_texture_budget(ld_size target)
{
	const int64_t max_pixels = (int64_t)(DF_MAX_TEXTURE_BYTES / 4u);
	const int64_t pixel_count = (int64_t)target.width * (int64_t)target.height;
	if (pixel_count > max_pixels)
	{
		const double scale = sqrt((double)max_pixels / (double)pixel_count);
		target.width = df_max_i32(1, (int32_t)llround((double)target.width * scale));
		target.height = df_max_i32(1, (int32_t)llround((double)target.height * scale));
	}
	const int32_t max_dim = DF_MAX_TEXTURE_DIMENSION;
	const int32_t longest = df_max_i32(target.width, target.height);
	if (longest > max_dim)
	{
		const double scale = (double)max_dim / (double)longest;
		target.width = df_clamp_i32((int32_t)llround((double)target.width * scale), 1, max_dim);
		target.height = df_clamp_i32((int32_t)llround((double)target.height * scale), 1, max_dim);
	}
	return target;
}

ld_size df_texture_state_calc_scale_hint(const df_texture_state* self)
{
	ld_size dims = df_file_load_result_dimensions(&self->loaded);
	const dd_orientation orient = df_file_load_result_orientation(&self->loaded);
	if (df_setting()->show_rotated && dd_orientation_swaps_axes(orient))
	{
		const int32_t t = dims.width;
		dims.width = dims.height;
		dims.height = t;
	}

	const ld_size ext = df_texture_state_decode_extent(self);
	if (self->panorama.active && df_panorama_geometry_is_valid(&self->panorama.geometry))
	{
		const double fov = self->panorama.view.fov > 0.01 ? self->panorama.view.fov : 0.01;
		const double full_w = (double)ext.width * 2.0 * 3.14159265358979323846 / fov;
		const double wanted = full_w / (double)df_max_i32(1, self->panorama.geometry.full_width) < 1.0
		                          ? full_w / (double)df_max_i32(1, self->panorama.geometry.full_width)
		                          : 1.0;
		const ld_size target = {df_max_i32(1, (int32_t)llround((double)dims.width * wanted)),
		                        df_max_i32(1, (int32_t)llround((double)dims.height * wanted))};
		return clamp_to_texture_budget(target);
	}

	const int32_t scale = draw_calc_scale_down_factor(dims, ext);
	const ld_size target = scale < 2 ? dims : (ld_size){dims.width / scale, dims.height / scale};
	return clamp_to_texture_budget(target);
}

bool df_texture_state_prepare_picture(df_texture_state* self, draw_recorder* rc, draw_textures* textures)
{
	(void)rc;
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || textures == NULL)
	{
		return false;
	}
	df_texture_state_update_decode(self);
	if (self->staged_surface != NULL)
	{
		draw_texture_ref tex = {0, 0};
		if (draw_textures_put(textures, dd_image_slice_view(self->staged_surface->pixels), &tex) == DD_OK)
		{
			if (self->tex.generation != 0)
			{
				draw_textures_remove(textures, self->tex);
			}
			self->tex = tex;
			df_texture_state_fade_out(self);
		}
		else
		{
			self->display_problem = DF_DISPLAY_PROBLEM_FAILED;
		}
		df_image_release(self->staged_surface);
		self->staged_surface = NULL;
	}
	return self->vid_tex.generation != 0 || self->tex.generation != 0;
}

void df_texture_state_draw(df_texture_state* self, draw_recorder* rc, draw_textures* textures, ld_point offset,
                           int32_t compare_pos, bool first_texture, bool interactive)
{
	if (self == NULL)
	{
		return;
	}
	df_texture_state_draw_in(self, rc, textures, self->display_bounds, offset, compare_pos, first_texture, interactive);
}

void df_texture_state_draw_in(df_texture_state* self, draw_recorder* rc, draw_textures* textures, ld_rect media_bounds,
                              ld_point offset, int32_t compare_pos, bool first_texture, bool interactive)
{
	(void)compare_pos;
	(void)first_texture;
	if (self == NULL || rc == NULL || textures == NULL)
	{
		return;
	}
	(void)df_texture_state_prepare_picture(self, rc, textures);
	const draw_texture_ref tex = self->vid_tex.generation != 0 ? self->vid_tex : self->tex;
	if (tex.generation == 0)
	{
		return;
	}
	const dd_image_view* view = draw_textures_info(textures, tex);
	if (view == NULL)
	{
		return;
	}
	const ld_size tex_dims = {view->width, view->height};
	const dd_orientation orient = view->orientation;
	const ld_size draw_shape = df_calc_draw_shape(tex_dims, df_texture_state_calc_display_dimensions(self),
	                                              tex.index == self->vid_tex.index &&
	                                                  tex.generation == self->vid_tex.generation);
	const int32_t mb_w = media_bounds.right - media_bounds.left;
	const int32_t mb_h = media_bounds.bottom - media_bounds.top;
	const ld_rectf mb = {(float)media_bounds.left, (float)media_bounds.top, (float)mb_w, (float)mb_h};
	const ld_rectf image_bounds = df_fit_preserving_aspect(mb, (ld_sizef){(float)draw_shape.width,
	                                                                      (float)draw_shape.height});
	const draw_sampler sampler = df_calc_sampler(mb_w > 0 ? (ld_size){mb_w, mb_h} : tex_dims, tex_dims, orient,
	                                             interactive, df_texture_state_is_provisional(self, textures));
	const ld_rectf dst = {image_bounds.x + (float)offset.x, image_bounds.y + (float)offset.y, image_bounds.width,
	                      image_bounds.height};
	const ld_rect dst_rect = {(int32_t)lroundf(dst.x), (int32_t)lroundf(dst.y), (int32_t)lroundf(dst.x + dst.width),
	                          (int32_t)lroundf(dst.y + dst.height)};
	const ld_rect src_rect = {0, 0, tex_dims.width, tex_dims.height};
	draw_list_image(rc, tex, dst_rect, src_rect, 0, self->display_alpha, sampler);
	self->last_draw_tex = tex;
	self->last_draw_source_rect = (ld_rect){0, 0, tex_dims.width, tex_dims.height};
	self->last_drawn_sampler = sampler;
}

void df_texture_state_draw_panorama(df_texture_state* self, draw_recorder* rc, draw_textures* textures, ld_point offset,
                                    const df_panorama_geometry* geometry, const df_panorama_view* view)
{
	if (self == NULL || rc == NULL || textures == NULL || geometry == NULL || view == NULL)
	{
		return;
	}
	self->panorama.active = true;
	self->panorama.geometry = *geometry;
	self->panorama.view = *view;
	df_texture_state_draw_in(self, rc, textures, self->display_bounds, offset, 0, true, true);
}

void df_texture_state_layout(df_texture_state* self, ld_rect bounds, const df_item* item)
{
	LD_CHECK(df_is_ui_thread());
	if (self != NULL)
	{
		self->display_bounds = bounds;
		df_texture_state_refresh(self, item);
	}
}

void df_texture_state_layout_presentation(df_texture_state* self, ld_rect bounds, const df_item* item)
{
	LD_CHECK(df_is_ui_thread());
	if (self != NULL)
	{
		self->presentation_extent = (ld_size){bounds.right - bounds.left, bounds.bottom - bounds.top};
		df_texture_state_refresh(self, item);
	}
}

void df_texture_state_end_presentation(df_texture_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self != NULL)
	{
		self->presentation_extent = (ld_size){0, 0};
	}
}

ld_size df_texture_state_calc_display_dimensions(const df_texture_state* self)
{
	if (self == NULL)
	{
		return (ld_size){0, 0};
	}
	ld_size dims = self->display_dimensions;
	if (df_setting()->show_rotated && dd_orientation_swaps_axes(self->display_orientation))
	{
		const int32_t t = dims.width;
		dims.width = dims.height;
		dims.height = t;
	}
	return dims;
}

bool df_texture_state_is_empty(const df_texture_state* self)
{
	return self == NULL || self->tex.generation == 0;
}

void df_texture_state_fade_out(df_texture_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL)
	{
		return;
	}
	if (self->last_draw_tex.generation == 0)
	{
		self->display_alpha = 1.0f;
		self->display_alpha_start = 1.0f;
		self->display_alpha_target = 1.0f;
		return;
	}
	self->fade_out_tex = self->last_draw_tex;
	self->fade_out_source_rect = self->last_draw_source_rect;
	self->fade_out_sampler = self->last_drawn_sampler;
	self->display_alpha = 0.0f;
	self->display_alpha_start = 0.0f;
	self->display_alpha_target = 1.0f;
}

void df_texture_state_set_display_dimensions(df_texture_state* self, ld_size dims)
{
	if (self != NULL)
	{
		self->display_dimensions = dims;
	}
}

bool df_texture_state_step(df_texture_state* self, float part)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || fabsf(self->display_alpha - self->display_alpha_target) <= 0.001f)
	{
		return false;
	}
	self->display_alpha += (self->display_alpha_target - self->display_alpha) * part;
	if (fabsf(self->display_alpha - self->display_alpha_target) <= 0.01f)
	{
		self->display_alpha = self->display_alpha_target;
	}
	return true;
}

draw_texture_ref df_texture_state_zoom_texture(df_texture_state* self, draw_textures* textures, ld_size extent)
{
	(void)extent;
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || textures == NULL)
	{
		return (draw_texture_ref){0, 0};
	}
	if (self->zoom_texture.generation == 0 || !df_texture_source_version_eq(self->zoom_version, self->photo_version))
	{
		if (self->zoom_staged_surface != NULL)
		{
			draw_texture_ref t = {0, 0};
			if (draw_textures_put(textures, dd_image_slice_view(self->zoom_staged_surface->pixels), &t) == DD_OK)
			{
				texture_state_drop(textures, &self->zoom_texture);
				self->zoom_texture = t;
				self->zoom_version = self->photo_version;
			}
		}
	}
	return self->zoom_texture;
}

bool df_texture_state_has_visual(const df_texture_state* self)
{
	return self != NULL && (self->tex.generation != 0 || self->vid_tex.generation != 0 || self->staged_surface != NULL);
}

bool df_texture_state_is_provisional(const df_texture_state* self, const draw_textures* textures)
{
	(void)textures;
	return self != NULL && (self->is_placeholder || df_texture_state_is_preview(self));
}

size_t df_texture_state_retained_decoded_bytes(const df_texture_state* self)
{
	if (self == NULL)
	{
		return 0;
	}
	size_t bytes = 0;
	if (self->retained_surface != NULL)
	{
		bytes += (size_t)self->retained_surface->pixels.stride * (size_t)self->retained_surface->pixels.height;
	}
	if (self->loaded.s != NULL && self->loaded.s != self->retained_surface)
	{
		bytes += (size_t)self->loaded.s->pixels.stride * (size_t)self->loaded.s->pixels.height;
	}
	return bytes;
}

ld_size df_calc_draw_shape(ld_size oriented_texture_extent, ld_size display_dimensions, bool is_video)
{
	if (!is_video || display_dimensions.width <= 0 || display_dimensions.height <= 0 ||
	    oriented_texture_extent.width <= 0 || oriented_texture_extent.height <= 0)
	{
		return oriented_texture_extent;
	}
	return display_dimensions;
}

draw_sampler df_calc_sampler(ld_size draw_extent, ld_size texture_extent, dd_orientation orientation, bool interactive,
                             bool provisional)
{
	ld_size dims = texture_extent;
	if (df_setting()->show_rotated && dd_orientation_swaps_axes(orientation))
	{
		const int32_t t = dims.width;
		dims.width = dims.height;
		dims.height = t;
	}
	if (dims.width <= 0)
	{
		return DRAW_SAMPLER_BILINEAR;
	}
	const double sx = (double)draw_extent.width / (double)dims.width;
	if (fabs(sx - 1.0) <= 0.002)
	{
		return DRAW_SAMPLER_POINT;
	}
	if (sx > 3.0 && !provisional)
	{
		return DRAW_SAMPLER_POINT;
	}
	if (interactive)
	{
		return DRAW_SAMPLER_BILINEAR;
	}
	return DRAW_SAMPLER_BICUBIC;
}

draw_sampler df_calc_video_sampler(df_sized picture_extent, ld_size texture_extent, dd_orientation orientation,
                                   bool interactive)
{
	ld_size dims = texture_extent;
	if (df_setting()->show_rotated && dd_orientation_swaps_axes(orientation))
	{
		const int32_t t = dims.width;
		dims.width = dims.height;
		dims.height = t;
	}
	if (dims.width <= 0 || dims.height <= 0)
	{
		return DRAW_SAMPLER_BILINEAR;
	}
	if (picture_extent.width < (double)dims.width * 0.75 && picture_extent.height < (double)dims.height * 0.75)
	{
		return DRAW_SAMPLER_BILINEAR;
	}
	const ld_size rounded = {(int32_t)llround(picture_extent.width), (int32_t)llround(picture_extent.height)};
	return df_calc_sampler(rounded, texture_extent, orientation, interactive, false);
}

void df_draw_texture_info(draw_recorder* rc, ld_rect media_bounds, draw_texture_ref tex, dd_image_view tex_view,
                          dd_orientation orientation, draw_sampler sampler, float alpha)
{
	(void)rc;
	(void)media_bounds;
	(void)tex;
	(void)tex_view;
	(void)orientation;
	(void)sampler;
	(void)alpha;
}

void df_draw_rate_label_badge(draw_recorder* dc, dd_string label, int32_t rating, ld_rect logical_bounds, float alpha)
{
	if (dc == NULL)
	{
		return;
	}
	uint32_t clr = 0;
	if (rating == -1)
	{
		clr = DF_COLOR_RATE_REJECTED;
	}
	else if (label.len > 0)
	{
		const df_rate_label_def* def = df_find_rate_label_def(label);
		if (def != NULL)
		{
			clr = def->clr;
		}
	}
	if (clr == 0)
	{
		return;
	}
	const draw_color c = draw_color_with_alpha(draw_color_from_color32(clr), alpha);
	draw_list_fill_rect(dc, logical_bounds, c);
}

void df_draw_pin_badge(draw_recorder* dc, ld_rect logical_bounds, float alpha)
{
	if (dc == NULL)
	{
		return;
	}
	const draw_color c = draw_color_with_alpha(draw_color_from_color32(DF_COLOR_FOR_ACTION), alpha);
	draw_list_fill_rect(dc, logical_bounds, c);
}
