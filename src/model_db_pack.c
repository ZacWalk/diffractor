// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Database property serialization: public metadata and opaque, database-only cache values.

#include "model_db_pack.h"

#include <stdio.h>

enum
{
	DF_ONE_MEG = 1024 * 1024
};

dd_status df_metadata_packer_init(df_metadata_packer* self)
{
	df_array_init(&self->data, sizeof(uint8_t));
	return df_metadata_packer_reset_to_header(self);
}

void df_metadata_packer_free(df_metadata_packer* self)
{
	df_array_free(&self->data);
}

dd_status df_metadata_packer_reset_to_header(df_metadata_packer* self)
{
	df_array_clear(&self->data);
	dd_status st = df_array_reserve(&self->data, 256);
	if (st != DD_OK)
	{
		return st;
	}
	const uint8_t hdr[2] = {0xffu, (uint8_t)DF_METADATA_PACKER_VERSION};
	return df_array_append(&self->data, dd_view_u8_make(hdr, sizeof hdr));
}

dd_status df_metadata_packer_write_prop_id(df_metadata_packer* self, uint16_t id)
{
	const uint8_t b[2] = {(uint8_t)(id & 0xffu), (uint8_t)((id >> 8) & 0xffu)};
	return df_array_append(&self->data, dd_view_u8_make(b, sizeof b));
}

dd_status df_metadata_packer_write_len(df_metadata_packer* self, size_t val_len)
{
	if (val_len < 0xfeu)
	{
		const uint8_t b = (uint8_t)(val_len & 0xffu);
		return df_array_append(&self->data, dd_view_u8_make(&b, 1));
	}
	if (val_len < 0xffffu)
	{
		const uint8_t b[3] = {0xffu, (uint8_t)(val_len & 0xffu), (uint8_t)((val_len >> 8) & 0xffu)};
		return df_array_append(&self->data, dd_view_u8_make(b, sizeof b));
	}
	const uint8_t b[5] = {0xfeu, (uint8_t)(val_len & 0xffu), (uint8_t)((val_len >> 8) & 0xffu),
	                      (uint8_t)((val_len >> 16) & 0xffu), (uint8_t)((val_len >> 24) & 0xffu)};
	return df_array_append(&self->data, dd_view_u8_make(b, sizeof b));
}

dd_status df_metadata_packer_write_blob(df_metadata_packer* self, uint16_t id, dd_view_u8 value)
{
	if (value.len > (size_t)UINT32_MAX || (value.len != 0 && value.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}

	df_array owned;
	df_array_init(&owned, sizeof(uint8_t));

	if (value.len != 0 && self->data.count != 0)
	{
		const uintptr_t vp = (uintptr_t)value.p;
		const uintptr_t dp = (uintptr_t)self->data.p;
		const uintptr_t de = dp + self->data.count;
		if (vp >= dp && vp < de)
		{
			const size_t offset = (size_t)(vp - dp);
			if (value.len > self->data.count - offset)
			{
				return DD_INVALID_ARGUMENT;
			}
			const dd_status cp = df_array_append(&owned, value);
			if (cp != DD_OK)
			{
				df_array_free(&owned);
				return cp;
			}
			value = df_array_bytes(&owned);
		}
	}

	dd_status st = df_metadata_packer_write_prop_id(self, id);
	if (st == DD_OK)
	{
		st = df_metadata_packer_write_len(self, value.len);
	}
	if (st == DD_OK && value.len != 0)
	{
		st = df_array_append(&self->data, value);
	}

	df_array_free(&owned);
	return st;
}

static dd_status write_raw(df_metadata_packer* self, uint16_t id, dd_view_u8 bytes)
{
	dd_status st = df_metadata_packer_write_prop_id(self, id);
	if (st == DD_OK)
	{
		st = df_metadata_packer_write_len(self, bytes.len);
	}
	if (st == DD_OK)
	{
		st = df_array_append(&self->data, bytes);
	}
	return st;
}

dd_status df_metadata_packer_write_u8(df_metadata_packer* self, uint16_t id, uint8_t v)
{
	return write_raw(self, id, dd_view_u8_make(&v, 1));
}

dd_status df_metadata_packer_write_u16(df_metadata_packer* self, uint16_t id, uint16_t v)
{
	uint8_t b[2];
	dd_writer w = dd_writer_make(dd_slice_u8_make(b, sizeof b));
	dd_write_u16le(&w, v);
	return write_raw(self, id, dd_writer_written(&w));
}

dd_status df_metadata_packer_write_i16(df_metadata_packer* self, uint16_t id, int16_t v)
{
	return df_metadata_packer_write_u16(self, id, (uint16_t)v);
}

dd_status df_metadata_packer_write_u32(df_metadata_packer* self, uint16_t id, uint32_t v)
{
	uint8_t b[4];
	dd_writer w = dd_writer_make(dd_slice_u8_make(b, sizeof b));
	dd_write_u32le(&w, v);
	return write_raw(self, id, dd_writer_written(&w));
}

dd_status df_metadata_packer_write_i64(df_metadata_packer* self, uint16_t id, int64_t v)
{
	uint8_t b[8];
	dd_writer w = dd_writer_make(dd_slice_u8_make(b, sizeof b));
	dd_write_u64le(&w, (uint64_t)v);
	return write_raw(self, id, dd_writer_written(&w));
}

dd_status df_metadata_packer_write_f32(df_metadata_packer* self, uint16_t id, float v)
{
	uint32_t bits = 0;
	memcpy(&bits, &v, sizeof bits);
	return df_metadata_packer_write_u32(self, id, bits);
}

dd_status df_metadata_packer_write_f64(df_metadata_packer* self, uint16_t id, double v)
{
	uint64_t bits = 0;
	memcpy(&bits, &v, sizeof bits);
	return df_metadata_packer_write_i64(self, id, (int64_t)bits);
}

dd_status df_metadata_packer_write_xy16(df_metadata_packer* self, uint16_t id, df_xy16 v)
{
	uint8_t b[4];
	dd_writer w = dd_writer_make(dd_slice_u8_make(b, sizeof b));
	dd_write_u16le(&w, (uint16_t)v.x);
	dd_write_u16le(&w, (uint16_t)v.y);
	return write_raw(self, id, dd_writer_written(&w));
}

dd_status df_metadata_packer_write_xy32(df_metadata_packer* self, uint16_t id, df_xy32 v)
{
	uint8_t b[8];
	dd_writer w = dd_writer_make(dd_slice_u8_make(b, sizeof b));
	dd_write_u32le(&w, (uint32_t)v.x);
	dd_write_u32le(&w, (uint32_t)v.y);
	return write_raw(self, id, dd_writer_written(&w));
}

dd_status df_metadata_packer_write_str(df_metadata_packer* self, uint16_t id, dd_string v)
{
	if (v.len >= (size_t)DF_ONE_MEG)
	{
		char msg[128];
		snprintf(msg, sizeof msg, "metadata value for property %u dropped: %zu bytes", (uint32_t)id, v.len);
		df_log(df_cs("df_metadata_packer_write_str"), df_cs(msg));
		return DD_OK;
	}
	if (v.len == 0)
	{
		return DD_OK;
	}
	return write_raw(self, id, dd_view_u8_make(v.p, v.len));
}

dd_status df_metadata_packer_write_date_pack(df_metadata_packer* self, uint16_t id, const df_date_pack* dates)
{
	const int32_t count = df_date_pack_group_count(dates);
	if (count <= 0)
	{
		return DD_OK;
	}

	uint8_t
		body[DF_DATE_PACK_HEADER_LEN + DF_DATE_PACK_MAX_GROUPS * DF_DATE_PACK_GROUP_STRIDE + DF_DATE_PACK_TRAILER_LEN];
	dd_writer w = dd_writer_make(dd_slice_u8_make(body, sizeof body));
	dd_write_u8(&w, (uint8_t)DF_DATE_PACK_VERSION);
	dd_write_u8(&w, (uint8_t)count);
	dd_write_u8(&w, (uint8_t)DF_DATE_PACK_GROUP_STRIDE);
	dd_write_u8(&w, (uint8_t)DF_DATE_PACK_TRAILER_LEN);

	for (int32_t i = 0; i < count; i++)
	{
		dd_write_u64le(&w, (uint64_t)df_date_pack_group_sources(dates, i));
		dd_write_u64le(&w, (uint64_t)df_date_pack_group_value(dates, i));
		dd_write_u16le(&w, (uint16_t)df_date_pack_group_offset(dates, i));
	}

	dd_write_u64le(&w, (uint64_t)df_date_pack_overflow(dates));
	LD_CHECK(!w.failed);

	return write_raw(self, id, dd_writer_written(&w));
}

dd_status df_metadata_packer_pack(df_metadata_packer* self, const df_item_metadata* md)
{
	const df_item_details* details = df_item_details_of(md);
	dd_status st = df_metadata_packer_reset_to_header(self);
	if (st != DD_OK)
	{
		return st;
	}

	if (df_interned_text(details->album).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_ALBUM, df_interned_text(details->album));
	if (st == DD_OK && df_interned_text(details->album_artist).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_ALBUM_ARTIST,
		                                  df_interned_text(details->album_artist));
	if (st == DD_OK && df_interned_text(details->artist).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_ARTIST, df_interned_text(details->artist));
	if (st == DD_OK && df_interned_text(details->audio_codec).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_AUDIO_CODEC, df_interned_text(details->audio_codec));
	if (st == DD_OK && df_interned_text(details->bitrate).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_BITRATE, df_interned_text(details->bitrate));
	if (st == DD_OK && df_interned_text(md->camera_manufacturer).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_CAMERA_MANUFACTURER,
		                                  df_interned_text(md->camera_manufacturer));
	if (st == DD_OK && df_interned_text(md->camera_model).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_CAMERA_MODEL, df_interned_text(md->camera_model));
	if (st == DD_OK && df_interned_text(md->location_place).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_LOCATION_PLACE, df_interned_text(md->location_place));
	if (st == DD_OK && df_interned_text(details->comment).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_COMMENT, df_interned_text(details->comment));
	if (st == DD_OK && df_interned_text(details->copyright_creator).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_COPYRIGHT_CREATOR,
		                                  df_interned_text(details->copyright_creator));
	if (st == DD_OK && df_interned_text(details->copyright_credit).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_COPYRIGHT_CREDIT,
		                                  df_interned_text(details->copyright_credit));
	if (st == DD_OK && df_interned_text(details->copyright_notice).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_COPYRIGHT_NOTICE,
		                                  df_interned_text(details->copyright_notice));
	if (st == DD_OK && df_interned_text(details->copyright_source).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_COPYRIGHT_SOURCE,
		                                  df_interned_text(details->copyright_source));
	if (st == DD_OK && df_interned_text(details->copyright_url).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_COPYRIGHT_URL,
		                                  df_interned_text(details->copyright_url));
	if (st == DD_OK && df_interned_text(md->location_country).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_LOCATION_COUNTRY,
		                                  df_interned_text(md->location_country));
	if (st == DD_OK && df_interned_text(md->description).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_DESCRIPTION, df_interned_text(md->description));
	if (st == DD_OK && df_interned_text(md->file_name).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_FILE_NAME, df_interned_text(md->file_name));
	if (st == DD_OK && df_interned_text(details->raw_file_name).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_RAW_FILE_NAME,
		                                  df_interned_text(details->raw_file_name));
	if (st == DD_OK && df_interned_text(details->genre).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_GENRE, df_interned_text(details->genre));
	if (st == DD_OK && df_interned_text(md->lens).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_LENS, df_interned_text(md->lens));
	if (st == DD_OK && df_interned_text(details->pixel_format).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_PIXEL_FORMAT,
		                                  df_interned_text(details->pixel_format));
	if (st == DD_OK && df_interned_text(details->show).len != 0 && (md->from_name & DF_FROM_NAME_SHOW) == 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_SHOW, df_interned_text(details->show));
	if (st == DD_OK && df_interned_text(md->location_state).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_LOCATION_STATE, df_interned_text(md->location_state));
	if (st == DD_OK && df_interned_text(details->synopsis).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_SYNOPSIS, df_interned_text(details->synopsis));
	if (st == DD_OK && df_interned_text(details->composer).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_COMPOSER, df_interned_text(details->composer));
	if (st == DD_OK && df_interned_text(details->encoder).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_ENCODER, df_interned_text(details->encoder));
	if (st == DD_OK && df_interned_text(details->publisher).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_PUBLISHER, df_interned_text(details->publisher));
	if (st == DD_OK && df_interned_text(details->performer).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_PERFORMER, df_interned_text(details->performer));
	if (st == DD_OK && df_interned_text(md->title).len != 0 && (md->from_name & DF_FROM_NAME_TITLE) == 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_TITLE, df_interned_text(md->title));
	if (st == DD_OK && df_interned_text(md->tags).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_TAG, df_interned_text(md->tags));
	if (st == DD_OK && df_interned_text(details->video_codec).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_VIDEO_CODEC, df_interned_text(details->video_codec));
	if (st == DD_OK && df_interned_text(details->game).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_GAME, df_interned_text(details->game));
	if (st == DD_OK && df_interned_text(details->system).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_SYSTEM, df_interned_text(details->system));
	if (st == DD_OK && df_interned_text(details->label).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_LABEL, df_interned_text(details->label));
	if (st == DD_OK && df_interned_text(details->doc_id).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_DOC_ID, df_interned_text(details->doc_id));

	if (st == DD_OK && (md->width != 0 || md->height != 0))
	{
		const df_xy32 dims = {(int32_t)md->width, (int32_t)md->height};
		st = df_metadata_packer_write_xy32(self, (uint16_t)DF_PROP_DIMENSIONS, dims);
	}
	if (st == DD_OK && md->iso_speed != 0)
		st = df_metadata_packer_write_u16(self, (uint16_t)DF_PROP_ISO_SPEED, md->iso_speed);
	if (st == DD_OK && md->focal_length != 0.0f)
		st = df_metadata_packer_write_f32(self, (uint16_t)DF_PROP_FOCAL_LENGTH, md->focal_length);
	if (st == DD_OK && md->focal_length_35mm_equivalent != 0)
		st = df_metadata_packer_write_u16(self, (uint16_t)DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT,
		                                  md->focal_length_35mm_equivalent);
	if (st == DD_OK && md->rating != 0) st = df_metadata_packer_write_i16(self, (uint16_t)DF_PROP_RATING, md->rating);
	if (st == DD_OK && details->audio_sample_rate != 0)
	{
		const uint16_t sr16 = details->audio_sample_rate > (uint32_t)UINT16_MAX ? (uint16_t)UINT16_MAX
		                                                                        : (uint16_t)details->audio_sample_rate;
		st = df_metadata_packer_write_u16(self, (uint16_t)DF_PROP_AUDIO_SAMPLE_RATE, sr16);
	}
	if (st == DD_OK && details->audio_channels != 0)
		st = df_metadata_packer_write_u16(self, (uint16_t)DF_PROP_AUDIO_CHANNELS, details->audio_channels);
	if (st == DD_OK && details->audio_sample_type != 0)
		st = df_metadata_packer_write_u16(self, (uint16_t)DF_PROP_AUDIO_SAMPLE_TYPE, details->audio_sample_type);
	if (st == DD_OK && details->season != 0 && (md->from_name & DF_FROM_NAME_SEASON) == 0)
	{
		if (details->season <= (uint16_t)UINT8_MAX)
		{
			st = df_metadata_packer_write_u8(self, (uint16_t)DF_PROP_SEASON, (uint8_t)details->season);
		}
		else
		{
			st = df_metadata_packer_write_u16(self, (uint16_t)DF_PROP_SEASON, details->season);
		}
	}
	if (st == DD_OK && !df_xy16_is_null(details->track))
		st = df_metadata_packer_write_xy16(self, (uint16_t)DF_PROP_TRACK_NUM, details->track);
	if (st == DD_OK && !df_xy16_is_null(details->disk))
		st = df_metadata_packer_write_xy16(self, (uint16_t)DF_PROP_DISK_NUM, details->disk);
	if (st == DD_OK && md->duration != 0)
		st = df_metadata_packer_write_u16(self, (uint16_t)DF_PROP_DURATION, md->duration);
	if (st == DD_OK && !df_xy16_is_null(details->episode) && (md->from_name & DF_FROM_NAME_EPISODE) == 0)
		st = df_metadata_packer_write_xy16(self, (uint16_t)DF_PROP_EPISODE, details->episode);
	if (st == DD_OK && md->exposure_time != 0.0f)
		st = df_metadata_packer_write_f32(self, (uint16_t)DF_PROP_EXPOSURE_TIME, md->exposure_time);
	if (st == DD_OK && md->f_number != 0.0f)
		st = df_metadata_packer_write_f32(self, (uint16_t)DF_PROP_F_NUMBER, md->f_number);
	if (st == DD_OK && md->year != 0 && (md->from_name & DF_FROM_NAME_YEAR) == 0)
		st = df_metadata_packer_write_u16(self, (uint16_t)DF_PROP_YEAR, md->year);

	if (st == DD_OK && df_gps_is_valid(md->coordinate))
	{
		st = df_metadata_packer_write_f64(self, (uint16_t)DF_PROP_LATITUDE, md->coordinate.latitude);
		if (st == DD_OK)
		{
			st = df_metadata_packer_write_f64(self, (uint16_t)DF_PROP_LONGITUDE, md->coordinate.longitude);
		}
	}

	if (st == DD_OK && md->orientation != DD_ORIENTATION_TOP_LEFT && md->orientation != DD_ORIENTATION_NONE)
	{
		st = df_metadata_packer_write_u8(self, (uint16_t)DF_PROP_ORIENTATION, (uint8_t)md->orientation);
	}

	const df_date_pack dates = df_date_pack_without(&md->dates, DF_DATE_SOURCE_FILE_NAME);
	const int64_t legacy_original = df_date_pack_original(&dates);
	if (st == DD_OK && df_date_is_valid(legacy_original))
	{
		st = df_metadata_packer_write_i64(self, (uint16_t)DF_PROP_CREATED_EXIF, legacy_original);
	}
	const int64_t legacy_created = df_date_pack_created_as_utc_instant(&dates);
	if (st == DD_OK && df_date_is_valid(legacy_created))
	{
		st = df_metadata_packer_write_i64(self, (uint16_t)DF_PROP_CREATED_UTC, legacy_created);
	}

	if (st == DD_OK && md->altitude != 0.0f)
		st = df_metadata_packer_write_f32(self, (uint16_t)DF_PROP_ALTITUDE, md->altitude);
	if (st == DD_OK && details->gps_speed != 0.0f)
		st = df_metadata_packer_write_f32(self, (uint16_t)DF_PROP_GPS_SPEED, details->gps_speed);
	if (st == DD_OK && !df_date_pack_is_empty(&dates))
		st = df_metadata_packer_write_date_pack(self, (uint16_t)DF_PROP_DATES_PACKED, &dates);

	if (st == DD_OK && df_item_metadata_is_panorama(md))
	{
		st = df_metadata_packer_write_u8(self, (uint16_t)DF_PROP_PANORAMA, (uint8_t)md->panorama);
	}
	if (st == DD_OK && details->audio_sample_rate != 0)
	{
		st = df_metadata_packer_write_u32(self, (uint16_t)DF_PROP_AUDIO_SAMPLE_RATE_FULL, details->audio_sample_rate);
	}

	if (st == DD_OK && df_item_metadata_has_stated_colour(md, details))
	{
		if (df_interned_text(details->icc_profile).len != 0)
		{
			st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_ICC_PROFILE,
			                                  df_interned_text(details->icc_profile));
		}
		if (st == DD_OK && (details->colour_primaries != 0 || details->colour_transfer != 0))
		{
			const uint16_t coding = (uint16_t)((uint32_t)details->colour_primaries |
			                                   ((uint32_t)details->colour_transfer << 8));
			st = df_metadata_packer_write_u16(self, (uint16_t)DF_PROP_COLOUR_CODING, coding);
		}
	}
	else if (st == DD_OK)
	{
		if (df_interned_text(details->color_profile).len != 0)
		{
			st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_COLOR_PROFILE,
			                                  df_interned_text(details->color_profile));
		}
		if (st == DD_OK && md->hdr != DF_HDR_NONE)
		{
			st = df_metadata_packer_write_u8(self, (uint16_t)DF_PROP_HDR, (uint8_t)md->hdr);
		}
	}

	if (st == DD_OK && md->bit_depth != 0)
		st = df_metadata_packer_write_u8(self, (uint16_t)DF_PROP_BIT_DEPTH, md->bit_depth);
	if (st == DD_OK && md->frame_rate > 0.0f)
		st = df_metadata_packer_write_f32(self, (uint16_t)DF_PROP_FRAME_RATE, md->frame_rate);
	if (st == DD_OK && md->picture_flags != 0)
		st = df_metadata_packer_write_u8(self, (uint16_t)DF_PROP_PICTURE_FLAGS, md->picture_flags);
	if (st == DD_OK && df_interned_text(details->contents).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_CONTENTS, df_interned_text(details->contents));
	if (st == DD_OK && df_interned_text(md->people).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_PERSON, df_interned_text(md->people));
	if (st == DD_OK && df_interned_text(md->face_regions).len != 0)
		st = df_metadata_packer_write_str(self, (uint16_t)DF_PROP_FACE_REGIONS, df_interned_text(md->face_regions));

	return st;
}

void df_metadata_unpacker_init(df_metadata_unpacker* self, dd_view_u8 data)
{
	self->reader = dd_reader_make(data);
	self->version = 0;

	if (data.p != NULL && data.len >= 2 && data.p[0] == 0xffu)
	{
		self->version = data.p[1];
		dd_read_skip(&self->reader, 2);
	}
}

uint16_t df_metadata_unpacker_read_id(df_metadata_unpacker* self)
{
	if (df_metadata_unpacker_at_end(self))
	{
		return 0;
	}
	return dd_read_u16le(&self->reader);
}

df_prop_id df_metadata_unpacker_read_type(df_metadata_unpacker* self)
{
	if (df_metadata_unpacker_at_end(self))
	{
		return DF_PROP_NONE;
	}
	return df_prop_from_id(df_metadata_unpacker_read_id(self))->id;
}

size_t df_metadata_unpacker_read_len(df_metadata_unpacker* self)
{
	if (df_metadata_unpacker_remaining(self) < 1)
	{
		return 0;
	}
	const uint8_t b = dd_read_u8(&self->reader);
	if (b == 0xffu)
	{
		if (df_metadata_unpacker_remaining(self) < 2)
		{
			return 0;
		}
		return (size_t)dd_read_u16le(&self->reader);
	}
	if (b == 0xfeu)
	{
		if (df_metadata_unpacker_remaining(self) < 4)
		{
			return 0;
		}
		return (size_t)dd_read_u32le(&self->reader);
	}
	return (size_t)b;
}

dd_status df_metadata_unpacker_read_record(df_metadata_unpacker* self, df_property_record* out, bool* has_record)
{
	*has_record = false;

	if (self->reader.in.len == 0)
	{
		return DD_OK;
	}
	if (self->version == 0 || self->version > DF_METADATA_PACKER_VERSION)
	{
		return DD_MALFORMED;
	}
	if (df_metadata_unpacker_remaining(self) == 0)
	{
		return DD_OK;
	}
	if (df_metadata_unpacker_remaining(self) < 3)
	{
		return DD_MALFORMED;
	}

	const size_t start = self->reader.pos;
	const uint16_t id = df_metadata_unpacker_read_id(self);
	const uint8_t marker = self->reader.in.p[self->reader.pos];
	const size_t length_bytes = marker == 0xffu ? 3u : (marker == 0xfeu ? 5u : 1u);
	if (df_metadata_unpacker_remaining(self) < length_bytes)
	{
		return DD_MALFORMED;
	}
	const size_t length = df_metadata_unpacker_read_len(self);
	const dd_view_u8 value = dd_read_bytes(&self->reader, length);
	if (self->reader.failed)
	{
		return DD_MALFORMED;
	}

	out->id = id;
	out->value = value;
	out->encoded = dd_view_u8_make(self->reader.in.p + start, self->reader.pos - start);
	*has_record = true;
	return DD_OK;
}

void df_metadata_unpacker_read_u8(df_metadata_unpacker* self, uint8_t* v)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	LD_CHECK(ser_len == 1);
	if (ser_len == 1 && df_metadata_unpacker_remaining(self) >= 1)
	{
		*v = dd_read_u8(&self->reader);
	}
	else
	{
		dd_read_skip(&self->reader, ser_len);
	}
}

void df_metadata_unpacker_read_u16(df_metadata_unpacker* self, uint16_t* v)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	LD_CHECK(ser_len == 2);
	if (ser_len == 2 && df_metadata_unpacker_remaining(self) >= 2)
	{
		*v = dd_read_u16le(&self->reader);
	}
	else
	{
		dd_read_skip(&self->reader, ser_len);
	}
}

void df_metadata_unpacker_read_i16(df_metadata_unpacker* self, int16_t* v)
{
	uint16_t u = 0;
	df_metadata_unpacker_read_u16(self, &u);
	*v = (int16_t)u;
}

void df_metadata_unpacker_read_u32(df_metadata_unpacker* self, uint32_t* v)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	LD_CHECK(ser_len == 4);
	if (ser_len == 4 && df_metadata_unpacker_remaining(self) >= 4)
	{
		*v = dd_read_u32le(&self->reader);
	}
	else
	{
		dd_read_skip(&self->reader, ser_len);
	}
}

void df_metadata_unpacker_read_i64(df_metadata_unpacker* self, int64_t* v)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	LD_CHECK(ser_len == 8);
	if (ser_len == 8 && df_metadata_unpacker_remaining(self) >= 8)
	{
		*v = (int64_t)dd_read_u64le(&self->reader);
	}
	else
	{
		dd_read_skip(&self->reader, ser_len);
	}
}

void df_metadata_unpacker_read_f32(df_metadata_unpacker* self, float* v)
{
	uint32_t bits = 0;
	df_metadata_unpacker_read_u32(self, &bits);
	memcpy(v, &bits, sizeof bits);
}

void df_metadata_unpacker_read_f64(df_metadata_unpacker* self, double* v)
{
	int64_t bits = 0;
	df_metadata_unpacker_read_i64(self, &bits);
	memcpy(v, &bits, sizeof bits);
}

void df_metadata_unpacker_read_xy16(df_metadata_unpacker* self, df_xy16* v)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	LD_CHECK(ser_len == 4);
	if (ser_len == 4 && df_metadata_unpacker_remaining(self) >= 4)
	{
		v->x = (int16_t)dd_read_u16le(&self->reader);
		v->y = (int16_t)dd_read_u16le(&self->reader);
	}
	else
	{
		dd_read_skip(&self->reader, ser_len);
	}
}

void df_metadata_unpacker_read_xy32(df_metadata_unpacker* self, df_xy32* v)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	LD_CHECK(ser_len == 8);
	if (ser_len == 8 && df_metadata_unpacker_remaining(self) >= 8)
	{
		v->x = (int32_t)dd_read_u32le(&self->reader);
		v->y = (int32_t)dd_read_u32le(&self->reader);
	}
	else
	{
		dd_read_skip(&self->reader, ser_len);
	}
}

void df_metadata_unpacker_read_u32_compatible(df_metadata_unpacker* self, uint32_t* v)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	if (df_metadata_unpacker_remaining(self) >= ser_len)
	{
		if (ser_len == sizeof(uint16_t))
		{
			*v = (uint32_t)dd_read_u16le(&self->reader);
			return;
		}
		if (ser_len == sizeof(uint32_t))
		{
			*v = dd_read_u32le(&self->reader);
			return;
		}
	}
	dd_read_skip(&self->reader, ser_len);
}

void df_metadata_unpacker_read_u16_widening(df_metadata_unpacker* self, uint16_t* v)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	if (ser_len <= sizeof(uint16_t) && df_metadata_unpacker_remaining(self) >= ser_len)
	{
		if (ser_len == 1)
		{
			*v = (uint16_t)dd_read_u8(&self->reader);
			return;
		}
		if (ser_len == 2)
		{
			*v = dd_read_u16le(&self->reader);
			return;
		}
		if (ser_len == 0)
		{
			*v = 0;
			return;
		}
	}
	dd_read_skip(&self->reader, ser_len);
}

void df_metadata_unpacker_read_u64_widening(df_metadata_unpacker* self, uint64_t* v)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	if (ser_len <= sizeof(uint64_t) && df_metadata_unpacker_remaining(self) >= ser_len)
	{
		const dd_view_u8 b = dd_read_bytes(&self->reader, ser_len);
		uint64_t value = 0;
		for (size_t i = 0; i < b.len; i++)
		{
			value |= ((uint64_t)b.p[i]) << (8u * i);
		}
		*v = value;
		return;
	}
	dd_read_skip(&self->reader, ser_len);
}

void df_metadata_unpacker_skip_val(df_metadata_unpacker* self)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	dd_read_skip(&self->reader, ser_len);
}

bool df_metadata_unpacker_read_date_pack(df_metadata_unpacker* self, df_date_pack* dates)
{
	const int32_t restored_before = df_date_pack_group_count(dates);
	const size_t ser_len = df_metadata_unpacker_read_len(self);

	if (df_metadata_unpacker_remaining(self) < ser_len || ser_len < (size_t)DF_DATE_PACK_HEADER_LEN)
	{
		dd_read_skip(&self->reader, ser_len);
		return false;
	}

	const dd_view_u8 body = dd_read_bytes(&self->reader, ser_len);
	dd_reader r = dd_reader_make(body);
	const uint8_t version = dd_read_u8(&r);
	const uint8_t count = dd_read_u8(&r);
	const size_t stride = (size_t)dd_read_u8(&r);
	const size_t trailer_len = (size_t)dd_read_u8(&r);

	const size_t known_group = (size_t)DF_DATE_PACK_GROUP_STRIDE;
	const size_t known_trailer = (size_t)DF_DATE_PACK_TRAILER_LEN;
	const size_t body_len = (size_t)DF_DATE_PACK_HEADER_LEN + (size_t)count * stride + trailer_len;

	if (version < (uint8_t)DF_DATE_PACK_VERSION || stride < known_group || trailer_len < known_trailer ||
	    ser_len < body_len)
	{
		return false;
	}

	for (uint8_t i = 0; i < count; i++)
	{
		const uint64_t sources = dd_read_u64le(&r);
		const int64_t value = (int64_t)dd_read_u64le(&r);
		const int16_t offset = (int16_t)dd_read_u16le(&r);
		if (stride > known_group)
		{
			dd_read_skip(&r, stride - known_group);
		}

		for (size_t j = 0; j < (size_t)DF_DATE_SOURCE_COUNT; j++)
		{
			if ((sources & df_date_sources[j].source) != 0)
			{
				df_date_pack_add(dates, df_date_sources[j].source, value, offset);
			}
		}
	}

	const uint64_t overflow = dd_read_u64le(&r);
	df_date_pack_restore_overflow(dates, (df_date_source)overflow);

	return df_date_pack_group_count(dates) > restored_before;
}

void df_metadata_unpacker_read_str(df_metadata_unpacker* self, df_interned* v)
{
	const size_t ser_len = df_metadata_unpacker_read_len(self);
	if (df_metadata_unpacker_remaining(self) >= ser_len)
	{
		const dd_view_u8 b = dd_read_bytes(&self->reader, ser_len);
		*v = df_interned_of(dd_string_make(b.p, b.len));
	}
	else
	{
		dd_read_skip(&self->reader, ser_len);
	}
}

void df_metadata_unpacker_unpack(df_metadata_unpacker* self, df_item_metadata* md)
{
	int64_t legacy_original = 0;
	int64_t legacy_created = 0;
	int64_t legacy_digitized = 0;
	bool has_date_pack = false;
	df_item_details details = *df_item_details_of(md);

	while (!df_metadata_unpacker_at_end(self))
	{
		const df_prop_id t = df_metadata_unpacker_read_type(self);

		switch (t)
		{
		case DF_PROP_TITLE: df_metadata_unpacker_read_str(self, &md->title); break;
		case DF_PROP_DESCRIPTION: df_metadata_unpacker_read_str(self, &md->description); break;
		case DF_PROP_COMMENT: df_metadata_unpacker_read_str(self, &details.comment); break;
		case DF_PROP_SYNOPSIS: df_metadata_unpacker_read_str(self, &details.synopsis); break;
		case DF_PROP_COMPOSER: df_metadata_unpacker_read_str(self, &details.composer); break;
		case DF_PROP_ENCODER: df_metadata_unpacker_read_str(self, &details.encoder); break;
		case DF_PROP_PUBLISHER: df_metadata_unpacker_read_str(self, &details.publisher); break;
		case DF_PROP_PERFORMER: df_metadata_unpacker_read_str(self, &details.performer); break;
		case DF_PROP_GENRE: df_metadata_unpacker_read_str(self, &details.genre); break;
		case DF_PROP_COPYRIGHT_CREDIT: df_metadata_unpacker_read_str(self, &details.copyright_credit); break;
		case DF_PROP_COPYRIGHT_NOTICE: df_metadata_unpacker_read_str(self, &details.copyright_notice); break;
		case DF_PROP_COPYRIGHT_CREATOR: df_metadata_unpacker_read_str(self, &details.copyright_creator); break;
		case DF_PROP_COPYRIGHT_SOURCE: df_metadata_unpacker_read_str(self, &details.copyright_source); break;
		case DF_PROP_COPYRIGHT_URL: df_metadata_unpacker_read_str(self, &details.copyright_url); break;
		case DF_PROP_FILE_NAME: df_metadata_unpacker_read_str(self, &md->file_name); break;
		case DF_PROP_RAW_FILE_NAME: df_metadata_unpacker_read_str(self, &details.raw_file_name); break;
		case DF_PROP_PIXEL_FORMAT: df_metadata_unpacker_read_str(self, &details.pixel_format); break;
		case DF_PROP_BITRATE: df_metadata_unpacker_read_str(self, &details.bitrate); break;
		case DF_PROP_ORIENTATION:
		{
			uint8_t val = 0;
			df_metadata_unpacker_read_u8(self, &val);
			md->orientation = (dd_orientation)val;
			break;
		}
		case DF_PROP_DIMENSIONS:
		{
			df_xy32 xy = {0, 0};
			df_metadata_unpacker_read_xy32(self, &xy);
			md->width = (uint16_t)xy.x;
			md->height = (uint16_t)xy.y;
			break;
		}
		case DF_PROP_YEAR: df_metadata_unpacker_read_u16(self, &md->year); break;
		case DF_PROP_RATING:
			df_metadata_unpacker_read_i16(self, &md->rating);
			if (md->rating < -1 || md->rating > 5)
			{
				md->rating = 0;
			}
			break;
		case DF_PROP_AUDIO_SAMPLE_RATE:
			df_metadata_unpacker_read_u32_compatible(self, &details.audio_sample_rate);
			break;
		case DF_PROP_AUDIO_SAMPLE_RATE_FULL: df_metadata_unpacker_read_u32(self, &details.audio_sample_rate); break;
		case DF_PROP_AUDIO_SAMPLE_TYPE: df_metadata_unpacker_read_u16(self, &details.audio_sample_type); break;
		case DF_PROP_AUDIO_CHANNELS: df_metadata_unpacker_read_u16(self, &details.audio_channels); break;
		case DF_PROP_SEASON: df_metadata_unpacker_read_u16_widening(self, &details.season); break;
		case DF_PROP_EPISODE: df_metadata_unpacker_read_xy16(self, &details.episode); break;
		case DF_PROP_DISK_NUM: df_metadata_unpacker_read_xy16(self, &details.disk); break;
		case DF_PROP_TRACK_NUM: df_metadata_unpacker_read_xy16(self, &details.track); break;
		case DF_PROP_DURATION: df_metadata_unpacker_read_u16(self, &md->duration); break;
		case DF_PROP_CREATED_UTC: df_metadata_unpacker_read_i64(self, &legacy_created); break;
		case DF_PROP_CREATED_EXIF: df_metadata_unpacker_read_i64(self, &legacy_original); break;
		case DF_PROP_CREATED_DIGITIZED: df_metadata_unpacker_read_i64(self, &legacy_digitized); break;
		case DF_PROP_DATES_PACKED: has_date_pack = df_metadata_unpacker_read_date_pack(self, &md->dates); break;
		case DF_PROP_PANORAMA:
		{
			uint8_t val = 0;
			df_metadata_unpacker_read_u8(self, &val);
			md->panorama = val > (uint8_t)DF_PANORAMA_UNSPECIFIED ? DF_PANORAMA_UNSPECIFIED
			                                                      : (df_panorama_projection)val;
			break;
		}
		case DF_PROP_EXPOSURE_TIME: df_metadata_unpacker_read_f32(self, &md->exposure_time); break;
		case DF_PROP_F_NUMBER: df_metadata_unpacker_read_f32(self, &md->f_number); break;
		case DF_PROP_FOCAL_LENGTH: df_metadata_unpacker_read_f32(self, &md->focal_length); break;
		case DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT:
			df_metadata_unpacker_read_u16(self, &md->focal_length_35mm_equivalent);
			break;
		case DF_PROP_ISO_SPEED: df_metadata_unpacker_read_u16(self, &md->iso_speed); break;
		case DF_PROP_LATITUDE: df_metadata_unpacker_read_f64(self, &md->coordinate.latitude); break;
		case DF_PROP_LONGITUDE: df_metadata_unpacker_read_f64(self, &md->coordinate.longitude); break;
		case DF_PROP_ALTITUDE: df_metadata_unpacker_read_f32(self, &md->altitude); break;
		case DF_PROP_GPS_SPEED: df_metadata_unpacker_read_f32(self, &details.gps_speed); break;
		case DF_PROP_LOCATION_COUNTRY: df_metadata_unpacker_read_str(self, &md->location_country); break;
		case DF_PROP_LOCATION_STATE: df_metadata_unpacker_read_str(self, &md->location_state); break;
		case DF_PROP_LOCATION_PLACE: df_metadata_unpacker_read_str(self, &md->location_place); break;
		case DF_PROP_CAMERA_MANUFACTURER: df_metadata_unpacker_read_str(self, &md->camera_manufacturer); break;
		case DF_PROP_CAMERA_MODEL: df_metadata_unpacker_read_str(self, &md->camera_model); break;
		case DF_PROP_LENS: df_metadata_unpacker_read_str(self, &md->lens); break;
		case DF_PROP_VIDEO_CODEC: df_metadata_unpacker_read_str(self, &details.video_codec); break;
		case DF_PROP_AUDIO_CODEC: df_metadata_unpacker_read_str(self, &details.audio_codec); break;
		case DF_PROP_ALBUM_ARTIST: df_metadata_unpacker_read_str(self, &details.album_artist); break;
		case DF_PROP_ARTIST: df_metadata_unpacker_read_str(self, &details.artist); break;
		case DF_PROP_ALBUM: df_metadata_unpacker_read_str(self, &details.album); break;
		case DF_PROP_SHOW: df_metadata_unpacker_read_str(self, &details.show); break;
		case DF_PROP_TAG: df_metadata_unpacker_read_str(self, &md->tags); break;
		case DF_PROP_GAME: df_metadata_unpacker_read_str(self, &details.game); break;
		case DF_PROP_SYSTEM: df_metadata_unpacker_read_str(self, &details.system); break;
		case DF_PROP_LABEL: df_metadata_unpacker_read_str(self, &details.label); break;
		case DF_PROP_DOC_ID: df_metadata_unpacker_read_str(self, &details.doc_id); break;
		case DF_PROP_COLOR_PROFILE: df_metadata_unpacker_read_str(self, &details.color_profile); break;
		case DF_PROP_HDR:
		{
			uint8_t val = 0;
			df_metadata_unpacker_read_u8(self, &val);
			md->hdr = (df_hdr_kind)val;
			break;
		}
		case DF_PROP_BIT_DEPTH: df_metadata_unpacker_read_u8(self, &md->bit_depth); break;
		case DF_PROP_FRAME_RATE: df_metadata_unpacker_read_f32(self, &md->frame_rate); break;
		case DF_PROP_PICTURE_FLAGS: df_metadata_unpacker_read_u8(self, &md->picture_flags); break;
		case DF_PROP_CONTENTS: df_metadata_unpacker_read_str(self, &details.contents); break;
		case DF_PROP_PERSON: df_metadata_unpacker_read_str(self, &md->people); break;
		case DF_PROP_FACE_REGIONS: df_metadata_unpacker_read_str(self, &md->face_regions); break;
		case DF_PROP_ICC_PROFILE: df_metadata_unpacker_read_str(self, &details.icc_profile); break;
		case DF_PROP_COLOUR_CODING:
		{
			uint64_t coding = 0;
			df_metadata_unpacker_read_u64_widening(self, &coding);
			details.colour_primaries = (uint8_t)(coding & 0xffu);
			details.colour_transfer = (uint8_t)((coding >> 8) & 0xffu);
			break;
		}
		case DF_PROP_NONE:
		case DF_PROP_ENCODING_TOOL:
		case DF_PROP_MEDIA_CATEGORY:
		case DF_PROP_MEGAPIXELS:
		case DF_PROP_MODIFIED:
		case DF_PROP_FILE_SIZE:
		case DF_PROP_STREAMS:
		case DF_PROP_UNIQUE_ID:
		case DF_PROP_CRC32C: df_metadata_unpacker_skip_val(self); break;
		}
	}

	df_item_metadata_read_colour(md, &details);
	df_item_metadata_set_details(md, &details);

	if (!has_date_pack)
	{
		df_date_pack_add(&md->dates, DF_DATE_SOURCE_LEGACY_ORIGINAL, legacy_original, DF_DATE_PACK_NO_OFFSET);
		df_date_pack_add_utc(&md->dates, DF_DATE_SOURCE_LEGACY_CREATED, legacy_created);
		df_date_pack_add(&md->dates, DF_DATE_SOURCE_LEGACY_CREATED, legacy_digitized, DF_DATE_PACK_NO_OFFSET);
	}
}

dd_status df_metadata_find_blob_property(dd_view_u8 data, uint16_t id, dd_view_u8* out_value, bool* out_found)
{
	*out_value = dd_view_u8_make(NULL, 0);
	*out_found = false;

	df_metadata_unpacker reader;
	df_metadata_unpacker_init(&reader, data);

	for (;;)
	{
		df_property_record record;
		bool has_record = false;
		const dd_status st = df_metadata_unpacker_read_record(&reader, &record, &has_record);
		if (st != DD_OK)
		{
			return st;
		}
		if (!has_record)
		{
			break;
		}
		if (record.id == id)
		{
			*out_value = record.value;
			*out_found = true;
		}
	}

	return DD_OK;
}

dd_status df_metadata_replace_blob_property(dd_view_u8 data, uint16_t id, bool has_value, dd_view_u8 value,
                                            df_array* out_bytes)
{
	df_metadata_packer result;
	dd_status st = df_metadata_packer_init(&result);
	if (st != DD_OK)
	{
		df_metadata_packer_free(&result);
		return st;
	}

	df_metadata_unpacker reader;
	df_metadata_unpacker_init(&reader, data);

	for (;;)
	{
		df_property_record record;
		bool has_record = false;
		st = df_metadata_unpacker_read_record(&reader, &record, &has_record);
		if (st != DD_OK)
		{
			df_metadata_packer_free(&result);
			return st;
		}
		if (!has_record)
		{
			break;
		}
		if (record.id != id)
		{
			st = df_array_append(&result.data, record.encoded);
			if (st != DD_OK)
			{
				df_metadata_packer_free(&result);
				return st;
			}
		}
	}

	if (has_value)
	{
		st = df_metadata_packer_write_blob(&result, id, value);
		if (st != DD_OK)
		{
			df_metadata_packer_free(&result);
			return st;
		}
	}

	*out_bytes = result.data;
	return DD_OK;
}

void df_metadata_preserve_unknown_properties(df_metadata_packer* destination, dd_view_u8 previous)
{
	const size_t original_size = df_metadata_packer_size(destination);
	df_metadata_unpacker reader;
	df_metadata_unpacker_init(&reader, previous);

	for (;;)
	{
		df_property_record record;
		bool has_record = false;
		const dd_status st = df_metadata_unpacker_read_record(&reader, &record, &has_record);
		if (st != DD_OK)
		{
			destination->data.count = original_size;
			df_log(df_cs("df_metadata_preserve_unknown_properties"),
			       df_cs("Invalid cached properties replaced by fresh metadata"));
			return;
		}
		if (!has_record)
		{
			break;
		}
		if (df_prop_from_id(record.id)->id == DF_PROP_NONE)
		{
			if (df_array_append(&destination->data, record.encoded) != DD_OK)
			{
				destination->data.count = original_size;
				return;
			}
		}
	}
}
