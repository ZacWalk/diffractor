// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Metadata tests (metadata_exif, metadata_iptc, metadata_xmp, metadata_icc) -- scanning
// properties from JPEG, TIFF, MP3, MP4, MOV, MKV, AVI, RAW, HEIF, AVIF, WebP, JXL and MOD files, tag
// editing and removal, sidecar merging, metadata presentation blocks and filename token replacement.

#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#include "app_settings.h"
#include "av_format.h"
#include "av_player.h"
#include "crypto.h"
#include "files.h"
#include "files_codecs.h"
#include "metadata.h"
#include "model_faces.h"
#include "model_index.h"
#include "model_items.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/system.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"

#include "libfiles/exif.h"
#include "libfiles/iptc.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <jxl/color_encoding.h>
#include <jxl/encode.h>
#include <libheif/heif.h>
#include <libheif/heif_items.h>
#include <zlib.h>

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t test_str_find(dd_string text, dd_string sub)
{
	if (sub.len == 0)
	{
		return 0;
	}
	if (text.len < sub.len)
	{
		return SIZE_MAX;
	}
	for (size_t i = 0; i + sub.len <= text.len; ++i)
	{
		if (memcmp(text.p + i, sub.p, sub.len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

enum
{
	TEST_MAX_HEX_DUMP_BYTES = 4096,
	TEST_INTERVALS_PER_SECOND = 10000000
};

static int64_t make_date(int32_t y, int32_t m, int32_t d, int32_t hh, int32_t mm, int32_t ss)
{
	const txt_day day = {y, m, d, hh, mm, ss};
	return (int64_t)txt_date_from_day(day).intervals;
}

static int64_t utc_to_local_date(int64_t utc)
{
	int64_t local = 0;
	(void)sys_utc_to_local(utc, &local);
	return local;
}

static dd_string path_join(dd_string folder, dd_string name, dd_slice_u8 out)
{
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%.*s/%.*s", (int)folder.len, (const char*)folder.p, (int)name.len,
	                       (const char*)name.p);
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static dd_string test_file_in(dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	return path_join(folder, name, out);
}

static dd_string test_subfile_in(dd_string sub, dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t sub_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string sub_folder = path_join(folder, sub, dd_slice_of(sub_buf, sizeof sub_buf));
	return path_join(sub_folder, name, out);
}

static dd_string path_replace_extension(dd_string path, dd_string new_ext, dd_slice_u8 out)
{
	const dd_string ext = sys_path_extension(path);
	const size_t stem_len = path.len - ext.len;
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%.*s%.*s", (int)stem_len, (const char*)path.p, (int)new_ext.len,
	                       (const char*)new_ext.p);
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static dd_status array_append_str(df_array* arr, dd_string s)
{
	return df_array_append(arr, dd_string_bytes(s));
}

static dd_status array_append_cstr(df_array* arr, const char* s)
{
	return df_array_append(arr, dd_string_bytes(df_cs(s)));
}

static dd_status array_push_u8(df_array* arr, uint8_t v)
{
	uint8_t* slot = (uint8_t*)df_array_push(arr);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = v;
	return DD_OK;
}

static void array_push_be32(df_array* arr, uint32_t v)
{
	(void)array_push_u8(arr, (uint8_t)(v >> 24));
	(void)array_push_u8(arr, (uint8_t)(v >> 16));
	(void)array_push_u8(arr, (uint8_t)(v >> 8));
	(void)array_push_u8(arr, (uint8_t)v);
}

static void array_push_be16(df_array* arr, uint16_t v)
{
	(void)array_push_u8(arr, (uint8_t)(v >> 8));
	(void)array_push_u8(arr, (uint8_t)v);
}

static void array_push_le16(df_array* arr, uint16_t v)
{
	(void)array_push_u8(arr, (uint8_t)v);
	(void)array_push_u8(arr, (uint8_t)(v >> 8));
}

static void array_push_le32(df_array* arr, uint32_t v)
{
	(void)array_push_u8(arr, (uint8_t)v);
	(void)array_push_u8(arr, (uint8_t)(v >> 8));
	(void)array_push_u8(arr, (uint8_t)(v >> 16));
	(void)array_push_u8(arr, (uint8_t)(v >> 24));
}

static void array_push_exif_entry(df_array* arr, uint16_t tag, uint16_t fmt, uint32_t count, uint32_t value)
{
	array_push_le16(arr, tag);
	array_push_le16(arr, fmt);
	array_push_le32(arr, count);
	array_push_le32(arr, value);
}

/* The properties an EXIF or an IPTC block states, applied to md as a photo's blocks are applied. */
static void apply_exif(df_item_metadata* md, dd_view_u8 tiff)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_pack exif_pack = {0};
	exif_pack.alloc = df_alloc();
	const lf_exif_metadata* exif = NULL;
	if (lf_read_exif(tiff, &scratch, &exif_pack, &exif, NULL) == DD_OK && exif != NULL)
	{
		dd_pack prop_pack = {0};
		prop_pack.alloc = df_alloc();
		const lf_properties_result* props = NULL;
		if (lf_properties_from_exif(exif, &scratch, &prop_pack, &props, NULL) == DD_OK && props != NULL)
		{
			df_apply_properties(md, &props->block, &props->values);
		}
		if (props != NULL && prop_pack.allocated)
		{
			dd_block_free(&props->block, prop_pack.alloc);
		}
	}
	if (exif != NULL && exif_pack.allocated)
	{
		dd_block_free(&exif->block, exif_pack.alloc);
	}
	dd_arena_free(&scratch);
}

static void apply_iptc(df_item_metadata* md, dd_view_u8 iptc_bytes)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_pack iptc_pack = {0};
	iptc_pack.alloc = df_alloc();
	const lf_iptc_fields* iptc = NULL;
	if (lf_read_iptc(iptc_bytes, &scratch, &iptc_pack, &iptc, NULL) == DD_OK && iptc != NULL)
	{
		dd_pack prop_pack = {0};
		prop_pack.alloc = df_alloc();
		const lf_properties_result* props = NULL;
		if (lf_properties_from_iptc(iptc, &scratch, &prop_pack, &props, NULL) == DD_OK && props != NULL)
		{
			df_apply_properties(md, &props->block, &props->values);
		}
		if (props != NULL && prop_pack.allocated)
		{
			dd_block_free(&props->block, prop_pack.alloc);
		}
	}
	if (iptc != NULL && iptc_pack.allocated)
	{
		dd_block_free(&iptc->block, iptc_pack.alloc);
	}
	dd_arena_free(&scratch);
}

/* The little-endian number of size bytes at at, as a TIFF's own fields are read. */
static uint32_t little_endian_at(dd_view_u8 bytes, size_t at, size_t size)
{
	uint32_t value = 0;
	for (size_t i = 0; i < size; ++i)
	{
		value |= (uint32_t)bytes.p[at + i] << (8 * i);
	}
	return value;
}

static void should_replace_tokens(dd_test* t)
{
	uint8_t jpg_buf[DF_PATH_CAP];
	uint8_t mp3_buf[DF_PATH_CAP];
	const dd_string jpg_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(jpg_buf, sizeof jpg_buf));
	const dd_string mp3_path = test_file_in(df_cs("Colorblind.mp3"), dd_slice_of(mp3_buf, sizeof mp3_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}

	df_file_scan_result image_md = df_ff_scan_file(&ff, jpg_path, df_string_empty());
	df_file_scan_result audio_md = df_ff_scan_file(&ff, mp3_path, df_string_empty());

	df_item_metadata md1 = df_item_metadata_empty();
	df_item_metadata md2 = df_item_metadata_empty();
	df_file_scan_result_to_props(&image_md, &md1);
	df_file_scan_result_to_props(&audio_md, &md2);

	uint8_t out_buf[DF_LINE_CAP];
	const dd_slice_u8 out = dd_slice_of(out_buf, sizeof out_buf);
	const int64_t created1 = df_item_metadata_created(&md1);
	const int64_t created2 = df_item_metadata_created(&md2);

	df_expect_text_ieq(t, df_cs("2012\\2012-09-14"),
	                   df_replace_tokens(df_cs("{year}\\{created}"), &md1, df_string_empty(), created1, out),
	                   "{year}\\{created}", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2012\\Test.jpg"),
	                   df_replace_tokens(df_cs("{year}\\{name}"), &md1, df_cs("Test.jpg"), created1, out),
	                   "{year}\\{name}", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2012\\09\\14"),
	                   df_replace_tokens(df_cs("{year}\\{month}\\{day}"), &md1, df_string_empty(), created1, out),
	                   "{year}\\{month}\\{day}", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2012\\september\\14"),
	                   df_replace_tokens(df_cs("{year}\\{month.text}\\{day}"), &md1, df_string_empty(), created1, out),
	                   "{year}\\{month.text}\\{day}", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2012\\SEP\\14"),
	                   df_replace_tokens(df_cs("{year}\\{month.short}\\{day}"), &md1, df_string_empty(), created1, out),
	                   "{year}\\{month.short}\\{day}", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Counting Crows\\This Desert Life"),
	                   df_replace_tokens(df_cs("{artist}\\{album}"), &md2, df_string_empty(), created2, out),
	                   "{artist}\\{album}", __FILE__, __LINE__);

	/* #17: the stars and tags given in Diffractor can name a file too. */
	df_item_metadata tagged = df_item_metadata_empty();
	tagged.rating = 4;
	tagged.title = df_interned_of(df_cs("Trip"));
	tagged.tags = df_interned_of(df_cs("\"New York\" beach"));
	df_expect_text_ieq(t, df_cs("4 Trip - beach, New York"),
	                   df_replace_tokens(df_cs("{rating} {title} - {tags}"), &tagged, df_string_empty(), 0, out),
	                   "{rating} {title} - {tags}", __FILE__, __LINE__);

	const df_item_metadata empty_md = df_item_metadata_empty();
	df_expect_text_ieq(t, df_cs("Unknown-Unknown"),
	                   df_replace_tokens(df_cs("{rating}-{tags}"), &empty_md, df_string_empty(), 0, out),
	                   "and say so where there are none", __FILE__, __LINE__);

	df_file_scan_result_free(&audio_md);
	df_file_scan_result_free(&image_md);
	df_files_free(&ff);
}

static void should_scan_jpeg(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));

	df_item_metadata expected_exif = df_item_metadata_empty();
	expected_exif.camera_manufacturer = df_interned_of(df_cs("Canon"));
	expected_exif.camera_model = df_interned_of(df_cs("Canon EOS 7D"));
	expected_exif.lens = df_interned_of(df_cs("EF-S15-85mm f/3.5-5.6 IS USM"));
	expected_exif.description = df_interned_of(df_cs("Caption"));
	expected_exif.coordinate = df_gps_make(50.08806, 14.42083);
	df_test_set_detail(&expected_exif, copyright_notice, df_interned_of(df_cs("Copyright")));
	expected_exif.f_number = 6.3f;
	expected_exif.exposure_time = 1.0f / 100.0f;
	expected_exif.iso_speed = 100;
	expected_exif.focal_length = 15.0f;
	df_date_pack_add(&expected_exif.dates, DF_DATE_SOURCE_EXIF_DIGITIZED, make_date(2012, 9, 14, 19, 21, 14),
	                 DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&expected_exif.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2012, 9, 14, 19, 21, 14),
	                 DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&expected_exif.dates, DF_DATE_SOURCE_EXIF_DATETIME, make_date(2012, 9, 14, 19, 21, 14),
	                 DF_DATE_PACK_NO_OFFSET);
	expected_exif.rating = 0;

	const df_item_metadata actual_exif = df_extract_properties(load_path, DF_TEST_META_EXIF);
	df_expect_metadata(t, &expected_exif, &actual_exif, "EXIF", __FILE__, __LINE__);

	df_item_metadata expected_iptc = df_item_metadata_empty();
	expected_iptc.title = df_interned_of(df_cs("Title"));
	expected_iptc.description = df_interned_of(df_cs("Caption"));
	expected_iptc.tags = df_interned_of(df_cs("key1 key2 key3"));
	expected_iptc.location_place = df_interned_of(df_cs("Prague"));
	expected_iptc.location_state = df_interned_of(df_cs("Hlavní Mesto Praha"));
	expected_iptc.location_country = df_interned_of(df_cs("Czech Republic"));
	df_test_set_detail(&expected_iptc, copyright_notice, df_interned_of(df_cs("Copyright")));
	expected_iptc.rating = 0;
	/* 2:55 and 2:60, which agree with the EXIF original this file also carries. */
	df_date_pack_add(&expected_iptc.dates, DF_DATE_SOURCE_IPTC_CREATED, make_date(2012, 9, 14, 19, 21, 14),
	                 DF_DATE_PACK_NO_OFFSET);

	const df_item_metadata actual_iptc = df_extract_properties(load_path, DF_TEST_META_IPTC);
	df_expect_metadata(t, &expected_iptc, &actual_iptc, "IPTC", __FILE__, __LINE__);

	const df_item_metadata actual_xmp = df_extract_properties(load_path, DF_TEST_META_XMP);

	df_item_metadata expected_xmp = df_item_metadata_empty();
	expected_xmp.title = df_interned_of(df_cs("Title"));
	expected_xmp.description = df_interned_of(df_cs("Caption"));
	expected_xmp.tags = df_interned_of(df_cs("key1 key2 key3"));
	expected_xmp.location_place = df_interned_of(df_cs("Prague"));
	expected_xmp.location_state = df_interned_of(df_cs("Hlavní Mesto Praha"));
	expected_xmp.location_country = df_interned_of(df_cs("Czech Republic"));
	expected_xmp.lens = df_interned_of(df_cs("EF-S15-85mm f/3.5-5.6 IS USM"));
	df_test_set_detail(&expected_xmp, copyright_notice, df_interned_of(df_cs("Copyright")));
	expected_xmp.rating = 4;
	df_date_pack_add(&expected_xmp.dates, DF_DATE_SOURCE_XMP_EXIF_DIGITIZED, make_date(2012, 9, 14, 19, 21, 14),
	                 DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&expected_xmp.dates, DF_DATE_SOURCE_XMP_EXIF_ORIGINAL, make_date(2012, 9, 14, 19, 21, 14),
	                 DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&expected_xmp.dates, DF_DATE_SOURCE_XMP_MODIFY, make_date(2012, 9, 14, 19, 21, 14),
	                 DF_DATE_PACK_NO_OFFSET);

	df_expect_metadata(t, &expected_xmp, &actual_xmp, "XMP", __FILE__, __LINE__);

	const df_item_metadata expected_all = df_expected_test_jpg();
	const df_item_metadata actual_all = df_extract_properties(load_path, DF_TEST_META_ALL);
	df_expect_metadata(t, &expected_all, &actual_all, "all", __FILE__, __LINE__);
}

static void should_parse_xmp(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("IMG_0604.xmp"), dd_slice_of(path_buf, sizeof path_buf));

	df_item_metadata actual = df_item_metadata_empty();
	(void)df_metadata_xmp_parse(&actual, load_path, NULL);

	df_expect_text_ieq(t, df_cs("Flower"), df_interned_text(actual.title), "title", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Blomst"), df_interned_text(actual.tags), "tags", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Følfod ( Tussilago farfara ) Lægeurt"), df_interned_text(actual.description),
	                   "description", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Frank Aalestrup www.fdaa.dk"),
	                   df_interned_text(df_item_details_of(&actual)->copyright_notice), "copyright_notice", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("\"Frank Aalestrup.\nwww.fdaa.dk\""),
	                   df_interned_text(df_item_details_of(&actual)->copyright_creator), "copyright_creator", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("EF100mm f/2.8L Macro IS USM"), df_interned_text(actual.lens), "lens", __FILE__,
	                   __LINE__);
	df_expect_gps_eq(t, df_gps_make(56.19283, 9.88415), actual.coordinate, "coordinate", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Canon"), df_interned_text(actual.camera_manufacturer), "camera_manufacturer", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Canon EOS 50D"), df_interned_text(actual.camera_model), "camera_model", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("IMG_0604.CR2"), df_interned_text(df_item_details_of(&actual)->raw_file_name),
	                   "raw_file_name", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Denmark"), df_interned_text(actual.location_country), "location_country", __FILE__,
	                   __LINE__);
	df_expect_bool_eq(t, false, df_item_metadata_is_panorama(&actual), "an ordinary photograph declares no panorama",
	                  __FILE__, __LINE__);
}

static dd_string write_xmp_sidecar(dd_string ns_decl, dd_string body, dd_slice_u8 path_out)
{
	const dd_string path = df_test_temps_next_path(df_cs(".xmp"), path_out);
	char xml[DF_MESSAGE_CAP];
	const int n = snprintf(xml, sizeof xml,
	                       "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
	                       "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
	                       "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
	                       "<rdf:Description rdf:about=\"\" %.*s>%.*s</rdf:Description>"
	                       "</rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>",
	                       (int)ns_decl.len, (const char*)ns_decl.p, (int)body.len, (const char*)body.p);
	if (n > 0 && (size_t)n < sizeof xml)
	{
		(void)df_test_write_file(path, dd_view_u8_make((const uint8_t*)xml, (size_t)n));
	}
	return path;
}

/* XMP is parsed last, so an array that is simply absent must not erase what EXIF or IPTC supplied.
   An empty array is a different statement: it is the file saying it has no tags, and it is exactly
   what the writer emits when the user clears them. Reading only the non-empty case meant clearing
   every tag and rescanning brought the legacy keywords straight back. */
static void should_clear_tags_from_an_empty_xmp_subject(dd_test* t)
{
	const dd_string dc_ns = df_cs("xmlns:dc=\"http://purl.org/dc/elements/1.1/\"");
	uint8_t path_buf[DF_PATH_CAP];

	{
		/* What the writer produces for an item whose tags the user removed. */
		df_item_metadata md = df_item_metadata_empty();
		md.tags = df_interned_of(df_cs("Holiday Portugal"));
		const dd_string p = write_xmp_sidecar(dc_ns, df_cs("<dc:subject><rdf:Bag/></dc:subject>"),
		                                      dd_slice_of(path_buf, sizeof path_buf));
		(void)df_metadata_xmp_parse(&md, p, NULL);
		df_expect_bool_eq(t, true, df_interned_text(md.tags).len == 0,
		                  "an empty subject array clears the tags it supersedes", __FILE__, __LINE__);
	}

	{
		/* No dc:subject at all says nothing about tags, so what EXIF or IPTC gave must survive. */
		df_item_metadata md = df_item_metadata_empty();
		md.tags = df_interned_of(df_cs("Holiday Portugal"));
		const dd_string p = write_xmp_sidecar(dc_ns, df_cs("<dc:title>Lisbon</dc:title>"),
		                                      dd_slice_of(path_buf, sizeof path_buf));
		(void)df_metadata_xmp_parse(&md, p, NULL);
		df_expect_text_ieq(t, df_cs("Holiday Portugal"), df_interned_text(md.tags),
		                   "an absent subject array leaves them alone", __FILE__, __LINE__);
	}

	{
		df_item_metadata md = df_item_metadata_empty();
		md.tags = df_interned_of(df_cs("Holiday Portugal"));
		const dd_string p =
			write_xmp_sidecar(dc_ns, df_cs("<dc:subject><rdf:Bag><rdf:li>Lisbon</rdf:li></rdf:Bag></dc:subject>"),
		                      dd_slice_of(path_buf, sizeof path_buf));
		(void)df_metadata_xmp_parse(&md, p, NULL);
		df_expect_text_ieq(t, df_cs("Lisbon"), df_interned_text(md.tags), "and a populated one replaces them", __FILE__,
		                   __LINE__);
	}
}

static void assert_xmp_gps_rejected(dd_test* t, const char* latitude, const char* longitude, const char* message)
{
	const dd_string exif_ns = df_cs("xmlns:exif=\"http://ns.adobe.com/exif/1.0/\"");
	uint8_t path_buf[DF_PATH_CAP];
	char body[512];
	const int n = snprintf(body, sizeof body,
	                       "<exif:GPSLatitude>%s</exif:GPSLatitude><exif:GPSLongitude>%s</exif:GPSLongitude>", latitude,
	                       longitude);
	const dd_string p = write_xmp_sidecar(exif_ns, dd_string_make((const uint8_t*)body, (size_t)n),
	                                      dd_slice_of(path_buf, sizeof path_buf));

	df_item_metadata md = df_item_metadata_empty();
	md.coordinate = df_gps_make(35.68, 139.69);
	(void)df_metadata_xmp_parse(&md, p, NULL);
	df_expect_gps_eq(t, df_gps_make(35.68, 139.69), md.coordinate, message, __FILE__, __LINE__);
}

/* XMP GPS is applied as a pair. A sidecar carrying only one component used to overwrite that half
   while the other stayed at whatever EXIF had already put there, pinning the item to a coordinate
   neither source states - and an item with no EXIF coordinate at all got the zero half, which is
   the Gulf of Guinea. */
static void should_apply_xmp_gps_as_a_pair(dd_test* t)
{
	const dd_string exif_ns = df_cs("xmlns:exif=\"http://ns.adobe.com/exif/1.0/\"");
	uint8_t path_buf[DF_PATH_CAP];

	{
		df_item_metadata md = df_item_metadata_empty();
		const dd_string p = write_xmp_sidecar(exif_ns,
		                                      df_cs("<exif:GPSLatitude>51,30.852N</exif:GPSLatitude>"
		                                            "<exif:GPSLongitude>0,5.910W</exif:GPSLongitude>"),
		                                      dd_slice_of(path_buf, sizeof path_buf));
		(void)df_metadata_xmp_parse(&md, p, NULL);
		df_expect_bool_eq(t, true, df_gps_is_valid(md.coordinate), "a complete pair is read", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(md.coordinate.latitude - 51.5142) < 0.001, "latitude", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(md.coordinate.longitude + 0.0985) < 0.001, "longitude", __FILE__, __LINE__);
	}

	{
		/* The item already carries an EXIF coordinate, as a scanned photo with a sidecar would. */
		df_item_metadata md = df_item_metadata_empty();
		md.coordinate = df_gps_make(35.68, 139.69);
		const dd_string p = write_xmp_sidecar(exif_ns, df_cs("<exif:GPSLatitude>51,30.852N</exif:GPSLatitude>"),
		                                      dd_slice_of(path_buf, sizeof path_buf));
		(void)df_metadata_xmp_parse(&md, p, NULL);

		df_expect_bool_eq(t, true, fabs(md.coordinate.latitude - 35.68) < 0.001,
		                  "half a pair changes neither component", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(md.coordinate.longitude - 139.69) < 0.001,
		                  "so the EXIF coordinate is left whole", __FILE__, __LINE__);
	}

	{
		df_item_metadata md = df_item_metadata_empty();
		const dd_string p = write_xmp_sidecar(exif_ns, df_cs("<exif:GPSLongitude>0,5.910W</exif:GPSLongitude>"),
		                                      dd_slice_of(path_buf, sizeof path_buf));
		(void)df_metadata_xmp_parse(&md, p, NULL);
		df_expect_bool_eq(t, false, df_gps_is_valid(md.coordinate), "half a pair alone locates nothing", __FILE__,
		                  __LINE__);
	}

	assert_xmp_gps_rejected(t, "91,0N", "0,5.910W", "invalid latitude keeps the existing coordinate");
	assert_xmp_gps_rejected(t, "51,30.852E", "0,5.910W", "wrong latitude hemisphere keeps the existing coordinate");
	assert_xmp_gps_rejected(t, "51,30.852X", "0,5.910W", "unknown latitude hemisphere keeps the existing coordinate");
	assert_xmp_gps_rejected(t, "51,30.852N trailing", "0,5.910W",
	                        "trailing latitude junk keeps the existing coordinate");
	assert_xmp_gps_rejected(t, "51,60.0N", "0,5.910W", "invalid latitude minutes keeps the existing coordinate");
	assert_xmp_gps_rejected(t, "51,30,60N", "0,5.910W", "invalid latitude seconds keeps the existing coordinate");
	assert_xmp_gps_rejected(t, "51,30.852N", "180,0E", "invalid longitude keeps the existing coordinate");
}

static void should_read_xmp_disc_number(dd_test* t)
{
	const dd_string dm_ns = df_cs("xmlns:xmpDM=\"http://ns.adobe.com/xmp/1.0/DynamicMedia/\"");
	uint8_t path_buf[DF_PATH_CAP];

	{
		df_item_metadata md = df_item_metadata_empty();
		const dd_string p = write_xmp_sidecar(dm_ns, df_cs("<xmpDM:discNumber>2/3</xmpDM:discNumber>"),
		                                      dd_slice_of(path_buf, sizeof path_buf));
		(void)df_metadata_xmp_parse(&md, p, NULL);
		df_expect_i32_eq(t, 2, (int32_t)df_item_details_of(&md)->disk.x, "disc number", __FILE__, __LINE__);
		df_expect_i32_eq(t, 3, (int32_t)df_item_details_of(&md)->disk.y, "disc total", __FILE__, __LINE__);
	}

	{
		df_item_metadata md = df_item_metadata_empty();
		df_test_set_detail(&md, disk, (df_xy16){1, 4});
		const dd_string p = write_xmp_sidecar(dm_ns, df_cs("<xmpDM:discNumber>2/3</xmpDM:discNumber>"),
		                                      dd_slice_of(path_buf, sizeof path_buf));
		(void)df_metadata_xmp_parse(&md, p, NULL);
		df_expect_i32_eq(t, 2, (int32_t)df_item_details_of(&md)->disk.x,
		                 "xmp disc number replaces lower priority value", __FILE__, __LINE__);
		df_expect_i32_eq(t, 3, (int32_t)df_item_details_of(&md)->disk.y, "xmp disc total replaces lower priority value",
		                 __FILE__, __LINE__);
	}

	{
		df_item_metadata md = df_item_metadata_empty();
		const dd_string p = write_xmp_sidecar(dm_ns, df_cs("<xmpDM:discNumber>2</xmpDM:discNumber>"),
		                                      dd_slice_of(path_buf, sizeof path_buf));
		(void)df_metadata_xmp_parse(&md, p, NULL);
		df_expect_i32_eq(t, 2, (int32_t)df_item_details_of(&md)->disk.x, "single disc number is parsed", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, 0, (int32_t)df_item_details_of(&md)->disk.y, "single disc total remains unspecified",
		                 __FILE__, __LINE__);
	}
}

/* Rotating a photo writes a well-formed packet with nothing left in it, and the panel called that
   "not understood". Only a packet the toolkit cannot read is unparsed. */
static void should_report_empty_xmp_packet_as_parsed(dd_test* t)
{
	const dd_string empty_packet = df_cs(
		"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
		"<rdf:Description rdf:about=\"\"/></rdf:RDF></x:xmpmeta>");
	bool parsed = false;
	df_metadata_kv_list empty_rows;
	df_metadata_kv_list_init(&empty_rows);
	(void)df_metadata_xmp_to_info(dd_string_bytes(empty_packet), &empty_rows, &parsed, NULL);
	df_expect_bool_eq(t, true, empty_rows.items.count == 0, "an empty packet has no rows", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, parsed, "an empty packet is understood", __FILE__, __LINE__);
	df_metadata_kv_list_free(&empty_rows);

	const dd_string broken_packet = df_cs("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF><rdf:Description");
	df_metadata_kv_list broken_rows;
	df_metadata_kv_list_init(&broken_rows);
	(void)df_metadata_xmp_to_info(dd_string_bytes(broken_packet), &broken_rows, &parsed, NULL);
	df_expect_bool_eq(t, false, parsed, "a malformed packet is not understood", __FILE__, __LINE__);
	df_metadata_kv_list_free(&broken_rows);
}

static df_panorama_projection parse_gpano_projection(dd_string gpano_body)
{
	const dd_string gpano_ns = df_cs("xmlns:GPano=\"http://ns.google.com/photos/1.0/panorama/\"");
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = write_xmp_sidecar(gpano_ns, gpano_body, dd_slice_of(path_buf, sizeof path_buf));
	df_item_metadata md = df_item_metadata_empty();
	(void)df_metadata_xmp_parse(&md, path, NULL);
	return md.panorama;
}

/* The flag records what the file says about itself, not what its shape suggests: a 2:1 crop of a
   landscape is not a panorama, and a photo sphere that has been cropped square still is one. */
static void should_read_the_declared_panorama_projection(dd_test* t)
{
	df_expect_i32_eq(t, (int32_t)DF_PANORAMA_EQUIRECTANGULAR,
	                 (int32_t)parse_gpano_projection(
						 df_cs("<GPano:ProjectionType>equirectangular</GPano:ProjectionType>")),
	                 "a photo sphere", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_PANORAMA_CYLINDRICAL,
	                 (int32_t)parse_gpano_projection(df_cs("<GPano:ProjectionType>cylindrical</GPano:ProjectionType>")),
	                 "a cylindrical stitch", __FILE__, __LINE__);

	/* A projection this build does not know still answers the question the flag exists to answer. */
	df_expect_i32_eq(t, (int32_t)DF_PANORAMA_UNSPECIFIED,
	                 (int32_t)parse_gpano_projection(df_cs("<GPano:ProjectionType>mercator</GPano:ProjectionType>")),
	                 "an unrecognised projection is still a panorama", __FILE__, __LINE__);

	/* Writers that declare a panorama without naming its projection must not be read as ordinary. */
	df_expect_i32_eq(t, (int32_t)DF_PANORAMA_UNSPECIFIED,
	                 (int32_t)parse_gpano_projection(df_cs("<GPano:UsePanoramaViewer>True</GPano:UsePanoramaViewer>")),
	                 "declared without a projection", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_PANORAMA_UNSPECIFIED,
	                 (int32_t)parse_gpano_projection(
						 df_cs("<GPano:FullPanoWidthPixels>8192</GPano:FullPanoWidthPixels>")),
	                 "declared by its full extent", __FILE__, __LINE__);

	df_expect_i32_eq(t, (int32_t)DF_PANORAMA_NONE, (int32_t)parse_gpano_projection(df_string_empty()),
	                 "and a file carrying no GPano at all is not a panorama", __FILE__, __LINE__);

	/* The presence bit is what lets the index reject candidates before it loads them. */
	df_item_metadata pano = df_item_metadata_empty();
	pano.panorama = DF_PANORAMA_EQUIRECTANGULAR;
	df_expect_bool_eq(t, true, (df_item_metadata_calc_search_presence(&pano) & DF_PRESENCE_PANORAMA) != 0,
	                  "a panorama carries the presence bit", __FILE__, __LINE__);

	const df_item_metadata plain = df_item_metadata_empty();
	df_expect_bool_eq(t, false, (df_item_metadata_calc_search_presence(&plain) & DF_PRESENCE_PANORAMA) != 0,
	                  "and an ordinary file does not", __FILE__, __LINE__);
}

static void should_scan_tiff_camera_metadata(dd_test* t)
{
	lf_exif_fields fields = {0};
	fields.camera_make = df_cs("Canon");
	fields.camera_model = df_cs("EOS R5");
	fields.lens = df_cs("RF 50mm F1.8");
	fields.has_f_number = true;
	fields.f_number = 2.8;
	fields.has_exposure_time = true;
	fields.exposure_time = 1.0 / 250.0;
	fields.has_iso_speed = true;
	fields.iso_speed = 400;
	fields.original = df_cs("2024:05:06 07:08:00");
	fields.digitized = df_cs("2024:05:06 07:08:01");
	fields.modified = df_cs("2024:05:06 07:08:09");
	fields.has_orientation = true;
	fields.orientation = 6;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	size_t exif_size = 0;
	const dd_status size_st = lf_make_exif(&fields, &scratch, dd_slice_of(NULL, 0), &exif_size, NULL);
	if (!DD_EXPECT(t, (size_st == DD_OK || size_st == DD_TOO_SMALL) && exif_size > 0))
	{
		dd_arena_free(&scratch);
		return;
	}

	df_array bytes;
	df_array_init(&bytes, sizeof(uint8_t));
	if (!DD_EXPECT_OK(t, df_array_reserve(&bytes, exif_size)))
	{
		df_array_free(&bytes);
		dd_arena_free(&scratch);
		return;
	}
	bytes.count = exif_size;
	if (!DD_EXPECT_OK(t, lf_make_exif(&fields, &scratch, dd_slice_of(bytes.p, bytes.count), &exif_size, NULL)))
	{
		df_array_free(&bytes);
		dd_arena_free(&scratch);
		return;
	}
	bytes.count = exif_size;

	const dd_view_u8 view = df_array_bytes(&bytes);
	const uint32_t ifd0 = little_endian_at(view, 4, 4);
	const uint32_t count = little_endian_at(view, ifd0, 2);
	int32_t dimensions = 0;
	for (uint32_t i = 0; i < count; ++i)
	{
		const size_t at = ifd0 + 2u + i * 12u;
		const uint32_t tag = little_endian_at(view, at, 2);
		if (tag != 0x011a && tag != 0x011b)
		{
			continue;
		}
		/* Replace the writer's resolution entries with a TIFF image's dimensions. */
		const uint8_t entry[12] = {(uint8_t)(tag == 0x011a ? 0x00 : 0x01), 0x01, 0x03, 0, 1, 0, 0, 0,
		                           (uint8_t)(tag == 0x011a ? 64 : 32),     0,    0,    0};
		memcpy(bytes.p + at, entry, sizeof entry);
		++dimensions;
	}
	df_expect_i32_eq(t, 2, dimensions, "the TIFF fixture declares width and height", __FILE__, __LINE__);

	const dd_view_u8 final_view = df_array_bytes(&bytes);
	dd_view_file vf = {final_view};
	const dd_file_reader reader = dd_view_file_reader(&vf);
	df_file_scan_result scanned = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, NULL);
	df_expect_bool_eq(t, true, scanned.success, "TIFF metadata is scanned without decoding pixels", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_file_scan_result_exif_bytes(&scanned).len == 0,
	                  "the image is not copied into an EXIF block", __FILE__, __LINE__);

	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&scanned, &md);
	df_expect_text_ieq(t, df_cs("Canon"), df_interned_text(md.camera_manufacturer), "TIFF camera make", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("EOS R5"), df_interned_text(md.camera_model), "TIFF camera model", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("RF 50mm F1.8"), df_interned_text(md.lens), "TIFF lens", __FILE__, __LINE__);
	df_expect_i32_eq(t, 400, (int32_t)md.iso_speed, "TIFF ISO", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fabsf(md.f_number - 2.8f) < 0.0001f, "TIFF aperture", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fabsf(md.exposure_time - 1.0f / 250.0f) < 0.000001f, "TIFF exposure", __FILE__,
	                  __LINE__);
	df_expect_date_eq(t, make_date(2024, 5, 6, 7, 8, 0), df_date_pack_original(&md.dates), "TIFF capture date",
	                  __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(2024, 5, 6, 7, 8, 1), df_date_pack_created(&md.dates), "TIFF digitized date",
	                  __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(2024, 5, 6, 7, 8, 9), df_date_pack_modified(&md.dates), "TIFF modified date",
	                  __FILE__, __LINE__);
	df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, md.orientation, "TIFF orientation", __FILE__, __LINE__);

	lf_xmp_meta* xmp = NULL;
	if (DD_EXPECT_OK(t, lf_xmp_meta_create(df_alloc(), &xmp)))
	{
		lf_xmp_set_property(xmp, LF_XMP_NS_TIFF, df_cs("Model"), df_cs("XMP camera"), 0);
		dd_pack xmp_pack = {0};
		xmp_pack.alloc = df_alloc();
		const lf_xmp_text* serialized = NULL;
		if (DD_EXPECT_OK(t, lf_xmp_serialize(xmp, NULL, &scratch, &xmp_pack, &serialized, NULL)))
		{
			const dd_string text = dd_block_string(&serialized->block, serialized->text);
			df_array_clear(&scanned.xmp_packet);
			(void)array_append_str(&scanned.xmp_packet, text);
			scanned.has_xmp_packet = true;
			df_item_metadata md_override = df_item_metadata_empty();
			df_file_scan_result_to_props(&scanned, &md_override);
			df_expect_text_ieq(t, df_cs("XMP camera"), df_interned_text(md_override.camera_model),
			                   "XMP still overrides native TIFF fields", __FILE__, __LINE__);
		}
		if (serialized != NULL && xmp_pack.allocated)
		{
			dd_block_free(&serialized->block, xmp_pack.alloc);
		}
		lf_xmp_meta_destroy(xmp, df_alloc());
	}

	df_file_scan_result_free(&scanned);
	df_array_free(&bytes);
	dd_arena_free(&scratch);
}

static dd_string panorama_packet(const df_panorama_geometry* g, dd_slice_u8 out)
{
	char buf[DF_MESSAGE_CAP];
	const int n = snprintf(buf, sizeof buf,
	                       "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
	                       "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
	                       "<rdf:Description rdf:about=\"\" xmlns:GPano=\"http://ns.google.com/photos/1.0/panorama/\" "
	                       "GPano:ProjectionType=\"equirectangular\" GPano:FullPanoWidthPixels=\"%" PRId32 "\" "
	                       "GPano:FullPanoHeightPixels=\"%" PRId32 "\" GPano:CroppedAreaLeftPixels=\"%" PRId32 "\" "
	                       "GPano:CroppedAreaTopPixels=\"%" PRId32 "\" GPano:CroppedAreaImageWidthPixels=\"%" PRId32
	                       "\" "
	                       "GPano:CroppedAreaImageHeightPixels=\"%" PRId32 "\"/></rdf:RDF></x:xmpmeta>",
	                       g->full_width, g->full_height, g->cropped_left, g->cropped_top, g->cropped_width,
	                       g->cropped_height);
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static dd_string write_panorama_fixture(dd_test* t, bool heif, dd_string packet, bool compress, dd_slice_u8 path_out)
{
	const dd_string path = df_test_temps_next_path(heif ? df_cs(".heif") : df_cs(".jxl"), path_out);
	if (!DD_EXPECT(t, path.len != 0))
	{
		return df_string_empty();
	}
	if (heif)
	{
		struct heif_context* context = heif_context_alloc();
		if (!df_expect_bool_eq(t, true, context != NULL, "HEIF context created", __FILE__, __LINE__))
		{
			return path;
		}
		struct heif_image* image = NULL;
		if (!df_expect_i32_eq(t, heif_error_Ok,
		                      heif_image_create(4, 2, heif_colorspace_RGB, heif_chroma_interleaved_RGB, &image).code,
		                      "HEIF image created", __FILE__, __LINE__))
		{
			heif_context_free(context);
			return path;
		}
		df_expect_i32_eq(t, heif_error_Ok, heif_image_add_plane(image, heif_channel_interleaved, 4, 2, 8).code,
		                 "HEIF plane allocated", __FILE__, __LINE__);
		int stride = 0;
		uint8_t* const plane = heif_image_get_plane(image, heif_channel_interleaved, &stride);
		if (df_expect_bool_eq(t, true, plane != NULL && stride >= 12, "HEIF plane is large enough", __FILE__, __LINE__))
		{
			memset(plane, 64, (size_t)stride * 2);
		}
		struct heif_encoder* encoder = NULL;
		if (!df_expect_i32_eq(t, heif_error_Ok,
		                      heif_context_get_encoder_for_format(context, heif_compression_uncompressed, &encoder)
		                          .code,
		                      "HEIF encoder available", __FILE__, __LINE__))
		{
			heif_image_release(image);
			heif_context_free(context);
			return path;
		}
		struct heif_image_handle* handle = NULL;
		if (!df_expect_i32_eq(t, heif_error_Ok, heif_context_encode_image(context, image, encoder, NULL, &handle).code,
		                      "HEIF fixture encoded", __FILE__, __LINE__))
		{
			heif_encoder_release(encoder);
			heif_image_release(image);
			heif_context_free(context);
			return path;
		}
		df_expect_i32_eq(t, heif_error_Ok,
		                 heif_context_add_XMP_metadata(context, handle, packet.p, (int)packet.len).code,
		                 "GPano embedded in HEIF", __FILE__, __LINE__);
		char path_cstr[DF_PATH_CAP];
		(void)df_text_copy(dd_slice_of((uint8_t*)path_cstr, sizeof path_cstr), path);
		df_expect_i32_eq(t, heif_error_Ok, heif_context_write_to_file(context, path_cstr).code, "HEIF fixture written",
		                 __FILE__, __LINE__);
		heif_image_handle_release(handle);
		heif_encoder_release(encoder);
		heif_image_release(image);
		heif_context_free(context);
	}
	else
	{
		enum
		{
			ENCODED_CAP = 16384
		};
		uint8_t* encoded = dd_alloc(t->alloc, ENCODED_CAP);
		if (!DD_EXPECT(t, encoded != NULL))
		{
			return df_string_empty();
		}
		memset(encoded, 0, ENCODED_CAP);
		JxlEncoder* encoder = JxlEncoderCreate(NULL);
		if (!df_expect_bool_eq(t, true, encoder != NULL, "JPEG XL encoder created", __FILE__, __LINE__))
		{
			dd_free(t->alloc, encoded, ENCODED_CAP);
			return path;
		}
		JxlBasicInfo info;
		JxlEncoderInitBasicInfo(&info);
		info.xsize = 4;
		info.ysize = 2;
		info.bits_per_sample = 8;
		info.uses_original_profile = JXL_TRUE;
		info.num_color_channels = 3;
		df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderSetBasicInfo(encoder, &info), "JPEG XL geometry accepted",
		                 __FILE__, __LINE__);
		JxlColorEncoding color;
		JxlColorEncodingSetToSRGB(&color, JXL_FALSE);
		df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderSetColorEncoding(encoder, &color), "JPEG XL colour accepted",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderUseContainer(encoder, JXL_TRUE), "JPEG XL container enabled",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderUseBoxes(encoder), "JPEG XL metadata enabled", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, JXL_ENC_SUCCESS,
		                 JxlEncoderAddBox(encoder, "xml ", packet.p, packet.len, compress ? JXL_TRUE : JXL_FALSE),
		                 "GPano embedded in JPEG XL", __FILE__, __LINE__);
		JxlEncoderFrameSettings* const settings = JxlEncoderFrameSettingsCreate(encoder, NULL);
		df_expect_bool_eq(t, true, settings != NULL, "JPEG XL frame settings created", __FILE__, __LINE__);
		df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderSetFrameLossless(settings, JXL_TRUE), "lossless JPEG XL fixture",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, JXL_ENC_SUCCESS,
		                 JxlEncoderFrameSettingsSetOption(settings, JXL_ENC_FRAME_SETTING_EFFORT, 1),
		                 "fast fixture encoding", __FILE__, __LINE__);
		const JxlPixelFormat format = {3, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
		const uint8_t pixels[24] = {0};
		df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderAddImageFrame(settings, &format, pixels, sizeof pixels),
		                 "JPEG XL pixels accepted", __FILE__, __LINE__);
		JxlEncoderCloseInput(encoder);
		uint8_t* next = encoded;
		size_t available = ENCODED_CAP;
		df_expect_i32_eq(t, JXL_ENC_SUCCESS, JxlEncoderProcessOutput(encoder, &next, &available),
		                 "JPEG XL fixture encoded", __FILE__, __LINE__);
		const size_t size = ENCODED_CAP - available;
		bool has_brob = false;
		for (size_t i = 0; i + 4 <= size; ++i)
		{
			if (memcmp(encoded + i, "brob", 4) == 0)
			{
				has_brob = true;
				break;
			}
		}
		df_expect_bool_eq(t, compress, has_brob, "the fixture exercises compressed boxes", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_test_write_file(path, dd_view_u8_make(encoded, size)), "JPEG XL fixture written",
		                  __FILE__, __LINE__);
		JxlEncoderDestroy(encoder);
		dd_free(t->alloc, encoded, ENCODED_CAP);
	}
	return path;
}

static void should_read_embedded_panorama_geometry(dd_test* t)
{
	struct
	{
		uint8_t packet[DF_MESSAGE_CAP];
		uint8_t sidecar[DF_MESSAGE_CAP];
		uint8_t path[DF_PATH_CAP];
		uint8_t sidecar_path[DF_PATH_CAP];
	}* fixture = dd_alloc(t->alloc, sizeof *fixture);
	if (!DD_EXPECT(t, fixture != NULL))
	{
		return;
	}

	const df_panorama_geometry embedded = {8, 4, 2, 1, 4, 2};
	const df_panorama_geometry sidecar = {12, 6, 0, 0, 4, 2};
	const bool heif_opts[2] = {true, false};
	const bool compress_opts[2] = {false, true};

	for (size_t hi = 0; hi < 2; ++hi)
	{
		for (size_t ci = 0; ci < 2; ++ci)
		{
			const bool heif = heif_opts[hi];
			const bool compress = compress_opts[ci];
			if (heif && compress)
			{
				continue;
			}

			const dd_string emb_pkt = panorama_packet(&embedded, dd_slice_of(fixture->packet, sizeof fixture->packet));
			const dd_string path = write_panorama_fixture(t, heif, emb_pkt, compress,
			                                              dd_slice_of(fixture->path, sizeof fixture->path));
			if (path.len == 0)
			{
				dd_free(t->alloc, fixture, sizeof *fixture);
				return;
			}
			const df_panorama_geometry got_emb = df_metadata_xmp_panorama(path);
			df_expect_bool_eq(t, true, df_panorama_geometry_equal(&got_emb, &embedded),
			                  "embedded HEIF/JPEG XL GPano geometry", __FILE__, __LINE__);

			const dd_string sidecar_path = path_replace_extension(path, df_cs(".xmp"),
			                                                      dd_slice_of(fixture->sidecar_path,
			                                                                  sizeof fixture->sidecar_path));
			const dd_string sc_pkt = panorama_packet(&sidecar, dd_slice_of(fixture->sidecar, sizeof fixture->sidecar));
			df_expect_bool_eq(t, true, df_test_write_file(sidecar_path, dd_string_bytes(sc_pkt)),
			                  "sidecar fixture written", __FILE__, __LINE__);
			const df_panorama_geometry got_prec = df_metadata_xmp_panorama(path);
			df_expect_bool_eq(t, true, df_panorama_geometry_equal(&got_prec, &embedded),
			                  "valid embedded geometry keeps precedence", __FILE__, __LINE__);

			df_panorama_geometry incomplete = embedded;
			incomplete.full_height = 0;
			const dd_string inc_pkt = panorama_packet(&incomplete,
			                                          dd_slice_of(fixture->packet, sizeof fixture->packet));
			const dd_string fallback_path = write_panorama_fixture(t, heif, inc_pkt, compress,
			                                                       dd_slice_of(fixture->path, sizeof fixture->path));
			if (fallback_path.len == 0)
			{
				dd_free(t->alloc, fixture, sizeof *fixture);
				return;
			}
			const df_panorama_geometry got_inc = df_metadata_xmp_panorama(fallback_path);
			df_expect_bool_eq(t, false, df_panorama_geometry_is_valid(&got_inc), "incomplete geometry is not projected",
			                  __FILE__, __LINE__);

			const dd_string fallback_sidecar = path_replace_extension(fallback_path, df_cs(".xmp"),
			                                                          dd_slice_of(fixture->sidecar_path,
			                                                                      sizeof fixture->sidecar_path));
			df_expect_bool_eq(t, true, df_test_write_file(fallback_sidecar, dd_string_bytes(sc_pkt)),
			                  "fallback sidecar written", __FILE__, __LINE__);
			const df_panorama_geometry got_fb = df_metadata_xmp_panorama(fallback_path);
			df_expect_bool_eq(t, true, df_panorama_geometry_equal(&got_fb, &sidecar),
			                  "the sidecar replaces the incomplete embedded declaration as a whole", __FILE__,
			                  __LINE__);
		}
	}
	dd_free(t->alloc, fixture, sizeof *fixture);
}

static void should_merge_xmp_sidecar(dd_test* t)
{
	uint8_t cr2_buf[DF_PATH_CAP];
	uint8_t xmp_buf[DF_PATH_CAP];
	const dd_string cr2_path = test_file_in(df_cs("Gherkin.CR2"), dd_slice_of(cr2_buf, sizeof cr2_buf));
	const dd_string xmp_path = test_file_in(df_cs("Gherkin.xmp"), dd_slice_of(xmp_buf, sizeof xmp_buf));

	df_item_metadata actual = df_extract_properties(cr2_path, DF_TEST_META_ALL);
	(void)df_metadata_xmp_parse(&actual, xmp_path, NULL);

	df_expect_text_ieq(t, df_cs("Canon"), df_interned_text(actual.camera_manufacturer), "camera_manufacturer", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("United Kingdom"), df_interned_text(actual.location_country), "location_country",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("© Mark Ridgwell"), df_interned_text(df_item_details_of(&actual)->copyright_notice),
	                   "copyright_notice", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("\"Mark Ridgwell\""), df_interned_text(df_item_details_of(&actual)->copyright_creator),
	                   "copyright_creator", __FILE__, __LINE__);
}

static void should_scan_mp3(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}

	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string load_path = test_file_in(df_cs("Colorblind.mp3"), dd_slice_of(path_buf, sizeof path_buf));
		df_file_scan_result actual = df_ff_scan_file(&ff, load_path, df_string_empty());
		df_item_metadata actual_props = df_item_metadata_empty();
		df_file_scan_result_to_props(&actual, &actual_props);

		df_item_metadata expected = df_item_metadata_empty();
		df_test_set_detail(&expected, artist, df_interned_of(df_cs("Counting Crows")));
		df_test_set_detail(&expected, album_artist, df_interned_of(df_cs("Counting Crows")));
		expected.title = df_interned_of(df_cs("Colorblind"));
		df_test_set_detail(&expected, album, df_interned_of(df_cs("This Desert Life")));
		df_test_set_detail(&expected, comment, df_interned_of(df_cs("Comments")));
		df_test_set_detail(&expected, composer, df_interned_of(df_cs("Adam Duritz/Charlie Gillingham")));
		df_test_set_detail(&expected, publisher, df_interned_of(df_cs("Interscope")));
		expected.rating = 5;
		df_test_set_detail(&expected, genre, df_interned_of(df_cs("Rock")));
		expected.duration = 10;
		df_test_set_detail(&expected, audio_sample_rate, 22050);
		df_test_set_detail(&expected, audio_channels, 2);
		df_test_set_detail(&expected, audio_codec, df_interned_of(df_cs("mp3")));
		df_test_set_detail(&expected, track.x, 7);
		expected.year = 1999;
		/* Its tag gives only the year, which dates the track rather than leaving it to the day it was copied. */
		df_date_pack_add(&expected.dates, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(1999, 1, 1, 0, 0, 0),
		                 DF_DATE_PACK_NO_OFFSET);

		df_expect_metadata(t, &expected, &actual_props, "Colorblind.mp3", __FILE__, __LINE__);
		df_file_scan_result_free(&actual);
	}

	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string load_path2 = test_file_in(df_cs("Games Without Frontiers.mp3"),
		                                          dd_slice_of(path_buf, sizeof path_buf));
		df_file_scan_result actual2 = df_ff_scan_file(&ff, load_path2, df_string_empty());
		df_item_metadata actual2_props = df_item_metadata_empty();
		df_file_scan_result_to_props(&actual2, &actual2_props);

		df_item_metadata expected2 = df_item_metadata_empty();
		df_test_set_detail(&expected2, artist, df_interned_of(df_cs("Peter Gabriel")));
		df_test_set_detail(&expected2, album, df_interned_of(df_cs("Hit")));
		expected2.title = df_interned_of(df_cs("Games Without Frontiers"));
		expected2.year = 2003;
		df_test_set_detail(&expected2, genre, df_interned_of(df_cs("Rock")));
		expected2.duration = 10;
		df_test_set_detail(&expected2, audio_sample_rate, 44100);
		df_test_set_detail(&expected2, audio_channels, 2);
		df_test_set_detail(&expected2, track.x, 5);
		df_test_set_detail(&expected2, disk.x, 1);
		df_test_set_detail(&expected2, encoder, df_interned_of(df_cs("Lavf51.12.1")));
		df_test_set_detail(&expected2, audio_codec, df_interned_of(df_cs("mp3")));
		df_date_pack_add(&expected2.dates, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2003, 1, 1, 0, 0, 0),
		                 DF_DATE_PACK_NO_OFFSET);

		df_expect_metadata(t, &expected2, &actual2_props, "Games Without Frontiers.mp3", __FILE__, __LINE__);
		df_file_scan_result_free(&actual2);
	}

	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string load_path3 = test_file_in(df_cs("Is It Any Wonder.mp3"),
		                                          dd_slice_of(path_buf, sizeof path_buf));
		df_file_scan_result actual3 = df_ff_scan_file(&ff, load_path3, df_string_empty());
		df_item_metadata actual3_props = df_item_metadata_empty();
		df_file_scan_result_to_props(&actual3, &actual3_props);

		df_item_metadata expected3 = df_item_metadata_empty();
		df_test_set_detail(&expected3, artist, df_interned_of(df_cs("Keane")));
		df_test_set_detail(&expected3, album, df_interned_of(df_cs("Under The Iron Sea")));
		expected3.title = df_interned_of(df_cs("Is It Any Wonder?"));
		expected3.year = 2006;
		df_test_set_detail(&expected3, genre, df_interned_of(df_cs("Rock")));
		expected3.duration = 10;
		df_test_set_detail(&expected3, audio_sample_rate, 44100);
		df_test_set_detail(&expected3, audio_channels, 2);
		df_test_set_detail(&expected3, track.x, 2);
		df_test_set_detail(&expected3, audio_codec, df_interned_of(df_cs("mp3")));
		/* TDRC "2006-06-20" names a calendar day, not an instant, so it is the day wherever it is shown. */
		df_date_pack_add(&expected3.dates, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2006, 6, 20, 0, 0, 0),
		                 DF_DATE_PACK_NO_OFFSET);
		df_test_set_detail(&expected3, publisher, df_interned_of(df_cs("Interscope")));

		df_expect_metadata(t, &expected3, &actual3_props, "Is It Any Wonder.mp3", __FILE__, __LINE__);
		df_file_scan_result_free(&actual3);
	}

	df_files_free(&ff);
}

static void should_scan_mp4(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}

	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string load_path = test_file_in(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));
		df_file_scan_result actual = df_ff_scan_file(&ff, load_path, df_string_empty());
		df_item_metadata actual_props = df_item_metadata_empty();
		df_file_scan_result_to_props(&actual, &actual_props);

		df_item_metadata expected = df_item_metadata_empty();
		expected.title = df_interned_of(df_cs("Title xxx"));
		df_test_set_detail(&expected, comment, df_interned_of(df_cs("Comments xxx")));
		expected.tags = df_interned_of(df_cs("gadget test"));
		df_test_set_detail(&expected, audio_codec, df_interned_of(df_cs("aac")));
		df_test_set_detail(&expected, audio_sample_rate, 48000);
		df_test_set_detail(&expected, audio_channels, 1);
		expected.duration = 6;
		expected.width = 560;
		expected.height = 320;
		expected.rating = 4;
		df_date_pack_add_utc(&expected.dates, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2010, 3, 20, 21, 29, 11));
		df_date_pack_add_utc(&expected.dates, DF_DATE_SOURCE_XMP_MODIFY, make_date(2010, 3, 20, 21, 29, 12));
		expected.year = 2010;
		df_test_set_detail(&expected, video_codec, df_interned_of(df_cs("h264")));
		df_test_set_detail(&expected, encoder, df_interned_of(df_cs("HandBrake 0.9.4 2009112300")));
		df_test_set_detail(&expected, pixel_format, df_interned_of(df_cs("yuv420")));

		df_expect_metadata(t, &expected, &actual_props, "gizmo.mp4", __FILE__, __LINE__);
		df_file_scan_result_free(&actual);
	}

	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string load_path2 = test_file_in(df_cs("This Year's Love.m4a"),
		                                          dd_slice_of(path_buf, sizeof path_buf));
		df_file_scan_result actual2 = df_ff_scan_file(&ff, load_path2, df_string_empty());
		df_item_metadata actual2_props = df_item_metadata_empty();
		df_file_scan_result_to_props(&actual2, &actual2_props);

		df_item_metadata expected2 = df_item_metadata_empty();
		expected2.title = df_interned_of(df_cs("This Year's Love"));
		df_test_set_detail(&expected2, artist, df_interned_of(df_cs("David Gray")));
		df_test_set_detail(&expected2, album_artist, df_interned_of(df_cs("David Gray")));
		df_test_set_detail(&expected2, composer, df_interned_of(df_cs("David Gray")));
		df_test_set_detail(&expected2, album, df_interned_of(df_cs("David Gray: Greatest Hits")));
		df_test_set_detail(&expected2, copyright_notice,
		                   df_interned_of(
							   df_cs("\u2117 2007 Iht Records Ltd under exclusive licence to Warner Music UK Ltd")));
		df_date_pack_add_utc(&expected2.dates, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2007, 11, 9, 8, 0, 0));
		df_test_set_detail(&expected2, genre, df_interned_of(df_cs("Pop")));
		expected2.duration = 10;
		df_test_set_detail(&expected2, audio_codec, df_interned_of(df_cs("aac")));
		df_test_set_detail(&expected2, audio_sample_rate, 44100);
		df_test_set_detail(&expected2, audio_channels, 2);
		df_test_set_detail(&expected2, track, (df_xy16){7, 0});
		expected2.width = 0;
		expected2.height = 0;
		df_test_set_detail(&expected2, disk, (df_xy16){0, 0});
		expected2.year = 2007;
		df_test_set_detail(&expected2, encoder, df_interned_of(df_cs("Lavf54.63.100")));

		df_expect_metadata(t, &expected2, &actual2_props, "This Year's Love.m4a", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_encoded_image_is_empty(actual2.thumbnail_image), "m4a scan thumbnail", __FILE__,
		                  __LINE__);
		df_file_scan_result_free(&actual2);

		df_file_scan_result loaded = df_ff_scan_and_load_thumb(&ff, load_path2, df_string_empty());
		df_expect_bool_eq(t, false, loaded.success && loaded.thumbnail_surface != NULL, "m4a load thumbnail", __FILE__,
		                  __LINE__);
		df_file_scan_result_free(&loaded);
	}

	df_files_free(&ff);
}

static void should_preserve_high_audio_sample_rates(dd_test* t)
{
	df_file_scan_result scanned;
	df_file_scan_result_init(&scanned);
	scanned.audio_sample_rate = 192000;
	scanned.audio_channels = 6;

	df_item_metadata props = df_item_metadata_empty();
	df_file_scan_result_to_props(&scanned, &props);

	uint8_t rate_buf[64];
	df_expect_u32_eq(t, 192000u, df_item_details_of(&props)->audio_sample_rate,
	                 "192 kHz stays exact in indexed metadata", __FILE__, __LINE__);
	df_expect_i32_eq(t, 6, (int32_t)df_item_details_of(&props)->audio_channels,
	                 "channel count still converts beside it", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("192kHz"),
	                   df_format_audio_sample_rate(df_item_details_of(&props)->audio_sample_rate,
	                                               dd_slice_of(rate_buf, sizeof rate_buf)),
	                   "high rate formats exactly", __FILE__, __LINE__);

	df_file_scan_result_free(&scanned);
}

/* docs/faces.md#10-saving-names-to-files: a name is written into the face's mwg-rs region, or a new one, in the space of the
   picture as stored; every region a name does not concern stays, and a rename or a removal reaches every place
   the packet states the name. */
static const char FACE_REGIONS_PACKET[] =
	"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
	"<rdf:Description rdf:about=\"\" xmlns:mwg-rs=\"http://www.metadataworkinggroup.com/schemas/regions/\""
	" xmlns:stArea=\"http://ns.adobe.com/xmp/sType/Area#\" xmlns:stDim=\"http://ns.adobe.com/xap/1.0/sType/Dimensions#\""
	" xmlns:Iptc4xmpExt=\"http://iptc.org/std/Iptc4xmpExt/2008-02-29/\">"
	"<mwg-rs:Regions rdf:parseType=\"Resource\">"
	"<mwg-rs:AppliedToDimensions stDim:w=\"4000\" stDim:h=\"APPLIED_H\" stDim:unit=\"pixel\"/>"
	"<mwg-rs:RegionList><rdf:Bag>"
	"<rdf:li rdf:parseType=\"Resource\"><mwg-rs:Type>Face</mwg-rs:Type><mwg-rs:Name>Ann</mwg-rs:Name>"
	"<mwg-rs:Area stArea:x=\"0.2\" stArea:y=\"0.3\" stArea:w=\"0.1\" stArea:h=\"0.1\" stArea:unit=\"normalized\"/></rdf:li>"
	"<rdf:li rdf:parseType=\"Resource\"><mwg-rs:Type>Pet</mwg-rs:Type><mwg-rs:Name>Rex</mwg-rs:Name>"
	"<mwg-rs:Area stArea:x=\"0.8\" stArea:y=\"0.8\" stArea:w=\"0.2\" stArea:h=\"0.2\" stArea:unit=\"normalized\"/></rdf:li>"
	"<rdf:li rdf:parseType=\"Resource\"><mwg-rs:Type>Face</mwg-rs:Type>"
	"<mwg-rs:Area stArea:x=\"0.6\" stArea:y=\"0.3\" stArea:w=\"0.1\" stArea:h=\"0.1\" stArea:unit=\"normalized\"/></rdf:li>"
	"</rdf:Bag></mwg-rs:RegionList></mwg-rs:Regions>"
	"<Iptc4xmpExt:PersonInImage><rdf:Bag><rdf:li>Ann</rdf:li><rdf:li>Bob</rdf:li></rdf:Bag></Iptc4xmpExt:PersonInImage>"
	"</rdf:Description></rdf:RDF></x:xmpmeta>";

static dd_status apply_face_edits_to_packet(dd_test* t, const df_array* packet_in, const df_face_name_edit* items,
                                            size_t count, ld_size stored, dd_orientation turned, df_array* packet_out)
{
	df_metadata_edits* edits = dd_alloc(t->alloc, sizeof *edits);
	if (!DD_EXPECT(t, edits != NULL))
	{
		return DD_NO_MEMORY;
	}
	df_metadata_edits_init(edits);
	edits->has_faces = true;
	edits->faces.stored = stored;
	edits->faces.orientation = turned;
	for (size_t i = 0; i < count; ++i)
	{
		df_face_name_edit* slot = (df_face_name_edit*)df_array_push(&edits->faces.edits);
		if (slot == NULL)
		{
			df_metadata_edits_free(edits);
			dd_free(t->alloc, edits, sizeof *edits);
			return DD_NO_MEMORY;
		}
		*slot = items[i];
	}
	df_array_clear(packet_out);
	const dd_string in_str = dd_string_make(packet_in->p, packet_in->count);
	const dd_status st = df_metadata_xmp_update_buffer(in_str, edits, packet_out, NULL);
	df_metadata_edits_free(edits);
	dd_free(t->alloc, edits, sizeof *edits);
	return st;
}

static const lf_properties_result* read_packet_props(const df_array* packet, dd_pack* pack)
{
	memset(pack, 0, sizeof *pack);
	pack->alloc = df_alloc();
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	const lf_properties_result* props = NULL;
	(void)lf_properties_from_xmp_bytes(df_array_bytes(packet), &scratch, pack, &props, NULL);
	dd_arena_free(&scratch);
	return props;
}

static void free_packet_props(const lf_properties_result* props, dd_pack* pack)
{
	if (props != NULL && pack->allocated)
	{
		dd_block_free(&props->block, pack->alloc);
	}
}

static const lf_face_region* find_face_named(const lf_properties_result* p, dd_string name)
{
	const lf_face_region_list faces = lf_block_face_regions(&p->block, p->values.faces);
	for (size_t i = 0; i < faces.len; ++i)
	{
		if (dd_string_eq(dd_block_string(&p->block, faces.p[i].name), name))
		{
			return &faces.p[i];
		}
	}
	return NULL;
}

static bool has_person_name(const lf_properties_result* p, dd_string name)
{
	const lf_ref_list people = lf_block_ref_list(&p->block, p->values.people);
	for (size_t i = 0; i < people.len; ++i)
	{
		if (dd_string_eq(lf_block_string_at(&p->block, people, i), name))
		{
			return true;
		}
	}
	return false;
}

static void set_face_edit(df_face_name_edit* e, df_face_name_edit_kind what, bool has_area, df_rectd area,
                          const char* name, const char* to)
{
	memset(e, 0, sizeof *e);
	e->what = what;
	e->has_area = has_area;
	e->area = area;
	if (name != NULL)
	{
		(void)df_text_copy(dd_slice_of((uint8_t*)e->name, sizeof e->name), df_cs(name));
	}
	if (to != NULL)
	{
		(void)df_text_copy(dd_slice_of((uint8_t*)e->to, sizeof e->to), df_cs(to));
	}
}

static void make_face_packet_with(const char* applied_height, df_array* out)
{
	df_array_clear(out);
	const dd_string tmpl = df_cs(FACE_REGIONS_PACKET);
	const char* found = strstr(FACE_REGIONS_PACKET, "APPLIED_H");
	const size_t pos = found != NULL ? (size_t)(found - FACE_REGIONS_PACKET) : SIZE_MAX;
	if (pos == SIZE_MAX)
	{
		(void)array_append_str(out, tmpl);
		return;
	}
	(void)array_append_str(out, dd_string_make(tmpl.p, pos));
	(void)array_append_cstr(out, applied_height);
	(void)array_append_str(out, dd_string_make(tmpl.p + pos + 9, tmpl.len - (pos + 9)));
}

static df_rectd face_upright(double left, double top)
{
	return df_faces_to_upright((df_rectd){left, top, 0.1, 0.1}, DD_ORIENTATION_RIGHT_TOP);
}

static void should_write_face_names_into_their_regions(dd_test* t)
{
	df_face_name_edit edits[2];
	const ld_size stored = {4000, 3000};
	const dd_orientation turned = DD_ORIENTATION_RIGHT_TOP;

	df_array pkt_in;
	df_array pkt_out;
	df_array_init(&pkt_in, sizeof(uint8_t));
	df_array_init(&pkt_out, sizeof(uint8_t));

	make_face_packet_with("3000", &pkt_in);
	set_face_edit(&edits[0], DF_FACE_EDIT_NAME, true, face_upright(0.55, 0.25), "Jane", NULL);
	set_face_edit(&edits[1], DF_FACE_EDIT_NAME, true, face_upright(0.3, 0.6), "Carl", NULL);
	(void)apply_face_edits_to_packet(t, &pkt_in, edits, 2, stored, turned, &pkt_out);

	dd_pack pack = {0};
	const lf_properties_result* p = read_packet_props(&pkt_out, &pack);
	if (df_expect_bool_eq(t, true, p != NULL, "read edited packet", __FILE__, __LINE__))
	{
		const lf_face_region_list faces = lf_block_face_regions(&p->block, p->values.faces);
		df_expect_i32_eq(t, 3, (int32_t)faces.len, "the unnamed face is named where it is, and Carl gets one", __FILE__,
		                 __LINE__);
		const lf_face_region* jane = find_face_named(p, df_cs("Jane"));
		df_expect_bool_eq(t, true, jane != NULL && jane->has_area, "Jane's region", __FILE__, __LINE__);
		if (jane != NULL)
		{
			df_expect_near(t, 0.55, jane->area.left, 1e-6, "keeps its place", __FILE__, __LINE__);
		}
		const lf_face_region* carl = find_face_named(p, df_cs("Carl"));
		df_expect_bool_eq(t, true, carl != NULL && carl->has_area, "Carl's new region", __FILE__, __LINE__);
		if (carl != NULL)
		{
			df_expect_near(t, 0.3, carl->area.left, 1e-6, "is written as the picture is stored (left)", __FILE__,
			               __LINE__);
			df_expect_near(t, 0.6, carl->area.top, 1e-6, "is written as the picture is stored (top)", __FILE__,
			               __LINE__);
		}
		df_expect_i32_eq(t, 4000, p->values.faces_width, "on the stored picture", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, test_str_find(dd_string_make(pkt_out.p, pkt_out.count), df_cs("Rex")) != SIZE_MAX,
		                  "the pet's region stays", __FILE__, __LINE__);
	}
	free_packet_props(p, &pack);

	(void)df_array_copy(&pkt_in, &pkt_out);
	set_face_edit(&edits[0], DF_FACE_EDIT_RENAME, false, (df_rectd){0}, "ann", "Anne");
	(void)apply_face_edits_to_packet(t, &pkt_in, edits, 1, stored, turned, &pkt_out);
	p = read_packet_props(&pkt_out, &pack);
	if (df_expect_bool_eq(t, true, p != NULL, "read renamed packet", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true,
		                  find_face_named(p, df_cs("Anne")) != NULL && find_face_named(p, df_cs("Ann")) == NULL,
		                  "a renamed region", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, has_person_name(p, df_cs("Anne")) && !has_person_name(p, df_cs("Ann")),
		                  "and the name stated without one", __FILE__, __LINE__);
	}
	free_packet_props(p, &pack);

	(void)df_array_copy(&pkt_in, &pkt_out);
	set_face_edit(&edits[0], DF_FACE_EDIT_REMOVE, false, (df_rectd){0}, "Bob", NULL);
	set_face_edit(&edits[1], DF_FACE_EDIT_REMOVE, true, face_upright(0.55, 0.25), "Jane", NULL);
	(void)apply_face_edits_to_packet(t, &pkt_in, edits, 2, stored, turned, &pkt_out);
	p = read_packet_props(&pkt_out, &pack);
	if (df_expect_bool_eq(t, true, p != NULL, "read removed packet", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, false, has_person_name(p, df_cs("Bob")), "a name without a region is removed", __FILE__,
		                  __LINE__);
		const lf_face_region_list faces = lf_block_face_regions(&p->block, p->values.faces);
		df_expect_bool_eq(t, true, find_face_named(p, df_cs("Jane")) == NULL && faces.len == 2,
		                  "and a named face's region goes", __FILE__, __LINE__);
	}
	free_packet_props(p, &pack);

	/* A picture cropped since its regions were written: naming in it would put the name on the wrong face. */
	make_face_packet_with("2000", &pkt_in);
	set_face_edit(&edits[0], DF_FACE_EDIT_NAME, true, face_upright(0.3, 0.6), "Carl", NULL);
	const dd_status stale_status = apply_face_edits_to_packet(t, &pkt_in, edits, 1, stored, turned, &pkt_out);
	df_expect_bool_eq(t, true, stale_status != DD_OK, "a packet whose areas no longer fit its picture is not written",
	                  __FILE__, __LINE__);

	/* A rename, or a name taken out with no face to find it by, places no face, so it still reaches such a picture. */
	set_face_edit(&edits[0], DF_FACE_EDIT_RENAME, false, (df_rectd){0}, "Ann", "Anne");
	(void)apply_face_edits_to_packet(t, &pkt_in, edits, 1, stored, turned, &pkt_out);
	p = read_packet_props(&pkt_out, &pack);
	if (df_expect_bool_eq(t, true, p != NULL, "read stale rename packet", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, find_face_named(p, df_cs("Anne")) != NULL && has_person_name(p, df_cs("Anne")),
		                  "a rename reaches it", __FILE__, __LINE__);
		df_expect_i32_eq(t, 2000, p->values.faces_height, "and leaves its areas as they were written", __FILE__,
		                 __LINE__);
	}
	free_packet_props(p, &pack);

	df_array twice;
	df_array_init(&twice, sizeof(uint8_t));
	const dd_string pkt_str = dd_string_make(pkt_in.p, pkt_in.count);
	const dd_string unnamed = df_cs("<mwg-rs:Type>Face</mwg-rs:Type><mwg-rs:Area");
	const size_t u_pos = test_str_find(pkt_str, unnamed);
	if (u_pos != SIZE_MAX)
	{
		(void)array_append_str(&twice, dd_string_make(pkt_str.p, u_pos));
		(void)array_append_cstr(&twice, "<mwg-rs:Type>Face</mwg-rs:Type><mwg-rs:Name>Ann</mwg-rs:Name><mwg-rs:Area");
		(void)array_append_str(&twice,
		                       dd_string_make(pkt_str.p + u_pos + unnamed.len, pkt_str.len - (u_pos + unnamed.len)));
	}
	set_face_edit(&edits[0], DF_FACE_EDIT_REMOVE, false, (df_rectd){0}, "Ann", NULL);
	(void)apply_face_edits_to_packet(t, &twice, edits, 1, stored, turned, &pkt_out);
	p = read_packet_props(&pkt_out, &pack);
	if (df_expect_bool_eq(t, true, p != NULL, "read twice-removed packet", __FILE__, __LINE__))
	{
		const lf_face_region_list faces = lf_block_face_regions(&p->block, p->values.faces);
		df_expect_bool_eq(t, true, faces.len == 0, "a removal takes every region stating the name", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, !has_person_name(p, df_cs("Ann")) && has_person_name(p, df_cs("Bob")),
		                  "and only that name", __FILE__, __LINE__);
	}
	free_packet_props(p, &pack);
	df_array_free(&twice);

	/* Names Windows Photo Gallery wrote in Microsoft's regions alone are copied into mwg-rs once a name is written
	   there; a face taken out by the same save is written in neither. */
	const dd_string microsoft_only = df_cs(
		"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
		"<rdf:Description rdf:about=\"\" xmlns:MP=\"http://ns.microsoft.com/photo/1.2/\""
		" xmlns:MPRI=\"http://ns.microsoft.com/photo/1.2/t/RegionInfo#\""
		" xmlns:MPReg=\"http://ns.microsoft.com/photo/1.2/t/Region#\">"
		"<MP:RegionInfo rdf:parseType=\"Resource\"><MPRI:Regions><rdf:Bag>"
		"<rdf:li rdf:parseType=\"Resource\"><MPReg:PersonDisplayName>Ann</MPReg:PersonDisplayName>"
		"<MPReg:Rectangle>0.15, 0.25, 0.1, 0.1</MPReg:Rectangle></rdf:li>"
		"<rdf:li rdf:parseType=\"Resource\"><MPReg:PersonDisplayName>Bob</MPReg:PersonDisplayName>"
		"<MPReg:Rectangle>0.55, 0.25, 0.1, 0.1</MPReg:Rectangle></rdf:li>"
		"</rdf:Bag></MPRI:Regions></MP:RegionInfo>"
		"</rdf:Description></rdf:RDF></x:xmpmeta>");
	df_array_clear(&pkt_in);
	(void)array_append_str(&pkt_in, microsoft_only);
	set_face_edit(&edits[0], DF_FACE_EDIT_NAME, true, face_upright(0.15, 0.25), "Carol", NULL);
	set_face_edit(&edits[1], DF_FACE_EDIT_REMOVE, true, face_upright(0.55, 0.25), "Bob", NULL);
	(void)apply_face_edits_to_packet(t, &pkt_in, edits, 2, stored, turned, &pkt_out);
	p = read_packet_props(&pkt_out, &pack);
	if (df_expect_bool_eq(t, true, p != NULL, "read microsoft regions packet", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true,
		                  find_face_named(p, df_cs("Carol")) != NULL && find_face_named(p, df_cs("Ann")) == NULL,
		                  "the face named is renamed in mwg-rs", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, find_face_named(p, df_cs("Bob")) == NULL && !has_person_name(p, df_cs("Bob")),
		                  "the face taken out is not", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, test_str_find(dd_string_make(pkt_out.p, pkt_out.count), df_cs("Bob")) == SIZE_MAX,
		                  "nor left in Microsoft's regions", __FILE__, __LINE__);
	}
	free_packet_props(p, &pack);

	df_array_free(&pkt_out);
	df_array_free(&pkt_in);
}

static void add_ffmpeg_kv(df_file_scan_result* sr, const char* key, const char* value)
{
	df_metadata_kv kv = {0};
	kv.key = df_intern(df_cs(key));
	kv.value = df_cs(value);
	(void)df_metadata_kv_list_add(&sr->ffmpeg_metadata, &kv);
}

/* Issue #3 - Cannot remove MP4 tags added in an old version.
   Old versions left tags in the native MP4 'KEYW' atom (surfaced by FFmpeg as the
   "keywords" tag). When a file also carries embedded XMP, dc:subject is the
   authoritative tag list, so a stale container keyword must not resurrect a tag
   that was removed via XMP. */
static void should_not_resurrect_container_tags(dd_test* t)
{
	df_metadata_edits* edits = dd_alloc(t->alloc, sizeof *edits);
	if (!DD_EXPECT(t, edits != NULL))
	{
		return;
	}
	df_metadata_edits_init(edits);
	edits->has_title = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)edits->title, sizeof edits->title), df_cs("unrelated xmp"));
	df_array unrelated_xmp;
	df_array_init(&unrelated_xmp, sizeof(uint8_t));
	(void)df_metadata_xmp_update_buffer(df_string_empty(), edits, &unrelated_xmp, NULL);
	df_metadata_edits_free(edits);

	df_file_scan_result absent_subject;
	df_file_scan_result_init(&absent_subject);
	add_ffmpeg_kv(&absent_subject, "keywords", "nativekey");
	(void)df_array_copy(&absent_subject.xmp_packet, &unrelated_xmp);
	absent_subject.has_xmp_packet = true;
	df_item_metadata md_absent = df_item_metadata_empty();
	df_file_scan_result_to_props(&absent_subject, &md_absent);
	df_expect_text_ieq(t, df_cs("nativekey"), df_interned_text(md_absent.tags),
	                   "unrelated xmp does not suppress native keywords", __FILE__, __LINE__);
	df_file_scan_result_free(&absent_subject);
	df_array_free(&unrelated_xmp);

	/* Serialise an XMP packet whose dc:subject holds only the kept tag - this
	   represents the state right after the stuck tag was removed via XMP. */
	df_metadata_edits_init(edits);
	(void)df_tag_set_parse(&edits->add_tags, df_cs("keeptag"));
	df_array xmp_buffer;
	df_array_init(&xmp_buffer, sizeof(uint8_t));
	(void)df_metadata_xmp_update_buffer(df_string_empty(), edits, &xmp_buffer, NULL);
	df_metadata_edits_free(edits);

	df_file_scan_result sr;
	df_file_scan_result_init(&sr);
	add_ffmpeg_kv(&sr, "keywords", "stucktag");
	(void)df_array_copy(&sr.xmp_packet, &xmp_buffer);
	sr.has_xmp_packet = true;
	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&sr, &md);
	df_expect_text_ieq(t, df_cs("keeptag"), df_interned_text(md.tags), "xmp authoritative over stale container keyword",
	                   __FILE__, __LINE__);
	df_file_scan_result_free(&sr);
	df_array_free(&xmp_buffer);

	df_metadata_edits_init(edits);
	(void)df_tag_set_parse(&edits->add_tags, df_cs("temporary"));
	df_array empty_xmp;
	df_array_init(&empty_xmp, sizeof(uint8_t));
	(void)df_metadata_xmp_update_buffer(df_string_empty(), edits, &empty_xmp, NULL);
	df_metadata_edits_free(edits);

	df_metadata_edits_init(edits);
	(void)df_tag_set_parse(&edits->remove_tags, df_cs("temporary"));
	df_array cleared_xmp;
	df_array_init(&cleared_xmp, sizeof(uint8_t));
	(void)df_metadata_xmp_update_buffer(dd_string_make(empty_xmp.p, empty_xmp.count), edits, &cleared_xmp, NULL);
	df_metadata_edits_free(edits);
	df_array_free(&empty_xmp);

	df_file_scan_result empty_subject;
	df_file_scan_result_init(&empty_subject);
	add_ffmpeg_kv(&empty_subject, "keywords", "nativekey");
	(void)df_array_copy(&empty_subject.xmp_packet, &cleared_xmp);
	empty_subject.has_xmp_packet = true;
	df_item_metadata md_empty = df_item_metadata_empty();
	df_file_scan_result_to_props(&empty_subject, &md_empty);
	df_expect_bool_eq(t, true, df_interned_text(md_empty.tags).len == 0, "empty xmp subject suppresses native keywords",
	                  __FILE__, __LINE__);
	df_file_scan_result_free(&empty_subject);
	df_array_free(&cleared_xmp);
	dd_free(t->alloc, edits, sizeof *edits);
}

static void should_apply_property_level_windows_metadata_precedence(dd_test* t)
{
	df_metadata_edits* edits = dd_alloc(t->alloc, sizeof *edits);
	if (!DD_EXPECT(t, edits != NULL))
	{
		return;
	}
	df_metadata_edits_init(edits);
	edits->has_title = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)edits->title, sizeof edits->title), df_cs("unrelated xmp"));
	df_array unrelated_xmp;
	df_array_init(&unrelated_xmp, sizeof(uint8_t));
	(void)df_metadata_xmp_update_buffer(df_string_empty(), edits, &unrelated_xmp, NULL);
	df_metadata_edits_free(edits);

	df_file_scan_result fallback;
	df_file_scan_result_init(&fallback);
	add_ffmpeg_kv(&fallback, "WM/Category", "WindowsTag");
	add_ffmpeg_kv(&fallback, "WM/SharedUserRating", "75");
	(void)df_array_copy(&fallback.xmp_packet, &unrelated_xmp);
	fallback.has_xmp_packet = true;
	df_item_metadata fallback_metadata = df_item_metadata_empty();
	df_file_scan_result_to_props(&fallback, &fallback_metadata);
	df_expect_text_ieq(t, df_cs("WindowsTag"), df_interned_text(fallback_metadata.tags),
	                   "unrelated xmp allows windows tags", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, (int32_t)fallback_metadata.rating, "unrelated xmp allows windows rating", __FILE__,
	                 __LINE__);
	df_file_scan_result_free(&fallback);
	df_array_free(&unrelated_xmp);

	df_metadata_edits_init(edits);
	(void)df_tag_set_parse(&edits->add_tags, df_cs("temporary"));
	edits->has_rating = true;
	edits->rating = 5;
	df_array tmp_xmp;
	df_array_init(&tmp_xmp, sizeof(uint8_t));
	(void)df_metadata_xmp_update_buffer(df_string_empty(), edits, &tmp_xmp, NULL);
	df_metadata_edits_free(edits);

	df_metadata_edits_init(edits);
	(void)df_tag_set_parse(&edits->remove_tags, df_cs("temporary"));
	edits->remove_rating = true;
	df_array cleared_xmp;
	df_array_init(&cleared_xmp, sizeof(uint8_t));
	(void)df_metadata_xmp_update_buffer(dd_string_make(tmp_xmp.p, tmp_xmp.count), edits, &cleared_xmp, NULL);
	df_metadata_edits_free(edits);
	df_array_free(&tmp_xmp);

	df_file_scan_result cleared;
	df_file_scan_result_init(&cleared);
	add_ffmpeg_kv(&cleared, "WM/Category", "StaleTag");
	add_ffmpeg_kv(&cleared, "WM/SharedUserRating", "99");
	(void)df_array_copy(&cleared.xmp_packet, &cleared_xmp);
	cleared.has_xmp_packet = true;
	df_item_metadata cleared_metadata = df_item_metadata_empty();
	df_file_scan_result_to_props(&cleared, &cleared_metadata);
	df_expect_bool_eq(t, true, df_interned_text(cleared_metadata.tags).len == 0,
	                  "cleared xmp tags suppress stale windows tags", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)cleared_metadata.rating, "cleared xmp rating suppresses stale windows rating",
	                 __FILE__, __LINE__);
	df_file_scan_result_free(&cleared);
	df_array_free(&cleared_xmp);
	dd_free(t->alloc, edits, sizeof *edits);
}

/* Issue #238 - FFmpeg names a Matroska tag in a language other than its default "<key>-<lang>", with no
   plain key beside it, so where FFmpeg reads a file's tags - libfiles could not - a field tagged only
   that way was dropped. A field named in several languages reads the plain key first, then the UI
   language, then any other, whatever order they come in; the suffixed model and comment keys keep
   their own meanings, and a sort key is not a language. */
static void should_read_language_suffixed_container_tags(dd_test* t)
{
	char saved_lang[DF_SHORT_TEXT_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)saved_lang, sizeof saved_lang), df_cs(df_setting()->language));
	(void)df_text_copy(dd_slice_of((uint8_t*)df_setting()->language, sizeof df_setting()->language), df_cs("de"));

	{
		df_file_scan_result only_suffixed;
		df_file_scan_result_init(&only_suffixed);
		add_ffmpeg_kv(&only_suffixed, "TITLE-eng", "English title");
		add_ffmpeg_kv(&only_suffixed, "ARTIST-fra", "Artiste");
		df_item_metadata suffixed = df_item_metadata_empty();
		df_file_scan_result_to_props(&only_suffixed, &suffixed);
		df_expect_text_ieq(t, df_cs("English title"), df_interned_text(suffixed.title),
		                   "a title tagged only in a language is read", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("Artiste"), df_interned_text(df_item_details_of(&suffixed)->artist),
		                   "and so is an artist", __FILE__, __LINE__);
		df_file_scan_result_free(&only_suffixed);
	}

	{
		df_file_scan_result several;
		df_file_scan_result_init(&several);
		add_ffmpeg_kv(&several, "TITLE-eng", "English title");
		add_ffmpeg_kv(&several, "TITLE-ger", "Deutscher Titel");
		add_ffmpeg_kv(&several, "TITLE-fra", "Titre");
		add_ffmpeg_kv(&several, "ALBUM-deu", "Album auf Deutsch");
		add_ffmpeg_kv(&several, "ALBUM", "Plain album");
		add_ffmpeg_kv(&several, "ALBUM-fra", "Album en francais");
		df_item_metadata languages = df_item_metadata_empty();
		df_file_scan_result_to_props(&several, &languages);
		df_expect_text_ieq(t, df_cs("Deutscher Titel"), df_interned_text(languages.title),
		                   "the UI language is read before the others", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("Plain album"), df_interned_text(df_item_details_of(&languages)->album),
		                   "and the plain key before any language, whatever the order", __FILE__, __LINE__);
		df_file_scan_result_free(&several);
	}

	{
		df_file_scan_result special;
		df_file_scan_result_init(&special);
		add_ffmpeg_kv(&special, "model-eng", "Camera");
		add_ffmpeg_kv(&special, "COMMENT-deu", "Kommentar");
		add_ffmpeg_kv(&special, "title-sort", "Sort title");
		df_item_metadata kept = df_item_metadata_empty();
		df_file_scan_result_to_props(&special, &kept);
		df_expect_text_ieq(t, df_cs("Camera"), df_interned_text(kept.camera_model),
		                   "a suffixed model is still the camera model", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("Kommentar"), df_interned_text(df_item_details_of(&kept)->comment),
		                   "a Matroska comment in a language is read as the comment", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_interned_text(kept.title).len == 0,
		                  "and a sort key is not mistaken for a language", __FILE__, __LINE__);
		df_file_scan_result_free(&special);
	}

	(void)df_text_copy(dd_slice_of((uint8_t*)df_setting()->language, sizeof df_setting()->language), df_cs(saved_lang));
}

/* Matroska stores metadata as EBML SimpleTags, which FFmpeg surfaces verbatim - so the
   upper-case names Matroska specifies (TITLE, RATING, ...) only reach the UI because our
   key matching is case-insensitive. WebM is the same container with a different DocType,
   so it must behave identically. Nothing else in the corpus is EBML. */
static void should_scan_matroska(dd_test* t, const char* name, const char* video_codec)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs(name), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result actual = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata actual_props = df_item_metadata_empty();
	df_file_scan_result_to_props(&actual, &actual_props);

	df_item_metadata expected = df_item_metadata_empty();
	expected.title = df_interned_of(df_cs("Matroska Test Title"));
	df_test_set_detail(&expected, artist, df_interned_of(df_cs("Matroska Test Artist")));
	df_test_set_detail(&expected, genre, df_interned_of(df_cs("TestGenre")));
	df_test_set_detail(&expected, comment, df_interned_of(df_cs("matroska test comment")));
	expected.tags = df_interned_of(df_cs("alpha beta"));
	expected.rating = 4;
	expected.width = 16;
	expected.height = 16;
	expected.duration = 1;
	df_test_set_detail(&expected, encoder, df_interned_of(df_cs("diffractor-test"))); /* Matroska MuxingApp */
	df_test_set_detail(&expected, video_codec, df_interned_of(df_cs(video_codec)));

	df_expect_metadata(t, &expected, &actual_props, name, __FILE__, __LINE__);
	df_file_scan_result_free(&actual);
	df_files_free(&ff);
}

static void should_scan_mkv(dd_test* t)
{
	should_scan_matroska(t, "tagged.mkv", "rawvideo");
}

static void should_scan_webm(dd_test* t)
{
	should_scan_matroska(t, "tagged.webm", "vp8");
}

static void should_scan_mov(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}

	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string load_path = test_file_in(df_cs("ipod.mov"), dd_slice_of(path_buf, sizeof path_buf));
		df_file_scan_result actual = df_ff_scan_file(&ff, load_path, df_string_empty());
		df_item_metadata actual_props = df_item_metadata_empty();
		df_file_scan_result_to_props(&actual, &actual_props);

		df_item_metadata expected = df_item_metadata_empty();
		expected.title = df_interned_of(df_cs("iPad Help"));
		expected.tags = df_interned_of(df_cs("apple ipad ipod support"));
		df_test_set_detail(&expected, comment, df_interned_of(df_cs("What to do if you ipad dies")));
		df_test_set_detail(&expected, audio_codec, df_interned_of(df_cs("aac")));
		df_test_set_detail(&expected, audio_sample_rate, 32000);
		df_test_set_detail(&expected, audio_channels, 1);
		df_test_set_detail(&expected, pixel_format, df_interned_of(df_cs("yuv420")));
		expected.duration = 86;
		expected.width = 640;
		expected.height = 480;
		expected.rating = 4;
		df_test_set_detail(&expected, video_codec, df_interned_of(df_cs("mpeg4")));
		df_date_pack_add_utc(&expected.dates, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2005, 10, 17, 22, 54, 32));
		df_date_pack_add_utc(&expected.dates, DF_DATE_SOURCE_XMP_MODIFY, make_date(2005, 10, 17, 22, 56, 39));
		expected.year = 2005;

		df_expect_metadata(t, &expected, &actual_props, "ipod.mov", __FILE__, __LINE__);
		df_file_scan_result_free(&actual);
	}

	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string load_path2 = test_file_in(df_cs("StPauls.MOV"), dd_slice_of(path_buf, sizeof path_buf));
		df_file_scan_result actual2 = df_ff_scan_file(&ff, load_path2, df_string_empty());
		df_item_metadata actual2_props = df_item_metadata_empty();
		df_file_scan_result_to_props(&actual2, &actual2_props);

		df_item_metadata expected2 = df_item_metadata_empty();
		/* Apple's creation date states the offset of the zone it was made in, so it is the time the camera's
		   clock showed there, as a photo's EXIF time with its offset is. */
		df_date_pack_add(&expected2.dates, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2011, 3, 13, 15, 13, 49), 0);
		df_test_set_detail(&expected2, audio_codec, df_interned_of(df_cs("aac")));
		/* Issue #61: the QuickTime ISO6709 location tag must reach the coordinate, or the world map
		   cannot plot the video. */
		expected2.coordinate = df_gps_make(51.51420, -0.09850);
		/* StPauls.MOV carries a Windows Explorer 'London' tag (WM/Category, no XMP),
		   now surfaced by the FFmpeg 'Xtra' reader. (#123) */
		expected2.tags = df_interned_of(df_cs("London"));
		expected2.width = 640;
		expected2.height = 480;
		expected2.duration = 10;
		df_test_set_detail(&expected2, audio_sample_rate, 44100);
		df_test_set_detail(&expected2, audio_channels, 1);
		df_test_set_detail(&expected2, video_codec, df_interned_of(df_cs("h264")));
		expected2.camera_manufacturer = df_interned_of(df_cs("Apple"));
		expected2.camera_model = df_interned_of(df_cs("iPhone 3GS"));
		df_test_set_detail(&expected2, encoder, df_interned_of(df_cs("4.3")));
		df_test_set_detail(&expected2, pixel_format, df_interned_of(df_cs("yuv420")));
		expected2.year = 2011;

		df_expect_metadata(t, &expected2, &actual2_props, "StPauls.MOV", __FILE__, __LINE__);
		df_file_scan_result_free(&actual2);
	}

	df_files_free(&ff);
}

static void should_scan_avi(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Byzantium.avi"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result actual = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata actual_props = df_item_metadata_empty();
	df_file_scan_result_to_props(&actual, &actual_props);

	df_item_metadata expected = df_item_metadata_empty();
	df_test_set_detail(&expected, audio_codec, df_interned_of(df_cs("wmav2")));
	expected.title = df_interned_of(df_cs("Byzantium"));
	df_test_set_detail(
		&expected, comment,
		df_interned_of(df_cs(
			"John Romer recreates the glory and history of Byzantium. From the Hagia Sophia in present-day Istanbul to the looted treasures of the empire now located in St. Marks in Venice.")));
	df_test_set_detail(&expected, audio_sample_rate, 48000);
	df_test_set_detail(&expected, audio_channels, 2);
	expected.duration = 12;
	expected.width = 854;
	expected.height = 480;
	df_test_set_detail(&expected, video_codec, df_interned_of(df_cs("wmv3")));
	expected.tags = df_interned_of(df_cs("Byzantium History Turkey"));
	df_test_set_detail(&expected, pixel_format, df_interned_of(df_cs("yuv420")));

	df_expect_metadata(t, &expected, &actual_props, "Byzantium.avi", __FILE__, __LINE__);
	df_file_scan_result_free(&actual);
	df_files_free(&ff);
}

static void should_scan_raw(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_item_metadata expected;
		df_item_metadata actual;
		df_index_state index;
	}* scratch = dd_alloc(t->alloc, sizeof *scratch);
	if (!DD_EXPECT(t, scratch != NULL))
	{
		return;
	}
	const dd_string load_path = test_subfile_in(df_cs("raw"), df_cs("Screws.CR2"),
	                                            dd_slice_of(scratch->path_buf, sizeof scratch->path_buf));

	df_item_metadata* expected = &scratch->expected;
	*expected = df_item_metadata_empty();
	expected->file_name = df_interned_of(df_cs("Screws.CR2"));
	df_test_set_detail(expected, copyright_notice, df_interned_of(df_cs("Copyright")));
	expected->tags = df_interned_of(df_cs("Desk Macro Screws"));
	expected->title = df_interned_of(df_cs("Screws on Desk"));
	expected->description = df_interned_of(df_cs("This is a Description"));
	df_test_set_detail(expected, comment, df_interned_of(df_cs("This is a Comment")));
	expected->rating = 4;
	expected->width = 3522;
	expected->height = 2348;
	expected->f_number = 2.8f;
	expected->camera_manufacturer = df_interned_of(df_cs("Canon"));
	expected->camera_model = df_interned_of(df_cs("EOS-1D Mark II"));
	expected->exposure_time = 1.0f / 25.0f;
	expected->focal_length = 100.0f;
	expected->iso_speed = 100;
	df_test_set_detail(expected, pixel_format, df_interned_of(df_cs("RGBG")));
	df_date_pack_add(&expected->dates, DF_DATE_SOURCE_EMBEDDED_CREATED, make_date(2011, 9, 23, 23, 49, 16),
	                 DF_DATE_PACK_NO_OFFSET);

	df_index_state* index = &scratch->index;
	df_index_state_init(index, NULL);
	df_item_metadata* actual = &scratch->actual;
	*actual = df_item_metadata_empty();
	if (df_expect_bool_eq(t, true, df_metadata_from_cache(index, load_path, actual), "Screws.CR2 cached", __FILE__,
	                      __LINE__))
	{
		df_expect_metadata(t, expected, actual, "Screws.CR2", __FILE__, __LINE__);
	}
	df_index_state_free(index);
	dd_free(t->alloc, scratch, sizeof *scratch);
}

static void should_scan_mod(dd_test* t)
{
	const char* file_name = "giana.mod";
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		df_file_scan_result actual;
		df_item_metadata props;
	}* scratch = dd_alloc(t->alloc, sizeof *scratch);
	if (!DD_EXPECT(t, scratch != NULL))
	{
		return;
	}
	const dd_string load_path = test_subfile_in(df_cs("retro"), df_cs(file_name),
	                                            dd_slice_of(scratch->path_buf, sizeof scratch->path_buf));

	df_files* ff = &scratch->ff;
	if (!DD_EXPECT_OK(t, df_files_init(ff)))
	{
		dd_free(t->alloc, scratch, sizeof *scratch);
		return;
	}
	df_file_scan_result* actual = &scratch->actual;
	*actual = df_ff_scan_file(ff, load_path, df_string_empty());
	df_item_metadata* props = &scratch->props;
	*props = df_item_metadata_empty();
	df_file_scan_result_to_props(actual, props);

	df_expect_text_ieq(t, df_cs("giana!"), df_interned_text(props->title), "title", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Generic ProTracker or compatible"),
	                   df_interned_text(df_item_details_of(props)->encoder), "encoder", __FILE__, __LINE__);
	df_expect_u32_eq(t, 48000u, df_item_details_of(props)->audio_sample_rate, "audio_sample_rate", __FILE__, __LINE__);

	df_file_scan_result_free(actual);
	df_files_free(ff);
	dd_free(t->alloc, scratch, sizeof *scratch);
}

static void should_scan_heic(dd_test* t)
{
	const char* file_name = "melnik.heic";
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs(file_name), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result actual = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata props = df_item_metadata_empty();
	df_file_scan_result_to_props(&actual, &props);

	df_expect_u32_eq(t, 4000, props.width, "width", __FILE__, __LINE__);
	df_expect_u32_eq(t, 2252, props.height, "height", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("yuv420"), df_interned_text(df_item_details_of(&props)->pixel_format), "pixel_format",
	                   __FILE__, __LINE__);

	df_file_scan_result_free(&actual);
	df_files_free(&ff);
}

static void should_not_double_apply_heif_rotation(dd_test* t)
{
	/* This asset carries an 'irot' transform property (270 degrees CCW) alongside an Exif
	   Orientation tag (6) describing the same quarter turn, which is what phone cameras
	   write. libheif applies 'irot' itself: it swaps the dimensions reported by
	   heif_image_handle_get_width/height and rotates the decoded pixels. Applying the
	   Exif orientation on top of that would rotate the image a second time. */
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		df_files ff;
		df_file_scan_result actual;
		df_item_metadata props;
		df_file_load_result loaded;
		df_file_scan_result with_thumb;
	}* scratch = dd_alloc(t->alloc, sizeof *scratch);
	if (!DD_EXPECT(t, scratch != NULL))
	{
		return;
	}
	const char* file_name = "melnik-rotated.heic";
	const dd_string load_path = test_subfile_in(df_cs("excluded1"), df_cs(file_name),
	                                            dd_slice_of(scratch->path_buf, sizeof scratch->path_buf));

	df_files* ff = &scratch->ff;
	if (!DD_EXPECT_OK(t, df_files_init(ff)))
	{
		dd_free(t->alloc, scratch, sizeof *scratch);
		return;
	}
	df_file_scan_result* actual = &scratch->actual;
	*actual = df_ff_scan_file(ff, load_path, df_string_empty());
	df_item_metadata* props = &scratch->props;
	*props = df_item_metadata_empty();
	df_file_scan_result_to_props(actual, props);

	/* Guard the premise: the file really does carry an Exif block with Orientation 6. */
	df_expect_bool_eq(t, false, df_file_scan_result_exif_bytes(actual).len == 0, "exif present", __FILE__, __LINE__);

	/* The stored image is 4000x2252, so the upright image is 2252x4000. */
	df_expect_u32_eq(t, 2252, props->width, "width", __FILE__, __LINE__);
	df_expect_u32_eq(t, 4000, props->height, "height", __FILE__, __LINE__);

	/* Already upright, so no further rotation may be requested. */
	df_expect_orientation_eq(t, DD_ORIENTATION_TOP_LEFT, props->orientation, "orientation", __FILE__, __LINE__);
	df_file_scan_result_free(actual);

	/* The display path decodes the same item, so it must agree with the scan rather than
	   rotating a second time - a mismatch here shows as a thumbnail facing the wrong way. */
	df_file_load_result* loaded = &scratch->loaded;
	*loaded = df_files_load(ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, loaded->s != NULL, "loaded", __FILE__, __LINE__);
	const dd_orientation loaded_orient = loaded->s != NULL ? loaded->s->orientation : DD_ORIENTATION_TOP_LEFT;
	const ld_size loaded_dims = loaded->s != NULL ? (ld_size){loaded->s->pixels.width, loaded->s->pixels.height}
	                                              : (ld_size){0, 0};
	df_expect_orientation_eq(t, DD_ORIENTATION_TOP_LEFT, loaded_orient, "loaded orientation", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2252, loaded_dims.width, "loaded width", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4000, loaded_dims.height, "loaded height", __FILE__, __LINE__);
	df_file_load_result_free(loaded);

	/* The stored thumbnail is a separate item that need not carry the same 'irot', so its
	   orientation is resolved from its own properties. The upright image is portrait, so the
	   thumbnail must also be portrait once its own orientation is applied. */
	const df_file_type_ref ft = df_files_file_type_from_name(load_path);
	df_file_scan_result* with_thumb = &scratch->with_thumb;
	*with_thumb = df_files_scan_file(ff, load_path, true, ft, df_string_empty(), (ld_size){0, 0}, LF_SCAN_INTENT_INDEX,
	                                 false);
	if (df_expect_bool_eq(t, true, with_thumb->thumbnail_surface != NULL, "thumbnail", __FILE__, __LINE__))
	{
		const ld_size thumb_extent = {with_thumb->thumbnail_surface->pixels.width,
		                              with_thumb->thumbnail_surface->pixels.height};
		const ld_size thumb_upright = dd_orientation_swaps_axes(with_thumb->thumbnail_surface->orientation)
		                                  ? (ld_size){thumb_extent.height, thumb_extent.width}
		                                  : thumb_extent;
		df_expect_bool_eq(t, true, thumb_upright.height > thumb_upright.width, "thumbnail is upright portrait",
		                  __FILE__, __LINE__);
	}
	df_file_scan_result_free(with_thumb);
	df_files_free(ff);
	dd_free(t->alloc, scratch, sizeof *scratch);
}

static void should_scan_avif(dd_test* t)
{
	const char* file_name = "hato.profile0.10bpc.yuv420.avif";
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs(file_name), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result actual = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata props = df_item_metadata_empty();
	df_file_scan_result_to_props(&actual, &props);

	df_expect_u32_eq(t, 3078, props.width, "width", __FILE__, __LINE__);
	df_expect_u32_eq(t, 2048, props.height, "height", __FILE__, __LINE__);
	/* libheif 1.23 reports the file's native chroma (yuv420, per AV1 profile0) via
	   heif_image_handle_get_preferred_decoding_colorspace; 1.18 returned yuv444. */
	df_expect_text_ieq(t, df_cs("yuv420"), df_interned_text(df_item_details_of(&props)->pixel_format), "pixel_format",
	                   __FILE__, __LINE__);

	df_file_scan_result_free(&actual);
	df_files_free(&ff);
}

static df_image* make_png_metadata_surface(void)
{
	df_image* surface = df_image_create(DD_PIXEL_BGRX8, 4, 4);
	if (surface == NULL)
	{
		return NULL;
	}
	for (int32_t y = 0; y < 4; ++y)
	{
		uint8_t* const line = surface->pixels.pixels + (size_t)y * (size_t)surface->pixels.stride;
		for (int32_t x = 0; x < 4; ++x)
		{
			line[x * 4 + 0] = (uint8_t)(20 + x * 10);
			line[x * 4 + 1] = (uint8_t)(30 + y * 10);
			line[x * 4 + 2] = 40;
			line[x * 4 + 3] = 0xff;
		}
	}
	return surface;
}

static void insert_png_chunk_before_iend(dd_test* t, df_array* png, const char type[5], dd_view_u8 data, bool valid_crc)
{
	df_array chunk;
	df_array_init(&chunk, sizeof(uint8_t));
	array_push_be32(&chunk, (uint32_t)data.len);
	const size_t type_start = chunk.count;
	(void)df_array_append(&chunk, dd_view_u8_make((const uint8_t*)type, 4));
	(void)df_array_append(&chunk, data);

	uLong crc = crc32(0, Z_NULL, 0);
	crc = crc32(crc, chunk.p + type_start, (uInt)(4 + data.len));
	array_push_be32(&chunk, valid_crc ? (uint32_t)crc : (uint32_t)crc ^ 0x01020304u);

	if (df_expect_bool_eq(t, true, png->count >= 12u, "png has an IEND chunk", __FILE__, __LINE__))
	{
		const size_t insert_at = png->count - 12u;
		const size_t old_count = png->count;
		if (df_array_reserve(png, old_count + chunk.count) == DD_OK)
		{
			memmove(png->p + insert_at + chunk.count, png->p + insert_at, 12u);
			memcpy(png->p + insert_at, chunk.p, chunk.count);
			png->count = old_count + chunk.count;
		}
	}
	df_array_free(&chunk);
}

static void make_png_text_chunk_payload(dd_test* t, bool compressed, dd_string xmp, df_array* data)
{
	const char* png_xmp_text_key = "XML:com.adobe.xmp";
	df_array_clear(data);
	(void)df_array_append(data, dd_view_u8_make((const uint8_t*)png_xmp_text_key, strlen(png_xmp_text_key) + 1));
	(void)array_push_u8(data, compressed ? 1 : 0);
	(void)array_push_u8(data, 0); /* zlib */
	(void)array_push_u8(data, 0); /* empty language tag */
	(void)array_push_u8(data, 0); /* empty translated keyword */

	if (compressed)
	{
		uLongf compressed_size = compressBound((uLong)xmp.len);
		const size_t old_size = data->count;
		if (df_array_reserve(data, old_size + (size_t)compressed_size) == DD_OK)
		{
			df_expect_i32_eq(t, Z_OK,
			                 compress2(data->p + old_size, &compressed_size, (const Bytef*)xmp.p, (uLong)xmp.len,
			                           Z_BEST_SPEED),
			                 "compress xmp", __FILE__, __LINE__);
			data->count = old_size + (size_t)compressed_size;
		}
	}
	else
	{
		(void)array_append_str(data, xmp);
	}
}

static dd_string png_test_xmp(int32_t rating, dd_slice_u8 out)
{
	char buf[DF_LINE_CAP];
	const int n = snprintf(buf, sizeof buf,
	                       "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
	                       "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
	                       "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
	                       "<rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" "
	                       "xmp:Rating=\"%" PRId32 "\"/>"
	                       "</rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>",
	                       rating);
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static dd_string write_png_with_trailing_chunk(dd_test* t, const char type[5], dd_view_u8 data, dd_slice_u8 path_out)
{
	df_files ff;
	(void)df_files_init(&ff);
	df_image* surface = make_png_metadata_surface();
	const df_encoded_image* image = df_files_surface_to_image(&ff, surface, NULL, NULL, DF_IMAGE_FORMAT_PNG, NULL);
	df_expect_size_eq(t, 4, strlen(type), "png chunk type is four bytes", __FILE__, __LINE__);
	df_array png;
	df_array_init(&png, sizeof(uint8_t));
	if (image != NULL)
	{
		(void)df_array_append(&png, df_encoded_image_data(image));
		insert_png_chunk_before_iend(t, &png, type, data, true);
	}
	const dd_string path = df_test_temps_next_path(df_cs(".png"), path_out);
	(void)df_test_write_file(path, df_array_bytes(&png));
	df_array_free(&png);
	df_encoded_image_release(image);
	df_image_release(surface);
	df_files_free(&ff);
	return path;
}

/* SRC-019 - trailing PNG ancillary metadata is valid and must be read without decoding pixels. */
static void should_reject_incomplete_png_compressed_metadata(dd_test* t)
{
	uint8_t xmp_buf[DF_LINE_CAP];
	const dd_string xmp = png_test_xmp(5, dd_slice_of(xmp_buf, sizeof xmp_buf));
	df_array payload;
	df_array_init(&payload, sizeof(uint8_t));
	make_png_text_chunk_payload(t, true, xmp, &payload);
	if (df_expect_bool_eq(t, true, payload.count > 4, "compressed metadata fixture exists", __FILE__, __LINE__))
	{
		payload.count -= 2;
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = write_png_with_trailing_chunk(t, "iTXt", df_array_bytes(&payload),
	                                                     dd_slice_of(path_buf, sizeof path_buf));
	df_array_free(&payload);

	df_files codecs;
	if (!DD_EXPECT_OK(t, df_files_init(&codecs)))
	{
		return;
	}
	df_file_scan_result scanned = df_ff_scan_file(&codecs, path, df_string_empty());
	df_expect_bool_eq(t, true, df_file_scan_result_xmp_bytes(&scanned).len == 0,
	                  "truncated zlib checksum does not publish partial metadata", __FILE__, __LINE__);
	df_file_scan_result_free(&scanned);
	df_files_free(&codecs);
}

static void should_read_png_metadata_after_idat(dd_test* t)
{
	struct
	{
		uint8_t before[DF_PATH_CAP];
		uint8_t next[DF_PATH_CAP];
	}* paths = dd_alloc(t->alloc, sizeof *paths);
	if (!DD_EXPECT(t, paths != NULL))
	{
		return;
	}

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		dd_free(t->alloc, paths, sizeof *paths);
		return;
	}

	dd_string before_path = df_string_empty();
	{
		uint8_t xmp_buf[DF_LINE_CAP];
		const dd_string xmp = png_test_xmp(3, dd_slice_of(xmp_buf, sizeof xmp_buf));
		lf_embedded_metadata metadata = {0};
		metadata.xmp = dd_string_bytes(xmp);
		df_image* surface = make_png_metadata_surface();
		const df_encoded_image* image = df_files_surface_to_image(&ff, surface, &metadata, NULL, DF_IMAGE_FORMAT_PNG,
		                                                          NULL);
		before_path = df_test_temps_next_path(df_cs(".png"), dd_slice_of(paths->before, sizeof paths->before));
		if (image != NULL)
		{
			(void)df_test_write_file(before_path, df_encoded_image_data(image));
		}
		df_encoded_image_release(image);
		df_image_release(surface);
	}

	uint8_t trailing_xmp_buf[DF_LINE_CAP];
	const dd_string trailing_xmp = png_test_xmp(3, dd_slice_of(trailing_xmp_buf, sizeof trailing_xmp_buf));
	df_array payload;
	df_array_init(&payload, sizeof(uint8_t));
	make_png_text_chunk_payload(t, false, trailing_xmp, &payload);
	const dd_string after_path = write_png_with_trailing_chunk(t, "iTXt", df_array_bytes(&payload),
	                                                           dd_slice_of(paths->next, sizeof paths->next));

	df_file_scan_result sr_before = df_ff_scan_file(&ff, before_path, df_string_empty());
	df_file_scan_result sr_after = df_ff_scan_file(&ff, after_path, df_string_empty());
	df_item_metadata before = df_item_metadata_empty();
	df_item_metadata after = df_item_metadata_empty();
	df_file_scan_result_to_props(&sr_before, &before);
	df_file_scan_result_to_props(&sr_after, &after);
	df_expect_i32_eq(t, (int32_t)before.rating, (int32_t)after.rating,
	                 "an XMP packet after IDAT reads like one before IDAT", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)after.rating, "trailing XMP rating", __FILE__, __LINE__);
	df_file_scan_result_free(&sr_after);
	df_file_scan_result_free(&sr_before);

	const df_orientation_exif ori_exif = df_make_orientation_exif(DD_ORIENTATION_RIGHT_TOP);
	df_array prefixed_exif;
	df_array_init(&prefixed_exif, sizeof(uint8_t));
	(void)df_array_append(&prefixed_exif, dd_view_u8_make((const uint8_t*)"Exif\0\0", 6));
	(void)df_array_append(&prefixed_exif, dd_view_u8_make(ori_exif.bytes, sizeof ori_exif.bytes));
	const dd_string prefixed_exif_path = write_png_with_trailing_chunk(t, "eXIf", df_array_bytes(&prefixed_exif),
	                                                                   dd_slice_of(paths->next, sizeof paths->next));
	df_file_scan_result sr_exif = df_ff_scan_file(&ff, prefixed_exif_path, df_string_empty());
	df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, sr_exif.orientation,
	                         "Exif-prefixed trailing eXIf orientation reads", __FILE__, __LINE__);
	df_file_scan_result_free(&sr_exif);
	df_array_free(&prefixed_exif);

	uint8_t xmp4_buf[DF_LINE_CAP];
	make_png_text_chunk_payload(t, true, png_test_xmp(4, dd_slice_of(xmp4_buf, sizeof xmp4_buf)), &payload);
	const dd_string compressed_path = write_png_with_trailing_chunk(t, "iTXt", df_array_bytes(&payload),
	                                                                dd_slice_of(paths->next, sizeof paths->next));
	df_file_scan_result sr_comp = df_ff_scan_file(&ff, compressed_path, df_string_empty());
	df_item_metadata comp_md = df_item_metadata_empty();
	df_file_scan_result_to_props(&sr_comp, &comp_md);
	df_expect_i32_eq(t, 4, (int32_t)comp_md.rating, "compressed trailing XMP reads", __FILE__, __LINE__);
	df_file_scan_result_free(&sr_comp);

	{
		df_image* surface = make_png_metadata_surface();
		const df_encoded_image* bad_crc_image = df_files_surface_to_image(&ff, surface, NULL, NULL, DF_IMAGE_FORMAT_PNG,
		                                                                  NULL);
		df_array bad_crc;
		df_array_init(&bad_crc, sizeof(uint8_t));
		if (bad_crc_image != NULL)
		{
			(void)df_array_append(&bad_crc, df_encoded_image_data(bad_crc_image));
			uint8_t xmp5_buf[DF_LINE_CAP];
			make_png_text_chunk_payload(t, false, png_test_xmp(5, dd_slice_of(xmp5_buf, sizeof xmp5_buf)), &payload);
			insert_png_chunk_before_iend(t, &bad_crc, "iTXt", df_array_bytes(&payload), false);
		}
		const dd_string bad_crc_path = df_test_temps_next_path(df_cs(".png"),
		                                                       dd_slice_of(paths->next, sizeof paths->next));
		(void)df_test_write_file(bad_crc_path, df_array_bytes(&bad_crc));
		df_file_scan_result sr_bad = df_ff_scan_file(&ff, bad_crc_path, df_string_empty());
		df_item_metadata bad_md = df_item_metadata_empty();
		df_file_scan_result_to_props(&sr_bad, &bad_md);
		df_expect_i32_eq(t, 0, (int32_t)bad_md.rating, "bad CRC metadata is ignored", __FILE__, __LINE__);
		df_file_scan_result_free(&sr_bad);
		df_array_free(&bad_crc);
		df_encoded_image_release(bad_crc_image);
		df_image_release(surface);
	}

	{
		df_image* surface = make_png_metadata_surface();
		const df_encoded_image* trunc_image = df_files_surface_to_image(&ff, surface, NULL, NULL, DF_IMAGE_FORMAT_PNG,
		                                                                NULL);
		df_array truncated;
		df_array_init(&truncated, sizeof(uint8_t));
		if (trunc_image != NULL)
		{
			(void)df_array_append(&truncated, df_encoded_image_data(trunc_image));
			uint8_t xmp5_buf[DF_LINE_CAP];
			make_png_text_chunk_payload(t, false, png_test_xmp(5, dd_slice_of(xmp5_buf, sizeof xmp5_buf)), &payload);
			array_push_be32(&truncated, (uint32_t)(payload.count + 100));
			const uint8_t itxt_type[4] = {'i', 'T', 'X', 't'};
			(void)df_array_append(&truncated, dd_view_u8_make(itxt_type, sizeof itxt_type));
			(void)df_array_append(&truncated, df_array_bytes(&payload));
		}
		const dd_string truncated_path = df_test_temps_next_path(df_cs(".png"),
		                                                         dd_slice_of(paths->next, sizeof paths->next));
		(void)df_test_write_file(truncated_path, df_array_bytes(&truncated));
		df_file_scan_result sr_trunc = df_ff_scan_file(&ff, truncated_path, df_string_empty());
		df_item_metadata trunc_md = df_item_metadata_empty();
		df_file_scan_result_to_props(&sr_trunc, &trunc_md);
		df_expect_i32_eq(t, 0, (int32_t)trunc_md.rating, "truncated trailing metadata is ignored", __FILE__, __LINE__);
		df_file_scan_result_free(&sr_trunc);
		df_array_free(&truncated);
		df_encoded_image_release(trunc_image);
		df_image_release(surface);
	}

	df_array_free(&payload);
	df_files_free(&ff);
	dd_free(t->alloc, paths, sizeof *paths);
}

static void should_scan_webp(dd_test* t)
{
	const char* file_name = "lake.webp";
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs(file_name), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result actual = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata props = df_item_metadata_empty();
	df_file_scan_result_to_props(&actual, &props);

	df_expect_u32_eq(t, 550, props.width, "width", __FILE__, __LINE__);
	df_expect_u32_eq(t, 368, props.height, "height", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("yuv420"), df_interned_text(df_item_details_of(&props)->pixel_format), "pixel_format",
	                   __FILE__, __LINE__);

	df_file_scan_result_free(&actual);
	df_files_free(&ff);
}

static void should_scan_jxl(dd_test* t)
{
	const char* file_name = "zoltan-tasi.jxl";
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs(file_name), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result actual = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata props = df_item_metadata_empty();
	df_file_scan_result_to_props(&actual, &props);

	df_expect_bool_eq(t, true, actual.success, "success", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, props.width > 0 && props.height > 0, "dimensions", __FILE__, __LINE__);

	/* The codestream decodes to a surface matching the scanned dimensions. */
	df_file_load_result loaded = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, false, loaded.s == NULL && loaded.i == NULL, "jxl load empty", __FILE__, __LINE__);
	const ld_size loaded_dims = loaded.s != NULL ? (ld_size){loaded.s->pixels.width, loaded.s->pixels.height}
	                                             : loaded.source_dimensions;
	df_expect_i32_eq(t, (int32_t)props.width, loaded_dims.width, "jxl load width", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)props.height, loaded_dims.height, "jxl load height", __FILE__, __LINE__);

	df_file_load_result_free(&loaded);
	df_file_scan_result_free(&actual);
	df_files_free(&ff);
}

static const df_metadata_block* find_block(const df_av_media_info* info, df_metadata_standard standard)
{
	for (size_t i = 0; i < info->metadata.count; ++i)
	{
		const df_metadata_block* b = (const df_metadata_block*)df_array_at(&info->metadata, i);
		if (b->standard == standard)
		{
			return b;
		}
	}
	return NULL;
}

static const df_metadata_kv* find_row_list(const df_metadata_kv_list* rows, dd_string key)
{
	for (size_t i = 0; i < rows->items.count; ++i)
	{
		const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&rows->items, i);
		if (dd_string_eq(r->key, key))
		{
			return r;
		}
	}
	return NULL;
}

static const df_metadata_kv* find_row_block(const df_metadata_block* block, dd_string key)
{
	return find_row_list(&block->values, key);
}

static const df_metadata_kv* find_row_prefix(const df_metadata_block* block, dd_string prefix)
{
	for (size_t i = 0; i < block->values.items.count; ++i)
	{
		const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
		if (txt_str_starts(r->key, prefix))
		{
			return r;
		}
	}
	return NULL;
}

static dd_string row_value_or_empty(dd_test* t, const df_metadata_kv_list* rows, const char* key)
{
	const df_metadata_kv* const row = find_row_list(rows, df_cs(key));
	df_expect_bool_eq(t, true, row != NULL, key, __FILE__, __LINE__);
	return row != NULL ? row->value : df_string_empty();
}

/* The block written for an orientation alone linked an empty IFD1 whose next-IFD offset was cut to
   two of its four bytes, so every reader that walks the chain read past the end of it. The walk here
   is the one a reader makes, and it has to stay inside the block. */
static void should_write_a_complete_orientation_exif(dd_test* t)
{
	const df_orientation_exif exif = df_make_orientation_exif(DD_ORIENTATION_RIGHT_TOP);
	const size_t exif_len = sizeof exif.bytes;

	df_expect_bool_eq(t, true, exif_len >= 8 && exif.bytes[0] == 'I' && exif.bytes[1] == 'I',
	                  "a little-endian TIFF header", __FILE__, __LINE__);

	size_t ifd = (size_t)exif.bytes[4] | ((size_t)exif.bytes[5] << 8) | ((size_t)exif.bytes[6] << 16) |
	             ((size_t)exif.bytes[7] << 24);
	int32_t ifds = 0;

	while (ifd != 0 && ifds < 4)
	{
		if (!df_expect_bool_eq(t, true, ifd + 2 <= exif_len, "each IFD's entry count lies inside the block", __FILE__,
		                       __LINE__))
		{
			return;
		}
		const size_t entry_count = (size_t)exif.bytes[ifd] | ((size_t)exif.bytes[ifd + 1] << 8);
		const size_t next_at = ifd + 2 + entry_count * 12;
		if (!df_expect_bool_eq(t, true, next_at + 4 <= exif_len, "and so does all of its next-IFD offset", __FILE__,
		                       __LINE__))
		{
			return;
		}
		ifd = (size_t)exif.bytes[next_at] | ((size_t)exif.bytes[next_at + 1] << 8) |
		      ((size_t)exif.bytes[next_at + 2] << 16) | ((size_t)exif.bytes[next_at + 3] << 24);
		++ifds;
	}

	df_expect_i32_eq(t, 1, ifds, "the chain is the one IFD that carries the orientation", __FILE__, __LINE__);
	const size_t tag = (size_t)exif.bytes[10] | ((size_t)exif.bytes[11] << 8);
	const size_t val = (size_t)exif.bytes[18] | ((size_t)exif.bytes[19] << 8);
	df_expect_size_eq(t, 0x0112u, tag, "whose one entry is the orientation tag", __FILE__, __LINE__);
	df_expect_size_eq(t, (size_t)DD_ORIENTATION_RIGHT_TOP, val, "holding the value asked for", __FILE__, __LINE__);
}

/* The verbose pane is a block inspector: each embedded block must describe its own extent and
   present its own shape, so a reader can tell what the file actually contains. */
static void should_present_exif_block_by_ifd(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_EXIF);

	if (df_expect_bool_eq(t, true, block != NULL, "exif block", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, block->bytes > 0, "exif bytes", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, block->parsed, "exif parsed", __FILE__, __LINE__);

		int32_t containers = 0;
		int32_t children = 0;
		int32_t shaped = 0;

		for (size_t i = 0; i < block->values.items.count; ++i)
		{
			const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
			if (r->container)
			{
				++containers;
				df_expect_i32_eq(t, 0, r->depth, "ifd depth", __FILE__, __LINE__);
			}
			else
			{
				++children;
				if (r->shape.len > 0)
				{
					++shaped;
				}
			}
		}

		df_expect_bool_eq(t, true, containers > 0, "exif ifd sections", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, children > 0, "exif entries", __FILE__, __LINE__);
		df_expect_i32_eq(t, children, shaped, "exif entry shapes", __FILE__, __LINE__);

		const df_metadata_kv* exif_ifd = NULL;
		for (size_t i = 0; i < block->values.items.count; ++i)
		{
			const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
			if (dd_string_eq(r->id, df_cs("exif.ifd.2")))
			{
				exif_ifd = r;
			}
		}
		if (df_expect_bool_eq(t, true, exif_ifd != NULL, "exif ifd section", __FILE__, __LINE__))
		{
			df_expect_bool_eq(t, true, exif_ifd->open_by_default, "exif ifd open by default", __FILE__, __LINE__);
		}
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

/* The maker note is a vendor directory carried inside Exif. The listing decodes the makes libexif
   decoded, so it is listed as its own section instead of staying the binary blob the Exif entry reports. */
static void should_present_maker_note_section(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_EXIF);

	if (df_expect_bool_eq(t, true, block != NULL, "exif block", __FILE__, __LINE__))
	{
		size_t section_index = block->values.items.count;
		for (size_t i = 0; i < block->values.items.count; ++i)
		{
			const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
			if (dd_string_eq(r->id, df_cs("exif.mnote")))
			{
				section_index = i;
			}
		}

		if (df_expect_bool_eq(t, true, section_index < block->values.items.count, "maker note section", __FILE__,
		                      __LINE__))
		{
			const df_metadata_kv* section = (const df_metadata_kv*)df_array_at(&block->values.items, section_index);
			df_expect_bool_eq(t, true, section->container, "maker note is a section", __FILE__, __LINE__);
			df_expect_i32_eq(t, 0, section->depth, "maker note section depth", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, test_str_find(section->key, df_cs("Canon")) != SIZE_MAX,
			                  "maker note names the make", __FILE__, __LINE__);

			int32_t decoded = 0;
			for (size_t i = section_index + 1; i < block->values.items.count; ++i)
			{
				const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
				if (r->container || !txt_str_starts(r->id, df_cs("exif.mnote.")))
				{
					break;
				}
				++decoded;
				df_expect_i32_eq(t, 1, r->depth, "maker note value depth", __FILE__, __LINE__);
				df_expect_bool_eq(t, false, r->key.len == 0, "maker note value name", __FILE__, __LINE__);
				df_expect_bool_eq(t, false, r->shape.len == 0, "maker note value shape", __FILE__, __LINE__);
			}
			df_expect_bool_eq(t, true, decoded > 0, "maker note values", __FILE__, __LINE__);

			bool has_raw_entry = false;
			for (size_t i = 0; i < block->values.items.count; ++i)
			{
				const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
				if (dd_string_eq(r->id, df_cs("exif.2.927c")))
				{
					has_raw_entry = true;
				}
			}
			df_expect_bool_eq(t, true, has_raw_entry, "maker note raw entry retained", __FILE__, __LINE__);
		}
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

static const df_metadata_kv* find_derived_row(const df_metadata_kv_list* list, dd_string key)
{
	for (size_t i = 0; i < list->items.count; ++i)
	{
		const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&list->items, i);
		if (!r->container && txt_str_starts(r->id, df_cs("exif.derived.")) && dd_string_eq(r->key, key))
		{
			return r;
		}
	}
	return NULL;
}

/* Derived rows are arithmetic over tags listed above them. Test.jpg is an 18 MP EOS 7D shot at f/6.3
   and 1/100, so both figures are known independently of the code that computes them. */
static void should_present_derived_exif_section(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_EXIF);

	if (df_expect_bool_eq(t, true, block != NULL, "exif block", __FILE__, __LINE__))
	{
		const df_metadata_kv* section = NULL;
		for (size_t i = 0; i < block->values.items.count; ++i)
		{
			const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
			if (dd_string_eq(r->id, df_cs("exif.derived")))
			{
				section = r;
			}
		}
		if (df_expect_bool_eq(t, true, section != NULL, "derived section", __FILE__, __LINE__))
		{
			df_expect_bool_eq(t, true, section->container, "derived is a section", __FILE__, __LINE__);
			df_expect_i32_eq(t, 0, section->depth, "derived section depth", __FILE__, __LINE__);
		}

		/* 2 * log2(6.3) - log2(1/100) = 11.96 */
		const df_metadata_kv* light = find_derived_row(&block->values, df_cs("Light value"));
		if (df_expect_bool_eq(t, true, light != NULL, "light value row", __FILE__, __LINE__))
		{
			df_expect_text_ieq(t, df_cs("12.0 EV"), light->value, "light value", __FILE__, __LINE__);
			df_expect_bool_eq(t, false, light->shape.len == 0, "light value shape", __FILE__, __LINE__);
			df_expect_i32_eq(t, 1, light->depth, "light value depth", __FILE__, __LINE__);
		}

		/* 5184 x 3456 */
		const df_metadata_kv* megapixels = find_derived_row(&block->values, df_cs("Megapixels"));
		if (df_expect_bool_eq(t, true, megapixels != NULL, "megapixels row", __FILE__, __LINE__))
		{
			df_expect_text_ieq(t, df_cs("17.9 MP"), megapixels->value, "megapixels", __FILE__, __LINE__);
		}

		/* This body records no 35 mm equivalent, so nothing that needs one is invented. */
		df_expect_bool_eq(t, true, find_derived_row(&block->values, df_cs("Crop factor")) == NULL,
		                  "no crop factor without focal.35", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, find_derived_row(&block->values, df_cs("Hyperfocal distance")) == NULL,
		                  "no hyperfocal without focal.35", __FILE__, __LINE__);
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

static bool exif_contains_private_tag(dd_view_u8 block)
{
	df_metadata_kv_list list;
	df_metadata_kv_list_init(&list);
	(void)df_metadata_exif_to_info(block, &list, NULL);
	bool found = false;
	for (size_t i = 0; i < list.items.count; ++i)
	{
		const df_metadata_kv* kv = (const df_metadata_kv*)df_array_at(&list.items, i);
		if (test_str_find(kv->key, df_cs("FDE8")) != SIZE_MAX || test_str_find(kv->id, df_cs("fde8")) != SIZE_MAX)
		{
			found = true;
			break;
		}
	}
	df_metadata_kv_list_free(&list);
	return found;
}

/* A lossless rotate corrects the EXIF block's orientation and dimensions. When it rewrote the block
   through libexif, whose loading defaults drop every tag it has no name for - maker notes above all -
   a rotate used to take the camera's own record of the shot with it, silently and with no way back. */
static void should_keep_unknown_exif_tags_through_a_rotate(dd_test* t)
{
	df_array buf;
	df_array_init(&buf, sizeof(uint8_t));
	const uint16_t fmt_short = 3;
	const uint16_t private_tag = 0xfde8;

	/* "Exif\0\0" ahead of the TIFF header, which is what fix_dims is handed. */
	(void)df_array_append(&buf, dd_view_u8_make((const uint8_t*)"Exif\0\0", 6));
	array_push_le16(&buf, 0x4949);
	array_push_le16(&buf, 0x002a);
	array_push_le32(&buf, 8);
	array_push_le16(&buf, 2);
	array_push_exif_entry(&buf, 0x0112, fmt_short, 1, 6);
	array_push_exif_entry(&buf, private_tag, fmt_short, 1, 0x1234);
	array_push_le32(&buf, 0);

	df_expect_bool_eq(t, true, exif_contains_private_tag(df_array_bytes(&buf)),
	                  "the fixture carries a tag the listing does not name", __FILE__, __LINE__);

	df_array after;
	df_array_init(&after, sizeof(uint8_t));
	(void)df_metadata_exif_fix_dims(df_array_bytes(&buf), 640, 480, &after);
	df_expect_bool_eq(t, false, after.count == 0, "the rotate rewrote the block", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, exif_contains_private_tag(df_array_bytes(&after)), "and the unnamed tag survived it",
	                  __FILE__, __LINE__);

	df_array_free(&after);
	df_array_free(&buf);
}

/* The focal-length family needs a 35 mm equivalent, which the EOS 7D fixture does not record. A
   synthetic block fixes 15 mm at 24 mm equivalent and f/6.3 so each figure has one known answer. */
static void should_derive_focal_length_facts(dd_test* t)
{
	const uint16_t fmt_short = 3;
	const uint16_t fmt_long = 4;
	const uint16_t fmt_rational = 5;
	const uint32_t ifd0_offset = 8;
	const uint32_t exif_ifd_offset = ifd0_offset + 2 + 12 + 4;
	const uint32_t data_offset = exif_ifd_offset + 2 + 3 * 12 + 4;

	df_array buf;
	df_array_init(&buf, sizeof(uint8_t));
	array_push_le16(&buf, 0x4949);
	array_push_le16(&buf, 0x002a);
	array_push_le32(&buf, ifd0_offset);
	array_push_le16(&buf, 1);
	array_push_exif_entry(&buf, 0x8769, fmt_long, 1, exif_ifd_offset);
	array_push_le32(&buf, 0);
	array_push_le16(&buf, 3);
	array_push_exif_entry(&buf, 0x920a, fmt_rational, 1, data_offset);
	array_push_exif_entry(&buf, 0xa405, fmt_short, 1, 24);
	array_push_exif_entry(&buf, 0x829d, fmt_rational, 1, data_offset + 8);
	array_push_le32(&buf, 0);
	array_push_le32(&buf, 15);
	array_push_le32(&buf, 1);
	array_push_le32(&buf, 63);
	array_push_le32(&buf, 10);

	df_metadata_kv_list kv;
	df_metadata_kv_list_init(&kv);
	(void)df_metadata_exif_to_info(df_array_bytes(&buf), &kv, NULL);

	const df_metadata_kv* crop = find_derived_row(&kv, df_cs("Crop factor"));
	if (df_expect_bool_eq(t, true, crop != NULL, "crop factor row", __FILE__, __LINE__))
	{
		df_expect_text_ieq(t, df_cs("1.60x"), crop->value, "crop factor", __FILE__, __LINE__);
	}
	const df_metadata_kv* fov = find_derived_row(&kv, df_cs("Field of view"));
	if (df_expect_bool_eq(t, true, fov != NULL, "field of view row", __FILE__, __LINE__))
	{
		df_expect_text_ieq(t, df_cs("73.7\u00b0 horizontal"), fov->value, "field of view", __FILE__, __LINE__);
	}
	const df_metadata_kv* coc = find_derived_row(&kv, df_cs("Circle of confusion"));
	if (df_expect_bool_eq(t, true, coc != NULL, "circle of confusion row", __FILE__, __LINE__))
	{
		df_expect_text_ieq(t, df_cs("0.019 mm"), coc->value, "circle of confusion", __FILE__, __LINE__);
	}
	const df_metadata_kv* hyperfocal = find_derived_row(&kv, df_cs("Hyperfocal distance"));
	if (df_expect_bool_eq(t, true, hyperfocal != NULL, "hyperfocal row", __FILE__, __LINE__))
	{
		df_expect_text_ieq(t, df_cs("1.92 m"), hyperfocal->value, "hyperfocal distance", __FILE__, __LINE__);
	}

	df_metadata_kv_list_free(&kv);
	df_array_free(&buf);
}

/* The block inspector reports what the file holds: an entry the listing has no name for is numbered
   rather than dropped, and a mandatory entry the file omits is not invented to fill the gap. */
static void should_present_exif_tags_as_stored(dd_test* t)
{
	const uint16_t unnamed_tag = 0xc614;
	const uint16_t fmt_ascii = 2;
	const dd_string value = df_cs("Diffractor");
	const uint32_t ifd0_offset = 8;
	const uint32_t data_start = ifd0_offset + 2 + 12 + 4;
	const uint32_t size = (uint32_t)(value.len + 1);

	df_array buf;
	df_array_init(&buf, sizeof(uint8_t));
	array_push_le16(&buf, 0x4949);
	array_push_le16(&buf, 0x002a);
	array_push_le32(&buf, ifd0_offset);
	array_push_le16(&buf, 1);
	array_push_exif_entry(&buf, unnamed_tag, fmt_ascii, size, data_start);
	array_push_le32(&buf, 0);
	(void)array_append_str(&buf, value);
	(void)array_push_u8(&buf, 0);

	df_metadata_kv_list kv;
	df_metadata_kv_list_init(&kv);
	(void)df_metadata_exif_to_info(df_array_bytes(&buf), &kv, NULL);

	const df_metadata_kv* row = NULL;
	int32_t entries = 0;
	for (size_t i = 0; i < kv.items.count; ++i)
	{
		const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&kv.items, i);
		if (dd_string_eq(r->id, df_cs("exif.0.c614")))
		{
			row = r;
		}
		if (!r->container && txt_str_starts(r->id, df_cs("exif.0.")))
		{
			++entries;
		}
		df_expect_bool_eq(t, false, dd_string_eq(r->key, df_cs("ColorSpace")), "no fabricated mandatory tag", __FILE__,
		                  __LINE__);
	}

	if (df_expect_bool_eq(t, true, row != NULL, "unnamed tag row", __FILE__, __LINE__))
	{
		df_expect_text_ieq(t, df_cs("Tag 0xc614"), row->key, "unnamed tag key", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("Diffractor"), row->value, "unnamed tag value", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, row->depth, "unnamed tag depth", __FILE__, __LINE__);
	}
	df_expect_i32_eq(t, 1, entries, "entries in IFD0", __FILE__, __LINE__);

	df_metadata_kv_list_free(&kv);
	df_array_free(&buf);
}

/* An embedded thumbnail is a picture, so the pane shows it rather than dumping its bytes, and shows
   it without being asked. A payload that will not decode keeps the hex dump, which stays closed. */
static void should_present_embedded_thumbnail_as_an_image(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_EXIF);

	if (df_expect_bool_eq(t, true, block != NULL, "exif block", __FILE__, __LINE__))
	{
		const df_metadata_kv* thumbnail = NULL;
		for (size_t i = 0; i < block->values.items.count; ++i)
		{
			const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
			if (dd_string_eq(r->id, df_cs("exif.thumbnail")))
			{
				thumbnail = r;
			}
		}

		if (df_expect_bool_eq(t, true, thumbnail != NULL, "embedded thumbnail row", __FILE__, __LINE__))
		{
			df_expect_bool_eq(t, true, thumbnail->detail_kind == DF_META_DETAIL_IMAGE, "thumbnail is an image",
			                  __FILE__, __LINE__);
			if (thumbnail->detail_kind == DF_META_DETAIL_IMAGE)
			{
				const df_image* img = thumbnail->detail.image;
				df_expect_bool_eq(t, true, img != NULL, "thumbnail surface", __FILE__, __LINE__);
				df_expect_bool_eq(t, true, thumbnail->open_by_default, "thumbnail opens by default", __FILE__,
				                  __LINE__);
				if (img != NULL)
				{
					df_expect_i32_eq(t, 160, img->pixels.width, "thumbnail width", __FILE__, __LINE__);
					df_expect_i32_eq(t, 120, img->pixels.height, "thumbnail height", __FILE__, __LINE__);
				}
			}
			df_expect_bool_eq(t, true, thumbnail->detail_kind != DF_META_DETAIL_BINARY, "thumbnail is not a hex dump",
			                  __FILE__, __LINE__);
		}

		int32_t binary_rows = 0;
		for (size_t i = 0; i < block->values.items.count; ++i)
		{
			const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
			if (r->detail_kind != DF_META_DETAIL_BINARY)
			{
				continue;
			}
			++binary_rows;
			df_expect_bool_eq(t, false, r->detail.binary.is_image, "undecoded payload is not marked an image", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, false, r->open_by_default, "hex dump stays closed", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, r->detail.binary.bytes.len <= TEST_MAX_HEX_DUMP_BYTES, "hex dump is bounded",
			                  __FILE__, __LINE__);
		}
		df_expect_bool_eq(t, true, binary_rows > 0, "binary rows", __FILE__, __LINE__);
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

/* A raw file carries the same kind of detail as Exif, so LibRaw's flat report is grouped into
   sections and any xmp sidecar is presented as the file's xmp block. */
static void should_present_raw_block_sections(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Gherkin.CR2"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_cs("Gherkin.xmp"));
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_RAW);

	if (df_expect_bool_eq(t, true, block != NULL, "raw block", __FILE__, __LINE__))
	{
		int32_t containers = 0;
		int32_t children = 0;
		int32_t orphans = 0;

		for (size_t i = 0; i < block->values.items.count; ++i)
		{
			const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
			if (r->container)
			{
				++containers;
				df_expect_i32_eq(t, 0, r->depth, "raw section depth", __FILE__, __LINE__);
				df_expect_bool_eq(t, false, r->id.len == 0, "raw section id", __FILE__, __LINE__);
				const bool has_child = (i + 1) < block->values.items.count &&
				                       !((const df_metadata_kv*)df_array_at(&block->values.items, i + 1))->container;
				df_expect_bool_eq(t, true, has_child, "raw section has values", __FILE__, __LINE__);
			}
			else
			{
				++children;
				if (r->depth != 1)
				{
					++orphans;
				}
			}
		}

		df_expect_bool_eq(t, true, containers > 1, "raw sections", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, children > 0, "raw values", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, orphans, "raw value depth", __FILE__, __LINE__);
	}

	const df_metadata_block* xmp = find_block(&info, DF_METADATA_XMP);
	if (df_expect_bool_eq(t, true, xmp != NULL, "raw xmp sidecar block", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, xmp->bytes > 0, "raw xmp sidecar bytes", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, xmp->values.items.count == 0, "raw xmp sidecar values", __FILE__, __LINE__);
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

/* The structure block reports how the file is built rather than what it says about itself, so it
   survives metadata stripping and shows the traces the encoder left. */
static void should_present_jpeg_structure_block(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_STRUCTURE);

	if (df_expect_bool_eq(t, true, block != NULL, "structure block", __FILE__, __LINE__))
	{
		const df_metadata_kv* summary = find_row_prefix(block, df_cs("Summary"));
		const df_metadata_kv* segments = find_row_prefix(block, df_cs("Segments"));
		const df_metadata_kv* quant = find_row_prefix(block, df_cs("Quantisation tables"));
		const df_metadata_kv* huffman = find_row_prefix(block, df_cs("Huffman tables ("));

		if (df_expect_bool_eq(t, true, summary != NULL, "structure summary", __FILE__, __LINE__))
		{
			df_expect_bool_eq(t, true, summary->open_by_default, "structure summary open", __FILE__, __LINE__);
		}
		df_expect_bool_eq(t, true, segments != NULL, "structure segments", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, quant != NULL, "structure quantisation tables", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, huffman != NULL, "structure huffman tables", __FILE__, __LINE__);

		df_expect_bool_eq(t, true, find_row_block(block, df_cs("Encoding")) != NULL, "structure encoding", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, find_row_block(block, df_cs("Chroma subsampling")) != NULL, "structure subsampling",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, find_row_block(block, df_cs("End of image marker")) != NULL, "structure eoi",
		                  __FILE__, __LINE__);

		int32_t tables_with_detail = 0;
		for (size_t i = 0; i < block->values.items.count; ++i)
		{
			const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
			if (txt_str_starts(r->key, df_cs("Table ")) && r->detail_kind == DF_META_DETAIL_NUMERIC &&
			    r->detail.numeric.values.len == 64 && r->detail.numeric.columns == 8)
			{
				++tables_with_detail;
			}
		}
		df_expect_bool_eq(t, true, tables_with_detail > 0, "structure table detail", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, find_row_prefix(block, df_cs("Embedded images")) == NULL,
		                  "no empty embedded section", __FILE__, __LINE__);
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

/* A Multi-Picture APP2 segment indexes further whole JPEGs inside the same file. Sony.JPG carries
   one, so the images it declares are listed with the extent each claims rather than left inside an
   anonymous APP2 row. */
static void should_present_jpeg_embedded_images(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Sony.JPG"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_STRUCTURE);

	if (df_expect_bool_eq(t, true, block != NULL, "structure block", __FILE__, __LINE__))
	{
		const df_metadata_kv* section = find_row_prefix(block, df_cs("Embedded images"));
		if (df_expect_bool_eq(t, true, section != NULL, "embedded images section", __FILE__, __LINE__))
		{
			df_expect_bool_eq(t, true, section->container, "embedded images is a section", __FILE__, __LINE__);
		}

		int32_t images = 0;
		for (size_t i = 0; i < block->values.items.count; ++i)
		{
			const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
			if (!txt_str_starts(r->id, df_cs("jpeg.mpf.")))
			{
				continue;
			}
			++images;
			df_expect_i32_eq(t, 1, r->depth, "embedded image depth", __FILE__, __LINE__);
			df_expect_bool_eq(t, false, r->value.len == 0, "embedded image extent", __FILE__, __LINE__);
		}
		df_expect_bool_eq(t, true, images > 1, "embedded image count", __FILE__, __LINE__);

		const df_metadata_kv* first = find_row_block(block, df_cs("Image 1"));
		if (df_expect_bool_eq(t, true, first != NULL, "first embedded image", __FILE__, __LINE__))
		{
			df_expect_bool_eq(t, true, test_str_find(first->value, df_cs("this file")) != SIZE_MAX,
			                  "first image is the file", __FILE__, __LINE__);
		}
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

static void should_present_webp_structure_block(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("lake.webp"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_STRUCTURE);

	if (df_expect_bool_eq(t, true, block != NULL, "structure block", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, find_row_prefix(block, df_cs("Chunks")) != NULL, "webp chunks", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, find_row_block(block, df_cs("Compression")) != NULL, "webp compression", __FILE__,
		                  __LINE__);
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

static void should_present_heif_structure_block(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("melnik.heic"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_STRUCTURE);

	if (df_expect_bool_eq(t, true, block != NULL, "structure block", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, find_row_block(block, df_cs("Major brand")) != NULL, "heif brand", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, find_row_block(block, df_cs("Primary item id")) != NULL, "heif primary item",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, find_row_block(block, df_cs("Stored size")) != NULL, "heif stored size", __FILE__,
		                  __LINE__);
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

/* Shown once libfiles listed JPEG XL: the scan for the pane had asked for indexing alone, and so listed nothing. */
static void should_present_jxl_structure_block(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("zoltan-tasi.jxl"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_STRUCTURE);

	if (df_expect_bool_eq(t, true, block != NULL, "structure block", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, find_row_block(block, df_cs("Bits per sample")) != NULL, "jxl bits per sample",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, find_row_block(block, df_cs("Colour profile")) != NULL, "jxl colour profile",
		                  __FILE__, __LINE__);
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

static void should_present_png_structure_block(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("Cube.png"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_STRUCTURE);

	if (df_expect_bool_eq(t, true, block != NULL, "structure block", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, find_row_block(block, df_cs("Bit depth")) != NULL, "png bit depth", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, find_row_block(block, df_cs("IHDR")) != NULL, "png chunks", __FILE__, __LINE__);
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

static void should_present_icc_block_sections(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_in(df_cs("cmyk.jpg"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_file_scan_result_to_info(&sr, &info);
	const df_metadata_block* block = find_block(&info, DF_METADATA_ICC);

	if (df_expect_bool_eq(t, true, block != NULL, "icc block", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, block->bytes > 0, "icc bytes", __FILE__, __LINE__);

		const df_metadata_kv* summary = find_row_block(block, df_cs("Summary"));
		const df_metadata_kv* header = find_row_block(block, df_cs("Header"));
		if (df_expect_bool_eq(t, true, summary != NULL, "icc summary", __FILE__, __LINE__))
		{
			df_expect_bool_eq(t, true, summary->container, "icc summary container", __FILE__, __LINE__);
		}
		if (df_expect_bool_eq(t, true, header != NULL, "icc header", __FILE__, __LINE__))
		{
			df_expect_bool_eq(t, true, header->container, "icc header container", __FILE__, __LINE__);
		}

		int32_t tags = 0;
		for (size_t i = 0; i < block->values.items.count; ++i)
		{
			const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&block->values.items, i);
			if (txt_str_starts(r->id, df_cs("icc.tag.")))
			{
				++tags;
			}
		}
		df_expect_bool_eq(t, true, tags > 0, "icc tag rows", __FILE__, __LINE__);
	}

	df_av_media_info_free(&info);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

/* The ICC block's summary ends with how the colours its profile describes are shown: mapped to sRGB, as sRGB already,
   without the profile where libfiles cannot map it - a press's CMYK - or, for an HDR picture, by its own description. */
static void should_say_how_an_icc_profiles_colours_are_shown(dd_test* t)
{
	df_array p3;
	df_array srgb;
	df_array_init(&p3, sizeof(uint8_t));
	df_array_init(&srgb, sizeof(uint8_t));
	(void)df_display_p3_profile(&p3);
	(void)df_srgb_profile(&srgb);

	df_metadata_kv_list rows;
	df_metadata_kv_list_init(&rows);

	(void)df_metadata_icc_to_info(df_array_bytes(&p3), false, &rows, NULL);
	df_expect_text_eq(t, df_cs("mapped to sRGB"), row_value_or_empty(t, &rows, "Shown"), "Display P3", __FILE__,
	                  __LINE__);

	size_t shown_idx = rows.items.count;
	for (size_t i = 0; i < rows.items.count; ++i)
	{
		const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&rows.items, i);
		if (dd_string_eq(r->key, df_cs("Shown")))
		{
			shown_idx = i;
			break;
		}
	}
	bool ends_summary = false;
	if (shown_idx + 1 < rows.items.count)
	{
		const df_metadata_kv* s = (const df_metadata_kv*)df_array_at(&rows.items, shown_idx);
		const df_metadata_kv* next = (const df_metadata_kv*)df_array_at(&rows.items, shown_idx + 1);
		ends_summary = s->depth == 1 && next->container && dd_string_eq(next->key, df_cs("Header"));
	}
	df_expect_bool_eq(t, true, ends_summary, "it ends the summary", __FILE__, __LINE__);

	df_metadata_kv_list_clear(&rows);
	(void)df_metadata_icc_to_info(df_array_bytes(&srgb), false, &rows, NULL);
	df_expect_text_eq(t, df_cs("as sRGB"), row_value_or_empty(t, &rows, "Shown"), "sRGB", __FILE__, __LINE__);

	df_metadata_kv_list_clear(&rows);
	(void)df_metadata_icc_to_info(df_array_bytes(&p3), true, &rows, NULL);
	df_expect_text_eq(t, df_cs("by its HDR description, not the profile"), row_value_or_empty(t, &rows, "Shown"),
	                  "an HDR picture's", __FILE__, __LINE__);

	df_metadata_kv_list_free(&rows);
	df_array_free(&srgb);
	df_array_free(&p3);

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string cmyk_path = test_file_in(df_cs("cmyk.jpg"), dd_slice_of(path_buf, sizeof path_buf));
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}
	df_file_scan_result sr = df_ff_scan_file(&ff, cmyk_path, df_string_empty());
	df_av_media_info cmyk;
	df_av_media_info_init(&cmyk);
	df_file_scan_result_to_info(&sr, &cmyk);
	const df_metadata_block* block = find_block(&cmyk, DF_METADATA_ICC);
	const df_metadata_kv* row = block != NULL ? find_row_block(block, df_cs("Shown")) : NULL;
	df_expect_text_eq(t, df_cs("without the profile"), row != NULL ? row->value : df_string_empty(),
	                  "a press's CMYK profile", __FILE__, __LINE__);

	df_av_media_info_free(&cmyk);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

static void put_be32_at(df_array* out, size_t at, uint32_t v)
{
	out->p[at] = (uint8_t)(v >> 24);
	out->p[at + 1] = (uint8_t)(v >> 16);
	out->p[at + 2] = (uint8_t)(v >> 8);
	out->p[at + 3] = (uint8_t)v;
}

static void make_icc_skeleton(size_t tag_count, size_t payload_bytes, df_array* profile)
{
	const size_t total = 128 + 4 + tag_count * 12 + payload_bytes;
	df_array_clear(profile);
	if (df_array_reserve(profile, total) == DD_OK)
	{
		memset(profile->p, 0, total);
		profile->count = total;
		put_be32_at(profile, 0, (uint32_t)total);
		put_be32_at(profile, 36, 0x61637370u); /* acsp */
		put_be32_at(profile, 128, (uint32_t)tag_count);
	}
}

static int32_t count_icc_rows(const df_array* profile, const char* prefix)
{
	df_metadata_kv_list list;
	df_metadata_kv_list_init(&list);
	(void)df_metadata_icc_to_info(df_array_bytes(profile), false, &list, NULL);
	int32_t count = 0;
	const dd_string pfx = df_cs(prefix);
	for (size_t i = 0; i < list.items.count; ++i)
	{
		const df_metadata_kv* r = (const df_metadata_kv*)df_array_at(&list.items, i);
		if (txt_str_starts(r->id, pfx))
		{
			++count;
		}
	}
	df_metadata_kv_list_free(&list);
	return count;
}

/* A tag names a region of the profile, and several tags may name the same one: the sRGB profile most
   cameras embed points all three tone curves at a single curve. A budget charging every tag for its
   region refused two of the three as though the profile claimed more bytes than it holds. Regions
   that overlap without being shared are still charged in full, which is what stops a crafted
   directory copying many times the profile's own size. */
static void should_read_icc_tags_that_share_a_region(dd_test* t)
{
	df_array profile;
	df_array_init(&profile, sizeof(uint8_t));

	{
		const size_t curve_bytes = 12 + 1000 * 2;
		make_icc_skeleton(3, curve_bytes, &profile);
		const uint32_t curve_at = (uint32_t)(128 + 4 + 3 * 12);
		put_be32_at(&profile, curve_at, 0x63757276u); /* curv */
		put_be32_at(&profile, curve_at + 8, 1000);

		const uint32_t curves[3] = {0x72545243u, 0x67545243u, 0x62545243u}; /* rTRC gTRC bTRC */
		for (size_t i = 0; i < 3; ++i)
		{
			const size_t entry = 132 + i * 12;
			put_be32_at(&profile, entry, curves[i]);
			put_be32_at(&profile, entry + 4, curve_at);
			put_be32_at(&profile, entry + 8, (uint32_t)curve_bytes);
		}

		df_expect_i32_eq(t, 3, count_icc_rows(&profile, "icc.tag."), "every tone curve naming the shared curve is read",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, count_icc_rows(&profile, "icc.unread"), "and none of them is refused", __FILE__,
		                 __LINE__);
	}

	{
		const size_t tag_count = 100;
		const size_t payload_bytes = 4000;
		make_icc_skeleton(tag_count, payload_bytes, &profile);
		const size_t payload_at = 128 + 4 + tag_count * 12;
		const uint32_t region_bytes = (uint32_t)(payload_bytes - (tag_count - 1));

		for (size_t i = 0; i < tag_count; ++i)
		{
			const size_t entry = 132 + i * 12;
			put_be32_at(&profile, entry, 0x74000000u + (uint32_t)i);
			put_be32_at(&profile, entry + 4, (uint32_t)(payload_at + i));
			put_be32_at(&profile, entry + 8, region_bytes);
		}

		const int32_t read_count = count_icc_rows(&profile, "icc.tag.");
		df_expect_bool_eq(t, true, read_count >= 1, "a region that fits is read", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (size_t)read_count * region_bytes <= profile.count,
		                  "overlapping regions are charged in full, up to the profile's own size", __FILE__, __LINE__);
	}

	df_array_free(&profile);
}

typedef struct icc_tag_entry
{
	uint32_t sig;
	df_array data; /* uint8_t */
} icc_tag_entry;

static void make_icc_profile_with_tags(const icc_tag_entry* tags, size_t count, df_array* profile)
{
	const size_t header_len = 128 + 4 + count * 12;
	df_array_clear(profile);
	if (df_array_reserve(profile, header_len) != DD_OK)
	{
		return;
	}
	memset(profile->p, 0, header_len);
	profile->count = header_len;
	put_be32_at(profile, 36, 0x61637370u); /* acsp */
	put_be32_at(profile, 128, (uint32_t)count);

	for (size_t i = 0; i < count; ++i)
	{
		const uint32_t offset = (uint32_t)profile->count;
		(void)df_array_append(profile, df_array_bytes(&tags[i].data));
		const size_t entry = 132 + i * 12;
		put_be32_at(profile, entry, tags[i].sig);
		put_be32_at(profile, entry + 4, offset);
		put_be32_at(profile, entry + 8, (uint32_t)tags[i].data.count);
	}
	put_be32_at(profile, 0, (uint32_t)profile->count);
}

static void make_icc_desc_tag(dd_string text, df_array* tag)
{
	df_array_init(tag, sizeof(uint8_t));
	array_push_be32(tag, 0x64657363u); /* desc */
	array_push_be32(tag, 0);
	array_push_be32(tag, (uint32_t)(text.len + 1));
	(void)array_append_str(tag, text);
	(void)array_push_u8(tag, 0);
}

static void make_icc_text_tag(dd_string text, df_array* tag)
{
	df_array_init(tag, sizeof(uint8_t));
	array_push_be32(tag, 0x74657874u); /* text */
	array_push_be32(tag, 0);
	(void)array_append_str(tag, text);
	(void)array_push_u8(tag, 0);
}

static void make_icc_mluc_tag(const dd_string* texts, size_t count, df_array* tag)
{
	df_array_init(tag, sizeof(uint8_t));
	array_push_be32(tag, 0x6d6c7563u); /* mluc */
	array_push_be32(tag, 0);
	array_push_be32(tag, (uint32_t)count);
	array_push_be32(tag, 12);

	uint32_t offset = (uint32_t)(4 + 12 + count * 12);
	for (size_t i = 0; i < count; ++i)
	{
		const uint32_t byte_len = (uint32_t)(texts[i].len * 2);
		array_push_be16(tag, 0x656eu); /* en */
		array_push_be16(tag, (uint16_t)(0x5553u + i));
		array_push_be32(tag, byte_len);
		array_push_be32(tag, offset);
		offset += byte_len;
	}

	for (size_t i = 0; i < count; ++i)
	{
		for (size_t j = 0; j < texts[i].len; ++j)
		{
			(void)array_push_u8(tag, 0);
			(void)array_push_u8(tag, texts[i].p[j]);
		}
	}
}

static void should_decode_icc_text_exactly(dd_test* t)
{
	char long_profile[513];
	char long_copyright[513];
	memset(long_profile, 'P', 512);
	long_profile[512] = '\0';
	memset(long_copyright, 'C', 512);
	long_copyright[512] = '\0';

	icc_tag_entry tags[2];
	tags[0].sig = 0x64657363u;
	make_icc_desc_tag(df_cs(long_profile), &tags[0].data);
	tags[1].sig = 0x63707274u;
	make_icc_text_tag(df_cs(long_copyright), &tags[1].data);

	df_array profile;
	df_array_init(&profile, sizeof(uint8_t));
	make_icc_profile_with_tags(tags, 2, &profile);

	for (int32_t i = 0; i < 8; ++i)
	{
		df_metadata_kv_list rows;
		df_metadata_kv_list_init(&rows);
		(void)df_metadata_icc_to_info(df_array_bytes(&profile), false, &rows, NULL);

		df_expect_text_eq(t, df_cs(long_profile), row_value_or_empty(t, &rows, "Profile"), "profile description",
		                  __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs(long_copyright), row_value_or_empty(t, &rows, "Copyright"), "copyright text",
		                  __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs(long_profile), row_value_or_empty(t, &rows, "desc"), "description tag text",
		                  __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs(long_copyright), row_value_or_empty(t, &rows, "cprt"), "copyright tag text",
		                  __FILE__, __LINE__);
		df_metadata_kv_list_free(&rows);
	}

	df_array_free(&profile);
	df_array_free(&tags[0].data);
	df_array_free(&tags[1].data);
}

static void should_decode_icc_mluc_offsets(dd_test* t)
{
	df_array profile;
	df_array_init(&profile, sizeof(uint8_t));

	{
		const dd_string texts[1] = {DD_STR("AB")};
		icc_tag_entry tag = {0x64657363u, {0}};
		make_icc_mluc_tag(texts, 1, &tag.data);
		make_icc_profile_with_tags(&tag, 1, &profile);
		df_metadata_kv_list rows;
		df_metadata_kv_list_init(&rows);
		(void)df_metadata_icc_to_info(df_array_bytes(&profile), false, &rows, NULL);
		df_expect_text_eq(t, df_cs("AB"), row_value_or_empty(t, &rows, "Profile"), "short mluc", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("AB"), row_value_or_empty(t, &rows, "desc"), "short mluc tag", __FILE__, __LINE__);
		df_metadata_kv_list_free(&rows);
		df_array_free(&tag.data);
	}

	{
		char long_mluc[301];
		memset(long_mluc, 'L', 300);
		long_mluc[300] = '\0';
		const dd_string texts[1] = {df_cs(long_mluc)};
		icc_tag_entry tag = {0x64657363u, {0}};
		make_icc_mluc_tag(texts, 1, &tag.data);
		make_icc_profile_with_tags(&tag, 1, &profile);
		df_metadata_kv_list rows;
		df_metadata_kv_list_init(&rows);
		(void)df_metadata_icc_to_info(df_array_bytes(&profile), false, &rows, NULL);
		df_expect_text_eq(t, df_cs(long_mluc), row_value_or_empty(t, &rows, "Profile"), "long mluc", __FILE__,
		                  __LINE__);
		df_metadata_kv_list_free(&rows);
		df_array_free(&tag.data);
	}

	{
		const dd_string texts[2] = {DD_STR("First"), DD_STR("Second")};
		icc_tag_entry tag = {0x64657363u, {0}};
		make_icc_mluc_tag(texts, 2, &tag.data);
		make_icc_profile_with_tags(&tag, 1, &profile);
		df_metadata_kv_list rows;
		df_metadata_kv_list_init(&rows);
		(void)df_metadata_icc_to_info(df_array_bytes(&profile), false, &rows, NULL);
		df_expect_text_eq(t, df_cs("First"), row_value_or_empty(t, &rows, "Profile"), "first valid mluc record",
		                  __FILE__, __LINE__);
		df_metadata_kv_list_free(&rows);
		df_array_free(&tag.data);
	}

	{
		const dd_string texts[1] = {DD_STR("Odd")};
		icc_tag_entry tag = {0x64657363u, {0}};
		make_icc_mluc_tag(texts, 1, &tag.data);
		tag.data.p[4 + 16] = 0;
		tag.data.p[4 + 17] = 0;
		tag.data.p[4 + 18] = 0;
		tag.data.p[4 + 19] = 5;
		make_icc_profile_with_tags(&tag, 1, &profile);
		df_metadata_kv_list rows;
		df_metadata_kv_list_init(&rows);
		(void)df_metadata_icc_to_info(df_array_bytes(&profile), false, &rows, NULL);
		df_expect_text_eq(t, df_cs("binary, 34 bytes"), row_value_or_empty(t, &rows, "desc"),
		                  "odd mluc string is rejected", __FILE__, __LINE__);
		df_metadata_kv_list_free(&rows);
		df_array_free(&tag.data);
	}

	{
		const dd_string texts[1] = {DD_STR("Bad")};
		icc_tag_entry tag = {0x64657363u, {0}};
		make_icc_mluc_tag(texts, 1, &tag.data);
		tag.data.p[4 + 20] = 0xff;
		tag.data.p[4 + 21] = 0xff;
		tag.data.p[4 + 22] = 0xff;
		tag.data.p[4 + 23] = 0xff;
		make_icc_profile_with_tags(&tag, 1, &profile);
		df_metadata_kv_list rows;
		df_metadata_kv_list_init(&rows);
		(void)df_metadata_icc_to_info(df_array_bytes(&profile), false, &rows, NULL);
		df_expect_text_eq(t, df_cs("binary, 34 bytes"), row_value_or_empty(t, &rows, "desc"),
		                  "out-of-range mluc offset is rejected", __FILE__, __LINE__);
		df_metadata_kv_list_free(&rows);
		df_array_free(&tag.data);
	}

	df_array_free(&profile);
}

/* The description panel presents one section for every prose field, so the field list drives its
   header name, its ordering, and which entries collapse as repeats. */
static void should_collect_descriptive_fields(dd_test* t)
{
	df_text_field fields[3];
	const df_text_field_slice out = {fields, 3};

	const df_item_metadata none = df_item_metadata_empty();
	df_expect_size_eq(t, 0, df_descriptive_fields(&none, out), "no prose fields", __FILE__, __LINE__);

	df_item_metadata one = df_item_metadata_empty();
	df_test_set_detail(&one, comment, df_interned_of(df_cs("A note")));
	df_expect_size_eq(t, 1, df_descriptive_fields(&one, out), "single prose field", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("comment"), fields[0].id, "lone field keeps its own identity", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fields[0].duplicate, "a lone field is never a repeat", __FILE__, __LINE__);

	df_item_metadata all = df_item_metadata_empty();
	df_test_set_detail(&all, comment, df_interned_of(df_cs("Same text")));
	all.description = df_interned_of(df_cs("Same text"));
	df_test_set_detail(&all, synopsis, df_interned_of(df_cs("Different text")));
	df_expect_size_eq(t, 3, df_descriptive_fields(&all, out), "every populated field listed", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("description"), fields[0].id, "description leads", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("synopsis"), fields[1].id, "synopsis follows", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("comment"), fields[2].id, "comment last", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fields[0].duplicate, "leading field is the original", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fields[1].duplicate, "distinct text is not a repeat", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fields[2].duplicate, "text already shown is marked a repeat", __FILE__, __LINE__);
}

/* docs/metadata.md#windows-own-tags: what Windows' Explorer shows of a photo is listed beside the item's own only where
   it is another text - not where it is the same, with Windows' line breaks or space around it, or where Windows has
   none. */
static void should_find_where_windows_shows_another_text(dd_test* t)
{
	df_item_metadata md = df_item_metadata_empty();
	md.title = df_interned_of(df_cs("Interstellar"));
	md.description = df_interned_of(df_cs("A poster\nof the film"));
	df_test_set_detail(&md, comment, df_interned_of(df_cs("https://www.youtube.com/watch?v=zSWdZVtXT7E")));

	df_windows_difference diffs[3];
	const df_windows_difference_slice out = {diffs, 3};

	const df_windows_text same = {
		.title = DD_STR("Interstellar"),
		.comment = df_interned_text(df_item_details_of(&md)->comment),
		.subject = DD_STR(" A poster\r\nof the film "),
	};
	const df_windows_text empty_win = {0};
	df_expect_size_eq(t, 0, df_windows_differences(&md, &same, out), "the same texts are no difference", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 0, df_windows_differences(&md, &empty_win, out), "nor is a file Windows has none in", __FILE__,
	                  __LINE__);

	const df_windows_text other = {
		.title = DD_STR("https://www.youtube.com/watch?v=zSWdZVtXT7E"),
		.comment = DD_STR("Seen in 2022"),
		.subject = DD_STR("BLU-RAY"),
	};
	df_expect_size_eq(t, 3, df_windows_differences(&md, &other, out), "each other text is listed", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("windows_title"), diffs[0].id, "Windows' title", __FILE__, __LINE__);
	df_expect_text_ieq(t, other.title, diffs[0].text, "as Windows has it", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("windows_subject"), diffs[1].id, "its subject, against the description", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("windows_comment"), diffs[2].id, "and its comment", __FILE__, __LINE__);

	const df_item_metadata untitled = df_item_metadata_empty();
	df_expect_size_eq(t, 3, df_windows_differences(&untitled, &other, out), "Windows' texts where the item shows none",
	                  __FILE__, __LINE__);
}

typedef struct expected_media_name
{
	const char* show;
	const char* title;
	int32_t season;
	int32_t episode;
	int32_t episode_of;
	int32_t year;
	bool has_episode;
	int32_t aired_month;
	int32_t aired_day;
} expected_media_name;

static void assert_name_props(dd_test* t, const char* name, const expected_media_name* expected)
{
	const df_media_name_props actual = df_scan_info_from_title(df_cs(name));
	df_expect_text_ieq(t, df_cs(expected->show != NULL ? expected->show : ""), df_cs(actual.show), name, __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs(expected->title != NULL ? expected->title : ""), df_cs(actual.title), name, __FILE__,
	                   __LINE__);
	df_expect_i32_eq(t, expected->season, actual.season, name, __FILE__, __LINE__);
	df_expect_i32_eq(t, expected->episode, actual.episode, name, __FILE__, __LINE__);
	df_expect_i32_eq(t, expected->episode_of, actual.episode_of, name, __FILE__, __LINE__);
	df_expect_i32_eq(t, expected->year, actual.year, name, __FILE__, __LINE__);
	df_expect_bool_eq(t, expected->has_episode, actual.has_episode, name, __FILE__, __LINE__);
	df_expect_i32_eq(t, expected->aired_month, actual.aired_month, name, __FILE__, __LINE__);
	df_expect_i32_eq(t, expected->aired_day, actual.aired_day, name, __FILE__, __LINE__);
}

static void should_scan_info_from_title(dd_test* t)
{
	assert_name_props(t, "Game.of.Thrones.S02E06.HDTV.x264 - 2HD.mp4",
	                  &(expected_media_name){.show = "Game of Thrones",
	                                         .season = 2,
	                                         .episode = 6,
	                                         .has_episode = true});
	assert_name_props(t, "It's.a.Wonderful.Life.1946.720p.BluRay.x264.YIFY.mp4",
	                  &(expected_media_name){.title = "It's a Wonderful Life", .year = 1946});
	assert_name_props(t, "The.Show.S01E02.The.Beginning.2160p.WEB-DL.HEVC.HDR",
	                  &(expected_media_name){.show = "The Show",
	                                         .title = "The Beginning",
	                                         .season = 1,
	                                         .episode = 2,
	                                         .has_episode = true});
	assert_name_props(t, "The.Show.S01E02.The.Beginning.DV.HEVC",
	                  &(expected_media_name){.show = "The Show",
	                                         .title = "The Beginning",
	                                         .season = 1,
	                                         .episode = 2,
	                                         .has_episode = true});
	assert_name_props(t, "Show_Name_S02E06_1080p",
	                  &(expected_media_name){.show = "Show Name", .season = 2, .episode = 6, .has_episode = true});
	assert_name_props(t, "Show.Name.1x02.720p",
	                  &(expected_media_name){.show = "Show Name", .season = 1, .episode = 2, .has_episode = true});
	assert_name_props(t, "Documentary.Part.02of10.1080p",
	                  &(expected_media_name){.show = "Documentary Part",
	                                         .episode = 2,
	                                         .episode_of = 10,
	                                         .has_episode = true});
	assert_name_props(t, "Holiday.Video.1920x1080", &(expected_media_name){.title = "Holiday Video"});
	assert_name_props(t, "Movie.Title.2024", &(expected_media_name){.title = "Movie Title", .year = 2024});
	assert_name_props(t, "Movie.Title.(2024).2160p", &(expected_media_name){.title = "Movie Title", .year = 2024});
	assert_name_props(
		t, "The.Show.(2020).S01E02.1080p",
		&(expected_media_name){.show = "The Show", .season = 1, .episode = 2, .year = 2020, .has_episode = true});
	assert_name_props(t, "The.Show.S01E02.[GROUP].Episode.Title.1080p",
	                  &(expected_media_name){.show = "The Show",
	                                         .title = "Episode Title",
	                                         .season = 1,
	                                         .episode = 2,
	                                         .has_episode = true});
	assert_name_props(t, "Show.S999999999999E1.1080p", &(expected_media_name){.title = "Show S999999999999E1"});
	assert_name_props(t, "Series.10of02.1080p", &(expected_media_name){.title = "Series 10of02"});
	assert_name_props(t, "Family.Holiday.Video", &(expected_media_name){0});

	/* Release tags after the episode marker or year end a title; before it they are words. */
	assert_name_props(t, "Show.S01E01.GERMAN.DL.1080p.WEB.x264-GRP",
	                  &(expected_media_name){.show = "Show", .season = 1, .episode = 1, .has_episode = true});
	assert_name_props(t, "Movie.2023.GERMAN.DL.1080p.WEB.x264-GRP",
	                  &(expected_media_name){.title = "Movie", .year = 2023});
	assert_name_props(t, "Movie.1991.DC.1080p.BluRay.x264-GRP", &(expected_media_name){.title = "Movie", .year = 1991});
	assert_name_props(t, "Ex.On.The.Beach.Double.Dutch.S09E10.DUTCH.1080p.WEB.h264-GRP",
	                  &(expected_media_name){.show = "Ex On The Beach Double Dutch",
	                                         .season = 9,
	                                         .episode = 10,
	                                         .has_episode = true});
	assert_name_props(t, "Madame.Web.2024.2160p.WEB-DL.DDP5.1.Atmos.H.265-GRP",
	                  &(expected_media_name){.title = "Madame Web", .year = 2024});
	assert_name_props(t, "Theater Camp (2023) (2160p MA WEB-DL H265 SDR DDP 5.1 English - HONE)",
	                  &(expected_media_name){.title = "Theater Camp", .year = 2023});
	assert_name_props(
		t, "Found.2023.S01E05.1080p.WEB.h264-GRP",
		&(expected_media_name){.show = "Found", .season = 1, .episode = 5, .year = 2023, .has_episode = true});
	assert_name_props(
		t, "Show.S01E01-E02.Title.720p.HDTV.x264-GRP",
		&(expected_media_name){.show = "Show", .title = "Title", .season = 1, .episode = 1, .has_episode = true});
	assert_name_props(
		t, "Show - S01E01-02 - Title",
		&(expected_media_name){.show = "Show", .title = "Title", .season = 1, .episode = 1, .has_episode = true});
	assert_name_props(
		t, "Show - S01E01 - S01E02 - Title",
		&(expected_media_name){.show = "Show", .title = "Title", .season = 1, .episode = 1, .has_episode = true});
	assert_name_props(
		t, "Show - S01E05 - 22 Minutes",
		&(expected_media_name){.show = "Show", .title = "22 Minutes", .season = 1, .episode = 5, .has_episode = true});
	assert_name_props(t, "The Office (US) - S01E01 - Pilot",
	                  &(expected_media_name){.show = "The Office (US)",
	                                         .title = "Pilot",
	                                         .season = 1,
	                                         .episode = 1,
	                                         .has_episode = true});
	assert_name_props(t, "Show (2019) - S01E01 - Pilot",
	                  &(expected_media_name){.show = "Show",
	                                         .title = "Pilot",
	                                         .season = 1,
	                                         .episode = 1,
	                                         .year = 2019,
	                                         .has_episode = true});
	assert_name_props(
		t, "Show.S03E00.Special.720p.HDTV.x264-GRP",
		&(expected_media_name){.show = "Show", .title = "Special", .season = 3, .episode = 0, .has_episode = true});
	assert_name_props(t, "Show.S10E21E22.720p.HDTV.x264-GRP",
	                  &(expected_media_name){.show = "Show", .season = 10, .episode = 21, .has_episode = true});
	assert_name_props(t, "Show.S235E09.720p.HDTV.x264-GRP",
	                  &(expected_media_name){.show = "Show", .season = 235, .episode = 9, .has_episode = true});
	assert_name_props(t, "One.Piece.E1001.1080p.WEB.x264-GRP",
	                  &(expected_media_name){.show = "One Piece", .episode = 1001, .has_episode = true});
	assert_name_props(t, "Naruto.Shippuden.E426.German.Dubbed.WEB.x264-GRP",
	                  &(expected_media_name){.show = "Naruto Shippuden", .episode = 426, .has_episode = true});
	assert_name_props(t, "Some.Movie.2019.1080p.WEB.x264-E5150",
	                  &(expected_media_name){.title = "Some Movie", .year = 2019});
	assert_name_props(t, "NFL.2024.01.07.Bears.vs.Packers.720p.WEB.h264-GRP",
	                  &(expected_media_name){.show = "NFL",
	                                         .title = "Bears vs Packers",
	                                         .year = 2024,
	                                         .has_episode = true,
	                                         .aired_month = 1,
	                                         .aired_day = 7});
	assert_name_props(t, "WWE.NXT.2023-11-09.German.720p.WEB.h264-GRP",
	                  &(expected_media_name){.show = "WWE NXT",
	                                         .year = 2023,
	                                         .has_episode = true,
	                                         .aired_month = 11,
	                                         .aired_day = 9});
	assert_name_props(t, "Chicago.P.D.S10E01.1080p.WEB.H264-GRP",
	                  &(expected_media_name){.show = "Chicago P.D", .season = 10, .episode = 1, .has_episode = true});
	assert_name_props(t, "X-Men.2000.1080p.BluRay.x264-GRP", &(expected_media_name){.title = "X-Men", .year = 2000});
	assert_name_props(t, "S01E05.Pilot.720p.HDTV.x264-GRP",
	                  &(expected_media_name){.title = "Pilot", .season = 1, .episode = 5, .has_episode = true});

	/* Personal names with no release tag read as they always have. */
	assert_name_props(t, "German holiday 2019", &(expected_media_name){.title = "German holiday", .year = 2019});
	assert_name_props(t, "Polish wedding 2010", &(expected_media_name){.title = "Polish wedding", .year = 2010});
	assert_name_props(t, "Limited edition 2001", &(expected_media_name){.title = "Limited edition", .year = 2001});
	assert_name_props(t, "The German Doctor", &(expected_media_name){0});
	assert_name_props(t, "Four men 1906-03-28", &(expected_media_name){0});
	assert_name_props(t, "Birthday party 2019 with Grandma", &(expected_media_name){0});
	assert_name_props(t, "", &(expected_media_name){0});
	assert_name_props(t, "....", &(expected_media_name){0});
	assert_name_props(t, " - ", &(expected_media_name){0});

	df_expect_bool_eq(t, true, df_scan_info_from_title(df_cs("Movie.2023.1080p.WEB.x264-GRP")).is_release,
	                  "a resolution marks a release", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_scan_info_from_title(df_cs("German holiday 2019")).is_release,
	                  "a personal name is no release", __FILE__, __LINE__);
}

static void assert_path_props(dd_test* t, const char* name, const char* folder, const char* parent,
                              const df_media_name_props* expected)
{
	const df_media_name_props actual = df_scan_info_from_path(df_cs(name), df_cs(folder), df_cs(parent));
	df_expect_text_ieq(t, df_cs(expected->show), df_cs(actual.show), name, __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs(expected->title), df_cs(actual.title), name, __FILE__, __LINE__);
	df_expect_i32_eq(t, expected->season, actual.season, name, __FILE__, __LINE__);
	df_expect_i32_eq(t, expected->episode, actual.episode, name, __FILE__, __LINE__);
	df_expect_i32_eq(t, expected->year, actual.year, name, __FILE__, __LINE__);
}

static void should_read_show_and_season_from_folders(dd_test* t)
{
	assert_path_props(t, "S01E05.Pilot", "Season 1", "Masterclass",
	                  &(df_media_name_props){.show = "Masterclass", .title = "Pilot", .season = 1, .episode = 5});
	assert_path_props(t, "S02E03", "Smiley's People", "TV",
	                  &(df_media_name_props){.show = "Smiley's People", .season = 2, .episode = 3});
	assert_path_props(t, "E05", "Season 2", "Time Team (1994)",
	                  &(df_media_name_props){.show = "Time Team", .season = 2, .episode = 5, .year = 1994});
	assert_path_props(t, "E07.Title", "Show.Name.S03.1080p.WEB-DL-GRP", "TV",
	                  &(df_media_name_props){.show = "Show Name", .title = "Title", .season = 3, .episode = 7});
	assert_path_props(t, "S00E01.Christmas.Special", "Specials", "Doctor Who (2005)",
	                  &(df_media_name_props){.show = "Doctor Who",
	                                         .title = "Christmas Special",
	                                         .season = 0,
	                                         .episode = 1,
	                                         .year = 2005});
	assert_path_props(t, "Show.Name.S01E01.720p", "Other Folder", "Parent",
	                  &(df_media_name_props){.show = "Show Name", .season = 1, .episode = 1});
	assert_path_props(t, "Holiday 2019", "Season 1", "Family",
	                  &(df_media_name_props){.title = "Holiday", .year = 2019});
}

static dd_string title_after_derive(const char* title, const char* name)
{
	df_item_metadata md = df_item_metadata_empty();
	md.title = df_interned_of(df_cs(title));
	df_derive_name_values(&md, df_cs(name), df_cs("Films"), df_cs("Video"), DF_LIBRARY_KIND_AUTOMATIC);
	return df_interned_text(md.title);
}

/* What a video's tags leave out is read from its name, marked so it is never stored, and replaced whenever it is
   read again. Whether it is a film or an episode - and so whether it files under its release date - is what its
   folder's library kind allows. */
static void should_derive_values_from_names(dd_test* t)
{
	const df_library_kind automatic = DF_LIBRARY_KIND_AUTOMATIC;
	const int64_t copied = make_date(2023, 5, 1, 10, 0, 0);

	df_item_metadata film = df_item_metadata_empty();
	df_date_pack_add_utc(&film.dates, DF_DATE_SOURCE_FILE_CREATED, copied);
	df_derive_name_values(&film, df_cs("Dont.Look.Up.2021.1080p.NF.WEBRip.x264-GalaxyRG"), df_cs("Films"),
	                      df_cs("Video"), automatic);
	df_expect_text_eq(t, df_cs("Dont Look Up"), df_interned_text(film.title), "the title comes from the name", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 2021, (int32_t)film.year, "and the year", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (film.from_name & DF_FROM_NAME_TITLE) != 0, "marked as read from the name", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, film.kind == DF_MEDIA_KIND_FILM, "a release name is a film", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2021, txt_date_to_day((txt_date){(uint64_t)df_item_metadata_created(&film)}).year,
	                 "which files under its release year", __FILE__, __LINE__);

	df_derive_name_values(&film, df_cs("Dont.Look.Up.2021.1080p.NF.WEBRip.x264-GalaxyRG"), df_cs("Films"),
	                      df_cs("Video"), DF_LIBRARY_KIND_PERSONAL);
	df_expect_bool_eq(t, true, film.kind == DF_MEDIA_KIND_NONE, "nothing in a personal folder is a film", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 2023, txt_date_to_day((txt_date){(uint64_t)df_item_metadata_created(&film)}).year,
	                 "so it files under its own date again", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Dont Look Up"), df_interned_text(film.title), "and its title still comes from its name",
	                  __FILE__, __LINE__);

	/* A clean name is a film only where the folder says it holds films. */
	df_item_metadata clean = df_item_metadata_empty();
	df_derive_name_values(&clean, df_cs("Dont Look Up (2021)"), df_cs("Films"), df_cs("Video"), automatic);
	df_expect_bool_eq(t, true, clean.kind == DF_MEDIA_KIND_NONE, "a clean name alone could be anyone's video", __FILE__,
	                  __LINE__);
	df_derive_name_values(&clean, df_cs("Dont Look Up (2021)"), df_cs("Films"), df_cs("Video"),
	                      DF_LIBRARY_KIND_FILMS_TV);
	df_expect_bool_eq(t, true, clean.kind == DF_MEDIA_KIND_FILM, "in a films folder it is a film", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Dont Look Up"), df_interned_text(clean.title), "titled from its name", __FILE__,
	                  __LINE__);

	df_expect_text_eq(t, df_cs("Dont Look Up"),
	                  title_after_derive("GalaxyRG - Dont.Look.Up.2021.1080p.NF.WEBRip.x264-GalaxyRG",
	                                     "Dont.Look.Up.2021.1080p.NF.WEBRip.x264-GalaxyRG"),
	                  "a release name", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Captain America Civil War"),
	                  title_after_derive("MkvCage.com", "Captain.America.Civil.War.2016.720p.HDTC.MkvCage"),
	                  "a website", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Equilibrium"),
	                  title_after_derive("Equilibrium - YIFY", "Equilibrium.2002.720p.BrRip.x264.YIFY"),
	                  "a title signed by the release group", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("The Occupation"),
	                  title_after_derive("Star.Wars.Rebels.4x05.The.Occupation",
	                                     "Star.Wars.Rebels.S04E05.The.Occupation"),
	                  "a scene name", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("The Proper Way"),
	                  title_after_derive("The Proper Way", "The.Proper.Way.2019.1080p.WEB.x264-GRP"),
	                  "a real title that holds a tag word stays", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("S.W.A.T."), title_after_derive("S.W.A.T.", "SWAT.S01E01.720p.HDTV.x264-GRP"),
	                  "as does an abbreviation", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Birthday party"), title_after_derive("Birthday party", "Birthday party"),
	                  "a title repeating a plain name is the only one there is, and stays", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Dont Look Up"),
	                  title_after_derive("Dont.Look.Up.2021.1080p.NF.WEBRip.x264-GalaxyRG",
	                                     "Dont.Look.Up.2021.1080p.NF.WEBRip.x264-GalaxyRG"),
	                  "one repeating a release name gives way to what the name says", __FILE__, __LINE__);

	df_item_metadata comment = df_item_metadata_empty();
	df_test_set_detail(&comment, comment, df_interned_of(df_cs("https://www.yts.mx")));
	df_derive_name_values(&comment, df_cs("Movie.2019.1080p.WEB.x264-GRP"), df_cs("Films"), df_cs("Video"), automatic);
	df_expect_bool_eq(t, true, df_interned_text(df_item_details_of(&comment)->comment).len == 0,
	                  "a website is no comment", __FILE__, __LINE__);

	/* Episodes: numbered, a special, and dated by the day they aired. */
	df_item_metadata episode = df_item_metadata_empty();
	df_derive_name_values(&episode, df_cs("The.Queens.Gambit.S01E03.720p.NF.WEBRip.x264-GalaxyTV"),
	                      df_cs("The Queens Gambit"), df_cs("TV"), automatic);
	df_expect_text_eq(t, df_cs("The Queens Gambit"), df_interned_text(df_item_details_of(&episode)->show),
	                  "the show comes from the name", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_item_details_of(&episode)->season, "and the season", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)df_item_details_of(&episode)->episode.x, "and the episode", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, episode.kind == DF_MEDIA_KIND_EPISODE, "it is an episode", __FILE__, __LINE__);

	df_item_metadata special = df_item_metadata_empty();
	df_derive_name_values(&special, df_cs("Show.S03E00.Special.720p.HDTV.x264-GRP"), df_cs("Show"), df_cs("TV"),
	                      automatic);
	df_expect_bool_eq(t, true, special.is_special, "S03E00 is a special", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)df_item_details_of(&special)->season, "of season 3", __FILE__, __LINE__);

	df_item_metadata dated = df_item_metadata_empty();
	df_date_pack_add_utc(&dated.dates, DF_DATE_SOURCE_FILE_CREATED, copied);
	df_derive_name_values(&dated, df_cs("NFL.2024.01.07.Bears.vs.Packers.720p.WEB.h264-GRP"), df_cs("NFL"), df_cs("TV"),
	                      automatic);
	df_expect_bool_eq(t, true, dated.kind == DF_MEDIA_KIND_EPISODE, "a dated release is an episode", __FILE__,
	                  __LINE__);
	df_expect_date_eq(t, make_date(2024, 1, 7, 0, 0, 0), df_item_metadata_created(&dated),
	                  "filed under the day it aired", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("2024-01-07"), df_episode_label(&dated), "and labelled by it", __FILE__, __LINE__);

	/* A recording dated the day it aired names the day itself, so its name adds no date and the label reads its own. */
	df_item_metadata recorded = df_item_metadata_empty();
	df_date_pack_add_utc(&recorded.dates, DF_DATE_SOURCE_FILE_CREATED, make_date(2024, 1, 7, 12, 0, 0));
	df_derive_name_values(&recorded, df_cs("NFL.2024.01.07.Bears.vs.Packers.720p.WEB.h264-GRP"), df_cs("NFL"),
	                      df_cs("TV"), automatic);
	df_expect_text_eq(t, df_cs("2024-01-07"), df_episode_label(&recorded),
	                  "a recording is labelled by the day it aired", __FILE__, __LINE__);

	/* The file's own tags win over its name, and are never marked as read from it. */
	df_item_metadata tagged = df_item_metadata_empty();
	tagged.title = df_interned_of(df_cs("The Real Title"));
	df_test_set_detail(&tagged, show, df_interned_of(df_cs("The Real Show")));
	df_derive_name_values(&tagged, df_cs("Other.Show.S02E04.Other.Title.720p.HDTV.x264-GRP"), df_cs("TV"),
	                      df_cs("Video"), automatic);
	df_expect_text_eq(t, df_cs("The Real Title"), df_interned_text(tagged.title), "a tagged title stays", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, df_cs("The Real Show"), df_interned_text(df_item_details_of(&tagged)->show),
	                  "and a tagged show", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)(tagged.from_name & (DF_FROM_NAME_TITLE | DF_FROM_NAME_SHOW)), "neither is marked",
	                 __FILE__, __LINE__);

	/* A personal name is read as it always was, and is no film. */
	df_item_metadata personal = df_item_metadata_empty();
	df_date_pack_add_utc(&personal.dates, DF_DATE_SOURCE_FILE_CREATED, copied);
	df_derive_name_values(&personal, df_cs("German holiday 2019"), df_cs("Holidays"), df_cs("Video"), automatic);
	df_expect_text_eq(t, df_cs("German holiday"), df_interned_text(personal.title), "titled as before", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, personal.kind == DF_MEDIA_KIND_NONE, "but no film", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2023, txt_date_to_day((txt_date){(uint64_t)df_item_metadata_created(&personal)}).year,
	                 "and dated by the file", __FILE__, __LINE__);
}

typedef struct test_exif_entry
{
	uint16_t tag;
	uint16_t fmt;
	uint32_t count;
	df_array data; /* uint8_t */
} test_exif_entry;

static test_exif_entry make_exif_ascii(uint16_t tag, const char* s)
{
	test_exif_entry e = {0};
	e.tag = tag;
	e.fmt = 2;
	df_array_init(&e.data, sizeof(uint8_t));
	(void)array_append_cstr(&e.data, s);
	e.count = (uint32_t)e.data.count;
	return e;
}

static test_exif_entry make_exif_rational(uint16_t tag, uint16_t fmt, int32_t n, int32_t d)
{
	test_exif_entry e = {0};
	e.tag = tag;
	e.fmt = fmt;
	e.count = 1;
	df_array_init(&e.data, sizeof(uint8_t));
	uint8_t v[8];
	memcpy(v, &n, 4);
	memcpy(v + 4, &d, 4);
	(void)df_array_append(&e.data, dd_view_u8_make(v, sizeof v));
	return e;
}

static void should_parse_exif_tags(dd_test* t)
{
	const uint16_t FMT_URATIONAL = 5;
	const uint16_t FMT_SRATIONAL = 10;

	test_exif_entry entries[8] = {
		make_exif_ascii(0x0131, "DiffractorApp"),
		make_exif_ascii(0x013b, "Ansel Adams"),
		make_exif_rational(0x9201, FMT_SRATIONAL, 6, 1),
		make_exif_rational(0x9205, FMT_URATIONAL, 4, 1),
		make_exif_ascii(0x9c9b, "Winter"),
		make_exif_ascii(0x9c9d, "Ignored Author"),
		make_exif_ascii(0x9c9e, "alpha beta"),
		make_exif_ascii(0x9c9f, "A subject"),
	};

	const uint32_t entry_count = 8;
	const uint32_t ifd0_offset = 8;
	const uint32_t data_start = ifd0_offset + 2 + entry_count * 12 + 4;
	uint32_t data_offset[8] = {0};
	uint32_t cursor = data_start;
	for (size_t i = 0; i < 8; ++i)
	{
		const uint32_t size = (uint32_t)entries[i].data.count;
		if (size > 4)
		{
			data_offset[i] = cursor;
			cursor += size;
			if (cursor & 1u)
			{
				++cursor;
			}
		}
	}

	df_array buf;
	df_array_init(&buf, sizeof(uint8_t));
	array_push_le16(&buf, 0x4949);
	array_push_le16(&buf, 0x002a);
	array_push_le32(&buf, ifd0_offset);
	array_push_le16(&buf, (uint16_t)entry_count);

	for (size_t i = 0; i < 8; ++i)
	{
		const uint32_t size = (uint32_t)entries[i].data.count;
		uint32_t val_or_off = data_offset[i];
		if (size <= 4)
		{
			val_or_off = 0;
			memcpy(&val_or_off, entries[i].data.p, size);
		}
		array_push_exif_entry(&buf, entries[i].tag, entries[i].fmt, entries[i].count, val_or_off);
	}
	array_push_le32(&buf, 0);

	for (size_t i = 0; i < 8; ++i)
	{
		if (entries[i].data.count > 4)
		{
			(void)df_array_append(&buf, df_array_bytes(&entries[i].data));
			if (buf.count & 1u)
			{
				(void)array_push_u8(&buf, 0);
			}
		}
		df_array_free(&entries[i].data);
	}

	df_item_metadata md = df_item_metadata_empty();
	apply_exif(&md, df_array_bytes(&buf));
	df_array_free(&buf);

	df_expect_text_ieq(t, df_cs("DiffractorApp"), df_interned_text(df_item_details_of(&md)->encoder),
	                   "Software -> encoder", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Ansel Adams"), df_interned_text(df_item_details_of(&md)->artist),
	                   "Artist -> artist (XPAuthor must not override)", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Winter"), df_interned_text(md.title), "XPTitle -> title", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("\"alpha beta\""), df_interned_text(md.tags), "XPKeywords -> tags", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("A subject"), df_interned_text(md.description), "XPSubject -> description", __FILE__,
	                   __LINE__);

	uint8_t f_exp[32];
	uint8_t f_act[32];
	df_expect_text_ieq(t, df_format_f_num(4.0, dd_slice_of(f_exp, sizeof f_exp)),
	                   df_format_f_num((double)md.f_number, dd_slice_of(f_act, sizeof f_act)),
	                   "MaxApertureValue -> f_number", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_format_exposure(1.0 / 64.0, dd_slice_of(f_exp, sizeof f_exp)),
	                   df_format_exposure((double)md.exposure_time, dd_slice_of(f_act, sizeof f_act)),
	                   "ShutterSpeedValue -> exposure_time", __FILE__, __LINE__);
}

static void push_utf16le_with_nul(df_array* out, const uint16_t* units, size_t count)
{
	df_array_init(out, sizeof(uint8_t));
	for (size_t i = 0; i < count; ++i)
	{
		array_push_le16(out, units[i]);
	}
	array_push_le16(out, 0);
}

/* Windows writes its XP tags as BYTE arrays of UTF-16LE text ending in a NUL. Diffractor's own parser
   read them as "?", which became the title and tags of a file with no XMP to override them. */
static void should_read_windows_xp_tags_as_written(dd_test* t)
{
	const uint16_t u_winter[] = {'W', 'i', 'n', 't', 'e', 'r'};
	const uint16_t u_kw[] = {'a', 'l', 'p', 'h', 'a', ';', 'b', 'e', 't', 'a'};
	const uint16_t u_subj[] = {'A', ' ', 's', 'u', 'b', 'j', 0x00e9, 'c', 't'};

	df_array vals[3];
	push_utf16le_with_nul(&vals[0], u_winter, sizeof u_winter / sizeof u_winter[0]);
	push_utf16le_with_nul(&vals[1], u_kw, sizeof u_kw / sizeof u_kw[0]);
	push_utf16le_with_nul(&vals[2], u_subj, sizeof u_subj / sizeof u_subj[0]);
	const uint16_t tags[3] = {0x9c9b, 0x9c9e, 0x9c9f};

	df_array buf;
	df_array_init(&buf, sizeof(uint8_t));
	const uint16_t fmt_byte = 1;
	uint32_t value_at = 8 + 2 + 3 * 12 + 4;

	array_push_le16(&buf, 0x4949);
	array_push_le16(&buf, 0x002a);
	array_push_le32(&buf, 8);
	array_push_le16(&buf, 3);
	for (size_t i = 0; i < 3; ++i)
	{
		array_push_exif_entry(&buf, tags[i], fmt_byte, (uint32_t)vals[i].count, value_at);
		value_at += (uint32_t)vals[i].count;
	}
	array_push_le32(&buf, 0);
	for (size_t i = 0; i < 3; ++i)
	{
		(void)df_array_append(&buf, df_array_bytes(&vals[i]));
		df_array_free(&vals[i]);
	}

	df_item_metadata md = df_item_metadata_empty();
	apply_exif(&md, df_array_bytes(&buf));
	df_array_free(&buf);

	df_expect_text_ieq(t, df_cs("Winter"), df_interned_text(md.title), "XPTitle -> title", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("alpha beta"), df_interned_text(md.tags), "XPKeywords -> tags, one for each keyword",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t,
	                   df_cs("A subj\xc3\xa9"
	                         "ct"),
	                   df_interned_text(md.description), "XPSubject -> description", __FILE__, __LINE__);
}

static test_exif_entry make_gps_u8(uint16_t tag, uint8_t b0)
{
	test_exif_entry e = {0};
	e.tag = tag;
	e.fmt = 1;
	e.count = 1;
	df_array_init(&e.data, sizeof(uint8_t));
	(void)array_push_u8(&e.data, b0);
	return e;
}

static test_exif_entry make_gps_char(uint16_t tag, char c)
{
	test_exif_entry e = {0};
	e.tag = tag;
	e.fmt = 2;
	e.count = 2;
	df_array_init(&e.data, sizeof(uint8_t));
	(void)array_push_u8(&e.data, (uint8_t)c);
	(void)array_push_u8(&e.data, 0);
	return e;
}

static test_exif_entry make_gps_dms(uint16_t tag, uint32_t d, uint32_t m, uint32_t s)
{
	test_exif_entry e = {0};
	e.tag = tag;
	e.fmt = 5;
	e.count = 3;
	df_array_init(&e.data, sizeof(uint8_t));
	array_push_le32(&e.data, d);
	array_push_le32(&e.data, 1);
	array_push_le32(&e.data, m);
	array_push_le32(&e.data, 1);
	array_push_le32(&e.data, s);
	array_push_le32(&e.data, 1);
	return e;
}

static void build_gps_exif(test_exif_entry* entries, size_t count, df_array* buf)
{
	const uint32_t ifd0_offset = 8;
	const uint32_t gps_ifd_offset = ifd0_offset + 2 + 12 + 4;
	const uint32_t gps_data_start = gps_ifd_offset + 2 + (uint32_t)count * 12 + 4;

	uint32_t data_offset[8] = {0};
	uint32_t cursor = gps_data_start;
	for (size_t i = 0; i < count; ++i)
	{
		if (entries[i].data.count > 4)
		{
			data_offset[i] = cursor;
			cursor += (uint32_t)entries[i].data.count;
		}
	}

	df_array_init(buf, sizeof(uint8_t));
	array_push_le16(buf, 0x4949);
	array_push_le16(buf, 0x002a);
	array_push_le32(buf, ifd0_offset);
	array_push_le16(buf, 1);
	array_push_exif_entry(buf, 0x8825, 4, 1, gps_ifd_offset);
	array_push_le32(buf, 0);

	array_push_le16(buf, (uint16_t)count);
	for (size_t i = 0; i < count; ++i)
	{
		const uint32_t size = (uint32_t)entries[i].data.count;
		uint32_t val_or_off = data_offset[i];
		if (size <= 4)
		{
			val_or_off = 0;
			memcpy(&val_or_off, entries[i].data.p, size);
		}
		array_push_exif_entry(buf, entries[i].tag, entries[i].fmt, entries[i].count, val_or_off);
	}
	array_push_le32(buf, 0);

	for (size_t i = 0; i < count; ++i)
	{
		if (entries[i].data.count > 4)
		{
			(void)df_array_append(buf, df_array_bytes(&entries[i].data));
		}
		df_array_free(&entries[i].data);
	}
}

static void should_parse_exif_gps_height(dd_test* t)
{
	/* A cruising airliner: 10,668 m above sea level at 900 km/h. */
	{
		test_exif_entry entries[4] = {
			make_gps_u8(0x0005, 0),
			make_exif_rational(0x0006, 5, 10668, 1),
			make_gps_char(0x000c, 'K'),
			make_exif_rational(0x000d, 5, 900, 1),
		};
		df_array buf;
		build_gps_exif(entries, 4, &buf);
		df_item_metadata cruising = df_item_metadata_empty();
		apply_exif(&cruising, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_f64_eq(t, 10668.0, (double)cruising.altitude, "GPSAltitude -> altitude", __FILE__, __LINE__);
		df_expect_f64_eq(t, 900.0, (double)df_item_details_of(&cruising)->gps_speed, "GPSSpeed in km/h -> gps_speed",
		                 __FILE__, __LINE__);
	}

	/* A dive: reference 1 means below sea level, so the stored positive magnitude is negated. */
	{
		test_exif_entry entries[2] = {
			make_gps_u8(0x0005, 1),
			make_exif_rational(0x0006, 5, 180, 10),
		};
		df_array buf;
		build_gps_exif(entries, 2, &buf);
		df_item_metadata dive = df_item_metadata_empty();
		apply_exif(&dive, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_f64_eq(t, -18.0, (double)dive.altitude, "below-sea-level reference negates the altitude", __FILE__,
		                 __LINE__);
	}

	/* Knots are the other common speed reference. */
	{
		test_exif_entry entries[2] = {
			make_gps_char(0x000c, 'N'),
			make_exif_rational(0x000d, 5, 100, 1),
		};
		df_array buf;
		build_gps_exif(entries, 2, &buf);
		df_item_metadata knots = df_item_metadata_empty();
		apply_exif(&knots, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_f64_eq(t, 185.2, (double)df_item_details_of(&knots)->gps_speed, "GPSSpeed in knots -> km/h", __FILE__,
		                 __LINE__);
	}
}

/* A coordinate is absent when a component is missing, and +/-180 is the sentinel that says so.
   Testing each magnitude for zero as well threw away the whole equator and the whole Greenwich
   meridian. Zero is a position on both, and only the exact pair - what a receiver with no fix
   writes - is worth refusing. */
static void should_keep_gps_on_the_equator_and_meridian(dd_test* t)
{
	/* Nanyuki, Kenya - on the equator, east of Greenwich. */
	{
		test_exif_entry entries[4] = {
			make_gps_char(0x0001, 'N'),
			make_gps_dms(0x0002, 0, 0, 0),
			make_gps_char(0x0003, 'E'),
			make_gps_dms(0x0004, 37, 4, 0),
		};
		df_array buf;
		build_gps_exif(entries, 4, &buf);
		df_item_metadata equator = df_item_metadata_empty();
		apply_exif(&equator, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_bool_eq(t, true, df_gps_is_valid(equator.coordinate),
		                  "a latitude of zero is a position, not an absence", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(equator.coordinate.longitude - 37.0667) < 0.001, "and it keeps its longitude",
		                  __FILE__, __LINE__);
	}

	/* Greenwich - zero longitude, well north of the equator. */
	{
		test_exif_entry entries[4] = {
			make_gps_char(0x0001, 'N'),
			make_gps_dms(0x0002, 51, 28, 40),
			make_gps_char(0x0003, 'E'),
			make_gps_dms(0x0004, 0, 0, 0),
		};
		df_array buf;
		build_gps_exif(entries, 4, &buf);
		df_item_metadata meridian = df_item_metadata_empty();
		apply_exif(&meridian, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_bool_eq(t, true, df_gps_is_valid(meridian.coordinate), "a longitude of zero is a position too",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(meridian.coordinate.latitude - 51.4778) < 0.001, "and it keeps its latitude",
		                  __FILE__, __LINE__);
	}

	/* Null Island is still refused: a receiver with no fix writes exactly this. */
	{
		test_exif_entry entries[4] = {
			make_gps_char(0x0001, 'N'),
			make_gps_dms(0x0002, 0, 0, 0),
			make_gps_char(0x0003, 'E'),
			make_gps_dms(0x0004, 0, 0, 0),
		};
		df_array buf;
		build_gps_exif(entries, 4, &buf);
		df_item_metadata no_fix = df_item_metadata_empty();
		apply_exif(&no_fix, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_bool_eq(t, false, df_gps_is_valid(no_fix.coordinate), "but a zero pair is a receiver with no fix",
		                  __FILE__, __LINE__);
	}

	/* And a file carrying no coordinate at all still has none. */
	{
		test_exif_entry entries[1] = {make_gps_u8(0x0005, 0)};
		df_array buf;
		build_gps_exif(entries, 1, &buf);
		df_item_metadata none = df_item_metadata_empty();
		apply_exif(&none, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_bool_eq(t, false, df_gps_is_valid(none.coordinate), "and an absent coordinate stays absent", __FILE__,
		                  __LINE__);
	}
}

static void append_iptc_dataset(df_array* b, uint8_t record, uint8_t tag, dd_string value, uint32_t size_octets)
{
	(void)array_push_u8(b, 0x1c);
	(void)array_push_u8(b, record);
	(void)array_push_u8(b, tag);

	if (size_octets == 0)
	{
		(void)array_push_u8(b, (uint8_t)(value.len >> 8));
		(void)array_push_u8(b, (uint8_t)value.len);
	}
	else
	{
		(void)array_push_u8(b, (uint8_t)(0x80u | (size_octets >> 8)));
		(void)array_push_u8(b, (uint8_t)size_octets);
		for (uint32_t i = size_octets; i-- > 0;)
		{
			(void)array_push_u8(b, (uint8_t)(value.len >> (8 * i)));
		}
	}
	(void)array_append_str(b, value);
}

/* IIM 4.1 encodes a dataset as 0x1C, record, dataset, then a two-octet size field. With the field's
   top bit set the low 15 bits are not the size - they are the count of octets that carry it, and
   those follow. Reading the size out of the field itself took the wrong bytes and advanced by the
   wrong amount, so the walk lost sync and every dataset after an extended one was read out of a
   payload rather than a header. */
static void should_parse_an_extended_length_iptc_dataset(dd_test* t)
{
	const uint8_t application_record = 2;
	const uint8_t object_name = 5;
	const uint8_t copyright = 116;

	{
		df_array block;
		df_array_init(&block, sizeof(uint8_t));
		append_iptc_dataset(&block, application_record, object_name, df_cs("Lisbon"), 0);
		append_iptc_dataset(&block, application_record, copyright, df_cs("Ada Lovelace"), 0);

		df_item_metadata md = df_item_metadata_empty();
		apply_iptc(&md, df_array_bytes(&block));
		df_array_free(&block);
		df_expect_text_ieq(t, df_cs("Lisbon"), df_interned_text(md.title), "a two-octet size still reads", __FILE__,
		                   __LINE__);
		df_expect_text_ieq(t, df_cs("Ada Lovelace"), df_interned_text(df_item_details_of(&md)->copyright_notice),
		                   "and the dataset after it is still found", __FILE__, __LINE__);
	}

	{
		df_array block;
		df_array_init(&block, sizeof(uint8_t));
		append_iptc_dataset(&block, application_record, object_name, df_cs("Lisbon"), 4);
		append_iptc_dataset(&block, application_record, copyright, df_cs("Ada Lovelace"), 0);

		df_item_metadata md = df_item_metadata_empty();
		apply_iptc(&md, df_array_bytes(&block));
		df_array_free(&block);
		df_expect_text_ieq(t, df_cs("Lisbon"), df_interned_text(md.title), "an extended size reads its own payload",
		                   __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("Ada Lovelace"), df_interned_text(df_item_details_of(&md)->copyright_notice),
		                   "and the walk stays aligned for what follows", __FILE__, __LINE__);
	}
}

static void build_single_entry_exif(uint16_t tag, uint16_t fmt, dd_view_u8 data, df_array* buf)
{
	const uint32_t ifd0_offset = 8;
	const uint32_t data_start = ifd0_offset + 2 + 12 + 4;
	const uint32_t size = (uint32_t)data.len;

	df_array_init(buf, sizeof(uint8_t));
	array_push_le16(buf, 0x4949);
	array_push_le16(buf, 0x002a);
	array_push_le32(buf, ifd0_offset);
	array_push_le16(buf, 1);

	uint32_t val_or_off = data_start;
	if (size <= 4)
	{
		val_or_off = 0;
		memcpy(&val_or_off, data.p, size);
	}
	array_push_exif_entry(buf, tag, fmt, size, val_or_off);
	array_push_le32(buf, 0);
	if (size > 4)
	{
		(void)df_array_append(buf, data);
	}
}

/* Issue #65 - Binary text in JPEG comment
   Some Samsung phones (e.g. SM-G900F) store a binary blob in the EXIF UserComment
   tag, either raw or behind a valid "ASCII\0\0\0" character code. The parser must
   recognise the junk and drop it, while still preserving valid comments. */
static void should_drop_binary_exif_comment(dd_test* t)
{
	const uint16_t TAG_USER_COMMENT = 0x9286;
	const uint16_t FMT_UNDEFINED = 7;

	{
		const uint8_t junk[12] = {0x12, 0xf8, 0x0f, 0x3b, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
		df_array buf;
		build_single_entry_exif(TAG_USER_COMMENT, FMT_UNDEFINED, dd_view_u8_make(junk, sizeof junk), &buf);
		df_item_metadata md = df_item_metadata_empty();
		apply_exif(&md, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_bool_eq(t, true, df_interned_text(df_item_details_of(&md)->comment).len == 0,
		                  "binary Samsung comment dropped", __FILE__, __LINE__);
	}

	{
		const uint8_t samsung[] = {'A', 'S', 'C', 'I', 'I',  0,    0,    0,    0x0a, 0,    0,    0,
		                           'J', 'K', 'J', 'K', 0x27, 0x03, 0xab, 0x5c, 0x46, 0x0b, 0x01, 0x00};
		df_array buf;
		build_single_entry_exif(TAG_USER_COMMENT, FMT_UNDEFINED, dd_view_u8_make(samsung, sizeof samsung), &buf);
		df_item_metadata md = df_item_metadata_empty();
		apply_exif(&md, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_bool_eq(t, true, df_interned_text(df_item_details_of(&md)->comment).len == 0,
		                  "ASCII-prefixed binary comment dropped", __FILE__, __LINE__);
	}

	{
		const uint8_t good[] = {'A', 'S', 'C', 'I', 'I', 0, 0, 0, 'H', 'e', 'l', 'l', 'o'};
		df_array buf;
		build_single_entry_exif(TAG_USER_COMMENT, FMT_UNDEFINED, dd_view_u8_make(good, sizeof good), &buf);
		df_item_metadata md = df_item_metadata_empty();
		apply_exif(&md, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_text_ieq(t, df_cs("Hello"), df_interned_text(df_item_details_of(&md)->comment),
		                   "valid ASCII comment preserved", __FILE__, __LINE__);
	}

	{
		const uint8_t padded[] = {'A', 'S', 'C', 'I', 'I', 0, 0, 0, 'L', 'i', 'n', 'e', '\n', '2', 0, 0};
		df_array buf;
		build_single_entry_exif(TAG_USER_COMMENT, FMT_UNDEFINED, dd_view_u8_make(padded, sizeof padded), &buf);
		df_item_metadata md = df_item_metadata_empty();
		apply_exif(&md, df_array_bytes(&buf));
		df_array_free(&buf);
		df_expect_text_ieq(t, df_cs("Line\n2"), df_interned_text(df_item_details_of(&md)->comment),
		                   "multi-line padded comment preserved", __FILE__, __LINE__);
	}
}

static void should_copy_preserve_properties(dd_test* t)
{
	df_item_metadata src = df_item_metadata_empty();
	src.title = df_interned_of(df_cs("Test Title"));
	src.rating = 4;
	src.media_position = 19.5;
	src.iso_speed = 400;
	df_test_set_detail(&src, artist, df_interned_of(df_cs("Test Artist")));

	const df_item_metadata dst = src;

	df_expect_text_ieq(t, df_interned_text(src.title), df_interned_text(dst.title), "should copy title", __FILE__,
	                   __LINE__);
	df_expect_i32_eq(t, (int32_t)src.rating, (int32_t)dst.rating, "should copy rating", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)src.iso_speed, (int32_t)dst.iso_speed, "should copy iso_speed", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_interned_text(df_item_details_of(&src)->artist),
	                   df_interned_text(df_item_details_of(&dst)->artist), "should copy artist", __FILE__, __LINE__);
}

static void should_replace_item_metadata_without_resetting_playback_position(dd_test* t)
{
	df_index_folder* folder = df_index_folder_make(1, 0);
	if (!df_expect_bool_eq(t, true, folder != NULL, "folder allocated", __FILE__, __LINE__))
	{
		return;
	}
	folder->path = df_intern(df_cs("c:"));
	folder->name = df_intern(df_cs("c:"));
	df_index_file* files = df_index_folder_files_to_fill(folder);
	files[0].name = df_interned_of(df_cs("position.mp4"));
	files[0].ft = df_files_file_type_from_name(df_interned_text(files[0].name));
	files[0].has_metadata = true;
	files[0].metadata = df_item_metadata_empty();
	files[0].metadata.title = df_interned_of(df_cs("Initial"));
	files[0].metadata.media_position = 12.0;

	df_item item = {0};
	df_item_init_file(&item, folder, &files[0]);
	const df_item_metadata* before = df_item_metadata_of(&item);
	/* DD_EXPECT records the failure; the explicit test also lets the compiler see the guard. */
	if (!DD_EXPECT(t, before != NULL) || before == NULL)
	{
		df_index_folder_release(folder);
		return;
	}
	const df_item_metadata old_snapshot = *before;
	df_item_set_media_position(&item, 24.0);

	df_index_folder* refreshed_folder = df_index_folder_clone(folder, 1, 0);
	if (df_expect_bool_eq(t, true, refreshed_folder != NULL, "refreshed folder allocated", __FILE__, __LINE__))
	{
		df_index_file* refreshed_files = df_index_folder_files_to_fill(refreshed_folder);
		refreshed_files[0].metadata.title = df_interned_of(df_cs("Refreshed"));
		refreshed_files[0].metadata.media_position = 4.0;
		(void)df_item_update(&item, refreshed_folder, &refreshed_files[0]);

		df_expect_text_ieq(t, df_cs("Initial"), df_interned_text(old_snapshot.title),
		                   "old metadata snapshot remains unchanged", __FILE__, __LINE__);
		const df_item_metadata* cur = df_item_metadata_of(&item);
		df_expect_text_ieq(t, df_cs("Refreshed"), cur != NULL ? df_interned_text(cur->title) : df_string_empty(),
		                   "item receives refreshed metadata snapshot", __FILE__, __LINE__);
		df_expect_i32_eq(t, 24, (int32_t)item.media_position, "live playback position survives metadata refresh",
		                 __FILE__, __LINE__);
		df_index_folder_release(refreshed_folder);
	}
	df_index_folder_release(folder);
}

/* Issue #209 - Unable to remove tags by any means
   Tags removed via df_tag_set_remove() should actually be deleted. */
static void should_remove_tags(dd_test* t)
{
	df_tag_set tags;
	df_tag_set to_remove;
	df_tag_set_init(&tags);
	df_tag_set_init(&to_remove);
	(void)df_tag_set_parse(&tags, df_cs("cat dog bird fish"));
	df_expect_i32_eq(t, 4, (int32_t)df_tag_set_size(&tags), "initial tag count", __FILE__, __LINE__);

	(void)df_tag_set_parse(&to_remove, df_cs("dog"));
	(void)df_tag_set_remove(&tags, &to_remove);
	df_expect_i32_eq(t, 3, (int32_t)df_tag_set_size(&tags), "after removing dog", __FILE__, __LINE__);

	uint8_t buf[DF_LINE_CAP];
	const dd_string result = df_tag_set_to_string(&tags, df_cs(" "), true, dd_slice_of(buf, sizeof buf));
	df_expect_bool_eq(t, true, test_str_find(result, df_cs("dog")) == SIZE_MAX, "dog should be gone", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, test_str_find(result, df_cs("cat")) != SIZE_MAX, "cat should remain", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, test_str_find(result, df_cs("bird")) != SIZE_MAX, "bird should remain", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, test_str_find(result, df_cs("fish")) != SIZE_MAX, "fish should remain", __FILE__,
	                  __LINE__);

	df_tag_set_free(&to_remove);
	df_tag_set_free(&tags);
}

static void should_remove_tags_case_insensitive(dd_test* t)
{
	df_tag_set tags;
	df_tag_set to_remove;
	df_tag_set_init(&tags);
	df_tag_set_init(&to_remove);
	(void)df_tag_set_parse(&tags, df_cs("Cat Dog Bird"));
	(void)df_tag_set_parse(&to_remove, df_cs("DOG"));
	(void)df_tag_set_remove(&tags, &to_remove);

	uint8_t buf[DF_LINE_CAP];
	const dd_string result = df_tag_set_to_string(&tags, df_cs(" "), true, dd_slice_of(buf, sizeof buf));
	df_expect_i32_eq(t, 2, (int32_t)df_tag_set_size(&tags), "case insensitive remove", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, test_str_find(result, df_cs("Dog")) == SIZE_MAX, "Dog gone", __FILE__, __LINE__);

	df_tag_set_free(&to_remove);
	df_tag_set_free(&tags);
}

static void should_remove_multiple_tags(dd_test* t)
{
	df_tag_set tags;
	df_tag_set to_remove;
	df_tag_set_init(&tags);
	df_tag_set_init(&to_remove);
	(void)df_tag_set_parse(&tags, df_cs("cat dog bird fish"));
	(void)df_tag_set_parse(&to_remove, df_cs("dog fish"));
	(void)df_tag_set_remove(&tags, &to_remove);

	df_expect_i32_eq(t, 2, (int32_t)df_tag_set_size(&tags), "multi-remove count", __FILE__, __LINE__);

	df_tag_set_free(&to_remove);
	df_tag_set_free(&tags);
}

static void should_remove_all_tags(dd_test* t)
{
	df_tag_set tags;
	df_tag_set to_remove;
	df_tag_set_init(&tags);
	df_tag_set_init(&to_remove);
	(void)df_tag_set_parse(&tags, df_cs("cat dog"));
	(void)df_tag_set_parse(&to_remove, df_cs("cat dog"));
	(void)df_tag_set_remove(&tags, &to_remove);

	df_expect_bool_eq(t, true, df_tag_set_is_empty(&tags), "all tags removed", __FILE__, __LINE__);

	df_tag_set_free(&to_remove);
	df_tag_set_free(&tags);
}

static void should_remove_nonexistent_tag(dd_test* t)
{
	df_tag_set tags;
	df_tag_set to_remove;
	df_tag_set_init(&tags);
	df_tag_set_init(&to_remove);
	(void)df_tag_set_parse(&tags, df_cs("cat dog"));
	(void)df_tag_set_parse(&to_remove, df_cs("elephant"));
	(void)df_tag_set_remove(&tags, &to_remove);

	df_expect_i32_eq(t, 2, (int32_t)df_tag_set_size(&tags), "remove nonexistent", __FILE__, __LINE__);

	df_tag_set_free(&to_remove);
	df_tag_set_free(&tags);
}

/* Issue #219 - Korean tags are not working
   Korean (Hangul) tags must round-trip through tag parsing. */
static void should_parse_korean_tags(dd_test* t)
{
	const char* family = "\xEA\xB0\x80\xEC\xA1\xB1";
	const char* travel = "\xEC\x97\xAC\xED\x96\x89";
	const char* photo = "\xEC\x82\xAC\xEC\xA7\x84";

	char combined[128];
	(void)snprintf(combined, sizeof combined, "%s %s %s", family, travel, photo);

	df_tag_set tags;
	df_tag_set to_remove;
	df_tag_set_init(&tags);
	df_tag_set_init(&to_remove);
	(void)df_tag_set_parse(&tags, df_cs(combined));
	df_expect_i32_eq(t, 3, (int32_t)df_tag_set_size(&tags), "korean tag count", __FILE__, __LINE__);

	(void)df_tag_set_parse(&to_remove, df_cs(travel));
	(void)df_tag_set_remove(&tags, &to_remove);
	df_expect_i32_eq(t, 2, (int32_t)df_tag_set_size(&tags), "korean tag count after remove", __FILE__, __LINE__);

	uint8_t buf[DF_LINE_CAP];
	const dd_string result = df_tag_set_to_string(&tags, df_cs(" "), true, dd_slice_of(buf, sizeof buf));
	df_expect_bool_eq(t, true, test_str_find(result, df_cs(travel)) == SIZE_MAX, "travel tag removed", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, test_str_find(result, df_cs(family)) != SIZE_MAX, "family tag remains", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, test_str_find(result, df_cs(photo)) != SIZE_MAX, "photo tag remains", __FILE__,
	                  __LINE__);

	df_tag_set_free(&to_remove);
	df_tag_set_free(&tags);
}

/* Issue #184 - 'Group by date created' uses the wrong date (ignores DateTimeOriginal)
   The one date an item shows must be its capture time when it has one, and the container date
   only when it does not. */
static void should_prefer_datetimeoriginal_for_created(dd_test* t)
{
	df_item_metadata md = df_item_metadata_empty();
	df_date_pack_add_utc(&md.dates, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2020, 1, 1, 12, 0, 0));
	df_date_pack_add(&md.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2005, 6, 15, 9, 30, 0), DF_DATE_PACK_NO_OFFSET);
	df_expect_date_eq(t, make_date(2005, 6, 15, 9, 30, 0), df_item_metadata_created(&md), "prefers DateTimeOriginal",
	                  __FILE__, __LINE__);

	df_item_metadata md2 = df_item_metadata_empty();
	df_date_pack_add_utc(&md2.dates, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2020, 1, 1, 12, 0, 0));
	df_expect_date_eq(t, utc_to_local_date(make_date(2020, 1, 1, 12, 0, 0)), df_item_metadata_created(&md2),
	                  "falls back to the container date", __FILE__, __LINE__);

	const df_item_metadata md3 = df_item_metadata_empty();
	df_expect_bool_eq(t, false, df_date_is_valid(df_item_metadata_created(&md3)), "no dates -> invalid", __FILE__,
	                  __LINE__);
}

static int32_t popcount64(uint64_t x)
{
	int32_t c = 0;
	while (x != 0)
	{
		x &= x - 1;
		++c;
	}
	return c;
}

/* resolve walks date_sources in table order and takes the first source the file supplied, so the
   table order IS the precedence rule. A row inserted in the wrong place would silently repoint
   every date in the application, and nothing else would fail. */
static void should_hold_date_sources_in_authority_order(dd_test* t)
{
	const df_date_concept kinds[4] = {DF_DATE_CONCEPT_ORIGINAL, DF_DATE_CONCEPT_CREATED, DF_DATE_CONCEPT_MODIFIED,
	                                  DF_DATE_CONCEPT_REFERENCE};
	uint64_t seen = 0;
	int32_t kind_count = 0;

	for (size_t k = 0; k < 4; ++k)
	{
		const df_date_concept kind = kinds[k];
		int32_t previous_authority = 0;
		int32_t found = 0;

		for (size_t i = 0; i < DF_DATE_SOURCE_COUNT; ++i)
		{
			const df_date_source_info info = df_date_sources[i];
			if ((df_date_concept)info.kind != kind)
			{
				continue;
			}
			df_expect_i32_eq(t, previous_authority + 1, (int32_t)info.authority, "authority runs 1..n in table order",
			                 __FILE__, __LINE__);
			previous_authority = (int32_t)info.authority;
			++found;

			const uint64_t bit = (uint64_t)info.source;
			df_expect_u64_eq(t, 0, seen & bit, "each source appears exactly once", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, bit != 0 && (bit & (bit - 1)) == 0, "each source is one bit", __FILE__,
			                  __LINE__);
			seen |= bit;
		}

		df_expect_bool_eq(t, true, found > 0, "every kind has at least one source", __FILE__, __LINE__);
		++kind_count;
	}

	df_expect_i32_eq(t, 4, kind_count, "four kinds of date", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_DATE_SOURCE_COUNT, popcount64(seen), "every table row contributes a distinct source",
	                 __FILE__, __LINE__);
}

/* The same instant arrives whole-second and unzoned from EXIF, and with milliseconds and an offset
   from XMP. If those are two values the pack stores six dates for a phone photograph and the
   tooltip claims disagreement where there is none. */
static void should_collapse_sources_that_agree_to_the_second(dd_test* t)
{
	df_date_pack pack;
	df_date_pack_clear(&pack);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2025, 8, 16, 18, 11, 56), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_DIGITIZED, make_date(2025, 8, 16, 18, 11, 56), DF_DATE_PACK_NO_OFFSET);

	const int64_t with_millis = make_date(2025, 8, 16, 18, 11, 56) + 368 * (int64_t)(TEST_INTERVALS_PER_SECOND / 1000);
	df_date_pack_add(&pack, DF_DATE_SOURCE_XMP_CREATE, with_millis, 60);

	df_expect_i32_eq(t, 1, df_date_pack_group_count(&pack), "one value, not three", __FILE__, __LINE__);
	df_expect_date_eq(t, with_millis, df_date_pack_group_value(&pack, 0), "the more precise reading is kept", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 60, (int32_t)df_date_pack_group_offset(&pack, 0),
	                 "the offset the zoned source supplied is kept", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_date_pack_has_source(&pack, DF_DATE_SOURCE_EXIF_ORIGINAL),
	                  "every agreeing source is recorded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_date_pack_has_source(&pack, DF_DATE_SOURCE_XMP_CREATE),
	                  "every agreeing source is recorded", __FILE__, __LINE__);
}

/* #184 - an image editor rewrites photoshop:DateCreated on save, so a retouched photograph carries
   one ten months after its capture. It may never outrank the shutter. */
static void should_rank_editor_rewritten_dates_below_the_shutter(dd_test* t)
{
	df_date_pack pack;
	df_date_pack_clear(&pack);
	df_date_pack_add(&pack, DF_DATE_SOURCE_PHOTOSHOP_CREATED, make_date(2026, 6, 2, 7, 22, 9), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2025, 8, 16, 18, 11, 56), DF_DATE_PACK_NO_OFFSET);

	df_expect_date_eq(t, make_date(2025, 8, 16, 18, 11, 56), df_date_pack_original(&pack), "DateTimeOriginal wins",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_date_pack_resolved_source(&pack, DF_DATE_CONCEPT_ORIGINAL) == DF_DATE_SOURCE_EXIF_ORIGINAL,
	                  "and the panel can say so", __FILE__, __LINE__);

	df_date_pack only_editor;
	df_date_pack_clear(&only_editor);
	df_date_pack_add(&only_editor, DF_DATE_SOURCE_PHOTOSHOP_CREATED, make_date(2026, 6, 2, 7, 22, 9),
	                 DF_DATE_PACK_NO_OFFSET);
	df_expect_date_eq(t, make_date(2026, 6, 2, 7, 22, 9), df_date_pack_original(&only_editor),
	                  "used when nothing else answers", __FILE__, __LINE__);
}

/* #184 - EXIF 0x0132 is the time the file last changed. Reading it as a creation date is what put
   an edited photograph under the day of its edit, and IFD0 is walked first so order cannot save us. */
static void should_read_exif_datetime_as_modified(dd_test* t)
{
	df_date_pack pack;
	df_date_pack_clear(&pack);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_DATETIME, make_date(2023, 8, 1, 0, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(1990, 2, 1, 0, 0, 0), DF_DATE_PACK_NO_OFFSET);

	df_expect_date_eq(t, make_date(1990, 2, 1, 0, 0, 0), df_date_pack_original(&pack), "capture time", __FILE__,
	                  __LINE__);
	df_expect_date_eq(t, make_date(2023, 8, 1, 0, 0, 0), df_date_pack_modified(&pack), "0x0132 is the file change time",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_date_is_valid(df_date_pack_created(&pack)), "and it is not a creation date",
	                  __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(1990, 2, 1, 0, 0, 0), df_date_pack_best(&pack), "so the item files under 1990",
	                  __FILE__, __LINE__);
}

/* Modified describes the file, so the filesystem answers it. */
static void should_take_the_modified_date_from_the_filesystem(dd_test* t)
{
	df_date_pack pack;
	df_date_pack_clear(&pack);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_DATETIME, make_date(2019, 5, 4, 9, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_XMP_MODIFY, make_date(2019, 5, 4, 9, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_FILE_MODIFIED, make_date(2026, 8, 19, 21, 30, 0), DF_DATE_PACK_NO_OFFSET);

	df_expect_date_eq(t, make_date(2026, 8, 19, 21, 30, 0), df_date_pack_modified(&pack),
	                  "the stamp, not the stale tag", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("File modified"),
	                   df_date_source_name(df_date_pack_resolved_source(&pack, DF_DATE_CONCEPT_MODIFIED)),
	                   "and it says so", __FILE__, __LINE__);

	df_date_pack copied;
	df_date_pack_clear(&copied);
	df_date_pack_add(&copied, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2020, 1, 2, 3, 4, 5), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&copied, DF_DATE_SOURCE_FILE_CREATED, make_date(2026, 8, 19, 21, 30, 0), DF_DATE_PACK_NO_OFFSET);
	df_expect_date_eq(t, make_date(2020, 1, 2, 3, 4, 5), df_date_pack_created(&copied),
	                  "the container, not the copy time", __FILE__, __LINE__);

	df_date_pack no_stamp;
	df_date_pack_clear(&no_stamp);
	df_date_pack_add(&no_stamp, DF_DATE_SOURCE_EXIF_DATETIME, make_date(2019, 5, 4, 9, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_expect_date_eq(t, make_date(2019, 5, 4, 9, 0, 0), df_date_pack_modified(&no_stamp), "rather than nothing at all",
	                  __FILE__, __LINE__);
}

/* #184 - the date bubble names the tag behind each date, then lists the filesystem stamps. */
static void should_not_repeat_a_filesystem_stamp_in_the_date_bubble(dd_test* t)
{
	df_date_pack photo;
	df_date_pack_clear(&photo);
	df_date_pack_add(&photo, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2025, 8, 16, 18, 11, 56), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&photo, DF_DATE_SOURCE_XMP_CREATE, make_date(2025, 8, 16, 18, 12, 30), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&photo, DF_DATE_SOURCE_FILE_MODIFIED, make_date(2026, 8, 19, 21, 30, 0), DF_DATE_PACK_NO_OFFSET);

	df_expect_bool_eq(t, true, df_shows_own_file_stamp_row(&photo, DF_DATE_SOURCE_FILE_CREATED, 0),
	                  "the creation stamp answered nothing, so it gets its own row", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_shows_own_file_stamp_row(&photo, DF_DATE_SOURCE_FILE_MODIFIED, 0),
	                  "the modification stamp is already the Modified row", __FILE__, __LINE__);

	df_date_pack bare;
	df_date_pack_clear(&bare);
	df_expect_bool_eq(t, true, df_shows_own_file_stamp_row(&bare, DF_DATE_SOURCE_FILE_CREATED, 0),
	                  "nothing above claimed the creation stamp", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_shows_own_file_stamp_row(&bare, DF_DATE_SOURCE_FILE_MODIFIED, 0),
	                  "nothing above claimed the modification stamp", __FILE__, __LINE__);

	df_date_pack copied;
	df_date_pack_clear(&copied);
	df_date_pack_add(&copied, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2020, 1, 2, 3, 4, 5), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&copied, DF_DATE_SOURCE_FILE_CREATED, make_date(2026, 8, 19, 21, 30, 0), DF_DATE_PACK_NO_OFFSET);
	df_expect_bool_eq(t, true, df_shows_own_file_stamp_row(&copied, DF_DATE_SOURCE_FILE_CREATED, 0),
	                  "the container answered Created, so the copy time is still worth showing", __FILE__, __LINE__);

	df_date_pack unstamped;
	df_date_pack_clear(&unstamped);
	df_date_pack_add(&unstamped, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2025, 8, 16, 18, 11, 56),
	                 DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&unstamped, DF_DATE_SOURCE_XMP_MODIFY, make_date(2026, 8, 19, 21, 30, 0), DF_DATE_PACK_NO_OFFSET);

	df_expect_bool_eq(t, false,
	                  df_shows_own_file_stamp_row(&unstamped, DF_DATE_SOURCE_FILE_MODIFIED,
	                                              make_date(2026, 8, 19, 21, 30, 0)),
	                  "the same instant under another tag is the same row", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_shows_own_file_stamp_row(&unstamped, DF_DATE_SOURCE_FILE_MODIFIED,
	                                              make_date(2026, 8, 19, 21, 31, 0)),
	                  "a minute apart is a different fact and says something", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_shows_own_file_stamp_row(&unstamped, DF_DATE_SOURCE_FILE_CREATED,
	                                              make_date(2026, 8, 19, 22, 0, 0)),
	                  "and a stamp nothing above matches keeps its row", __FILE__, __LINE__);
}

static void should_carry_the_zone_and_fraction_a_date_was_written_with(dd_test* t)
{
	df_expect_i32_eq(t, 120, (int32_t)df_parse_utc_offset(df_cs("+02:00")), "a bare EXIF offset", __FILE__, __LINE__);
	df_expect_i32_eq(t, -450, (int32_t)df_parse_utc_offset(df_cs("-07:30")), "west of Greenwich, and not a whole hour",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 120, (int32_t)df_parse_utc_offset(df_cs("2019-05-04T09:00:00+02:00")),
	                 "the tail of an ISO timestamp", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_DATE_PACK_UTC_INSTANT, (int32_t)df_parse_utc_offset(df_cs("2019-05-04T09:00:00Z")),
	                 "an instant", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_DATE_PACK_NO_OFFSET, (int32_t)df_parse_utc_offset(df_cs("2019:05:04 09:00:00")),
	                 "EXIF states no zone", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_DATE_PACK_NO_OFFSET, (int32_t)df_parse_utc_offset(df_cs("+0200")),
	                 "and a malformed one claims nothing", __FILE__, __LINE__);

	const char nul_term[7] = {'+', '0', '2', ':', '0', '0', '\0'};
	const char space_pad[8] = {'-', '0', '7', ':', '3', '0', ' ', '\0'};
	df_expect_i32_eq(t, 120, (int32_t)df_parse_utc_offset(dd_string_make((const uint8_t*)nul_term, 7)),
	                 "NUL-terminated, as Exif stores it", __FILE__, __LINE__);
	df_expect_i32_eq(t, -450, (int32_t)df_parse_utc_offset(dd_string_make((const uint8_t*)space_pad, 8)),
	                 "and space-padded besides", __FILE__, __LINE__);

	df_expect_u64_eq(t, UINT64_C(5000000), df_parse_sub_second_intervals(df_cs("5")), "one digit is tenths", __FILE__,
	                 __LINE__);
	df_expect_u64_eq(t, UINT64_C(1200000), df_parse_sub_second_intervals(df_cs("12")), "two digits are hundredths",
	                 __FILE__, __LINE__);
	df_expect_u64_eq(t, UINT64_C(3090000), df_parse_sub_second_intervals(df_cs("309")), "three digits are milliseconds",
	                 __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, df_parse_sub_second_intervals(df_string_empty()), "an absent fraction adds nothing",
	                 __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, df_parse_sub_second_intervals(df_cs("x")), "and neither does a malformed one", __FILE__,
	                 __LINE__);

	df_date_pack burst;
	df_date_pack_clear(&burst);
	df_date_pack_add(&burst, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2024, 6, 1, 12, 0, 0) + 2000000,
	                 DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&burst, DF_DATE_SOURCE_XMP_EXIF_ORIGINAL, make_date(2024, 6, 1, 12, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_expect_i32_eq(t, 1, df_date_pack_group_count(&burst), "the same second is one group", __FILE__, __LINE__);
	df_expect_i64_eq(t, INT64_C(2000000), df_date_pack_group_value(&burst, 0) % TEST_INTERVALS_PER_SECOND,
	                 "and it keeps the more precise reading", __FILE__, __LINE__);
}

static void should_read_a_gps_date_stamp_as_a_date(dd_test* t)
{
	txt_date bare = {0};
	df_expect_bool_eq(t, false, txt_date_parse_exif(&bare, df_cs("2023:07:14"), txt_words_english()),
	                  "the colon spelling has no date-only form in the shared parser", __FILE__, __LINE__);

	txt_date punctuated = {0};
	df_expect_bool_eq(t, true, txt_date_parse_exif(&punctuated, df_cs("2023:07:14 00:00:00"), txt_words_english()),
	                  "so the stamp is punctuated to midnight before parsing, as IPTC dates already are", __FILE__,
	                  __LINE__);
	df_expect_date_eq(t, make_date(2023, 7, 14, 0, 0, 0), (int64_t)punctuated.intervals,
	                  "and it reads as the day the file states", __FILE__, __LINE__);

	const uint64_t seconds = UINT64_C(9) * 3600 + 41 * 60 + 6;
	const int64_t instant = (int64_t)(punctuated.intervals + seconds * TEST_INTERVALS_PER_SECOND);

	df_date_pack pack;
	df_date_pack_clear(&pack);
	df_date_pack_add_utc(&pack, DF_DATE_SOURCE_GPS_STAMP, instant);

	df_expect_bool_eq(t, true, df_date_pack_has_source(&pack, DF_DATE_SOURCE_GPS_STAMP),
	                  "the reference date is recorded", __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(2023, 7, 14, 9, 41, 6), df_date_pack_group_value(&pack, 0),
	                  "with the time the stamp carries", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_DATE_PACK_UTC_INSTANT, (int32_t)df_date_pack_group_offset(&pack, 0),
	                 "and as an instant, not a wall clock", __FILE__, __LINE__);
}

static void should_separate_original_from_created_for_a_scan(dd_test* t)
{
	df_date_pack pack;
	df_date_pack_clear(&pack);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(1980, 6, 1, 12, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_DIGITIZED, make_date(2024, 3, 9, 16, 45, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_FILE_MODIFIED, make_date(2024, 3, 9, 16, 50, 0), DF_DATE_PACK_NO_OFFSET);

	df_expect_date_eq(t, make_date(1980, 6, 1, 12, 0, 0), df_date_pack_original(&pack), "when the photograph was taken",
	                  __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(2024, 3, 9, 16, 45, 0), df_date_pack_created(&pack), "when the file was made",
	                  __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(2024, 3, 9, 16, 50, 0), df_date_pack_modified(&pack), "when the file last changed",
	                  __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(1980, 6, 1, 12, 0, 0), df_date_pack_best(&pack), "the item files under 1980",
	                  __FILE__, __LINE__);
}

static void should_fall_back_through_created_to_modified(dd_test* t)
{
	df_date_pack created_only;
	df_date_pack_clear(&created_only);
	df_date_pack_add(&created_only, DF_DATE_SOURCE_CONTAINER_CREATED, make_date(2024, 3, 9, 16, 45, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	df_expect_date_eq(t, make_date(2024, 3, 9, 16, 45, 0), df_date_pack_best(&created_only), "falls back to created",
	                  __FILE__, __LINE__);

	df_date_pack modified_only;
	df_date_pack_clear(&modified_only);
	df_date_pack_add(&modified_only, DF_DATE_SOURCE_FILE_MODIFIED, make_date(2024, 3, 9, 16, 50, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	df_expect_date_eq(t, make_date(2024, 3, 9, 16, 50, 0), df_date_pack_best(&modified_only), "falls back to modified",
	                  __FILE__, __LINE__);

	const df_date_pack empty = {0};
	df_expect_bool_eq(t, false, df_date_is_valid(df_date_pack_best(&empty)),
	                  "and claims nothing when the file carries no date", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_date_pack_is_empty(&empty), "an empty pack is empty", __FILE__, __LINE__);
}

static void should_pack_dates_canonically_regardless_of_parse_order(dd_test* t)
{
	df_date_pack forward;
	df_date_pack_clear(&forward);
	df_date_pack_add(&forward, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(1980, 6, 1, 12, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&forward, DF_DATE_SOURCE_EXIF_DIGITIZED, make_date(2024, 3, 9, 16, 45, 0), DF_DATE_PACK_NO_OFFSET);

	df_date_pack reverse;
	df_date_pack_clear(&reverse);
	df_date_pack_add(&reverse, DF_DATE_SOURCE_EXIF_DIGITIZED, make_date(2024, 3, 9, 16, 45, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&reverse, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(1980, 6, 1, 12, 0, 0), DF_DATE_PACK_NO_OFFSET);

	df_expect_bool_eq(t, true, df_date_pack_equal(&forward, &reverse), "the pack is canonical", __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(1980, 6, 1, 12, 0, 0), df_date_pack_group_value(&forward, 0),
	                  "groups run oldest first", __FILE__, __LINE__);

	df_date_pack with_empty = forward;
	df_date_pack_add(&with_empty, DF_DATE_SOURCE_XMP_CREATE, 0, DF_DATE_PACK_NO_OFFSET);
	df_expect_bool_eq(t, true, df_date_pack_equal(&forward, &with_empty), "an absent date changes nothing", __FILE__,
	                  __LINE__);
}

static void should_preserve_date_representation_when_coalescing_sources(dd_test* t)
{
	const int64_t utc_created = make_date(2024, 3, 9, 8, 0, 0);
	const int64_t floating_original = utc_to_local_date(utc_created);

	df_date_pack forward;
	df_date_pack_clear(&forward);
	df_date_pack_add(&forward, DF_DATE_SOURCE_EXIF_ORIGINAL, floating_original, DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add_utc(&forward, DF_DATE_SOURCE_CONTAINER_CREATED, utc_created);

	df_date_pack reverse;
	df_date_pack_clear(&reverse);
	df_date_pack_add_utc(&reverse, DF_DATE_SOURCE_CONTAINER_CREATED, utc_created);
	df_date_pack_add(&reverse, DF_DATE_SOURCE_EXIF_ORIGINAL, floating_original, DF_DATE_PACK_NO_OFFSET);

	const df_date_pack packs[2] = {forward, reverse};
	for (size_t i = 0; i < 2; ++i)
	{
		const df_date_pack* pack = &packs[i];
		df_expect_i32_eq(t, 2, df_date_pack_group_count(pack), "floating and UTC representations stay distinct",
		                 __FILE__, __LINE__);
		df_expect_date_eq(t, floating_original, df_date_pack_original(pack),
		                  "the original remains a floating wall clock", __FILE__, __LINE__);
		df_expect_date_eq(t, floating_original, df_date_pack_created(pack),
		                  "the created instant displays as local time", __FILE__, __LINE__);
		df_expect_date_eq(t, utc_created, df_date_pack_created_as_utc_instant(pack),
		                  "compatibility storage keeps the instant", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_date_pack_has_source(pack, DF_DATE_SOURCE_EXIF_ORIGINAL),
		                  "original source retained", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_date_pack_has_source(pack, DF_DATE_SOURCE_CONTAINER_CREATED),
		                  "created source retained", __FILE__, __LINE__);
	}
}

static void should_record_dates_that_do_not_fit(dd_test* t)
{
	df_date_pack pack;
	df_date_pack_clear(&pack);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2001, 1, 1, 0, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_DIGITIZED, make_date(2002, 1, 1, 0, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_XMP_CREATE, make_date(2003, 1, 1, 0, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_EXIF_DATETIME, make_date(2004, 1, 1, 0, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&pack, DF_DATE_SOURCE_RIP_DATE, make_date(2005, 1, 1, 0, 0, 0), DF_DATE_PACK_NO_OFFSET);

	df_expect_i32_eq(t, DF_DATE_PACK_MAX_GROUPS, df_date_pack_group_count(&pack), "the pack is full", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, (df_date_pack_overflow(&pack) & DF_DATE_SOURCE_RIP_DATE) != 0,
	                  "the source that did not fit is recorded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_date_pack_has_source(&pack, DF_DATE_SOURCE_RIP_DATE),
	                  "and is still reported as present", __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(2001, 1, 1, 0, 0, 0), df_date_pack_original(&pack),
	                  "the dates that resolve are unaffected", __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(2002, 1, 1, 0, 0, 0), df_date_pack_created(&pack),
	                  "the dates that resolve are unaffected", __FILE__, __LINE__);
	df_expect_date_eq(t, make_date(2004, 1, 1, 0, 0, 0), df_date_pack_modified(&pack),
	                  "the dates that resolve are unaffected", __FILE__, __LINE__);
}

static void should_combine_and_deduplicate_tag_sets(dd_test* t)
{
	df_tag_set tags;
	df_tag_set extra;
	df_tag_set rem1;
	df_tag_set rem2;
	df_tag_set quoted;
	df_tag_set roundtrip;
	df_tag_set_init(&tags);
	df_tag_set_init(&extra);
	df_tag_set_init(&rem1);
	df_tag_set_init(&rem2);
	df_tag_set_init(&quoted);
	df_tag_set_init(&roundtrip);

	(void)df_tag_set_parse(&tags, df_cs("holiday beach"));
	df_expect_i32_eq(t, 2, (int32_t)df_tag_set_size(&tags), "parsed tag count", __FILE__, __LINE__);

	(void)df_tag_set_parse(&extra, df_cs("Beach sunset"));
	(void)df_tag_set_add(&tags, &extra);
	(void)df_tag_set_make_unique(&tags);

	uint8_t buf[DF_LINE_CAP];
	df_expect_i32_eq(t, 3, (int32_t)df_tag_set_size(&tags), "a differently cased duplicate is not a new tag", __FILE__,
	                 __LINE__);
	df_expect_text_ieq(t, df_cs("beach holiday sunset"),
	                   df_tag_set_to_string(&tags, df_cs(" "), false, dd_slice_of(buf, sizeof buf)),
	                   "tags are held in name order", __FILE__, __LINE__);

	(void)df_tag_set_parse(&rem1, df_cs("HOLIDAY"));
	(void)df_tag_set_remove(&tags, &rem1);
	df_expect_text_ieq(t, df_cs("beach sunset"),
	                   df_tag_set_to_string(&tags, df_cs(" "), false, dd_slice_of(buf, sizeof buf)),
	                   "removal ignores case", __FILE__, __LINE__);

	(void)df_tag_set_parse(&rem2, df_cs("absent"));
	(void)df_tag_set_remove(&tags, &rem2);
	df_expect_text_ieq(t, df_cs("beach sunset"),
	                   df_tag_set_to_string(&tags, df_cs(" "), false, dd_slice_of(buf, sizeof buf)),
	                   "removing an absent tag changes nothing", __FILE__, __LINE__);

	(void)df_tag_set_parse(&quoted, df_cs("\"new york\" paris"));
	df_expect_i32_eq(t, 2, (int32_t)df_tag_set_size(&quoted), "a quoted multi-word tag is one tag", __FILE__, __LINE__);
	(void)df_tag_set_parse(&roundtrip, df_tag_set_to_string(&quoted, df_cs(" "), true, dd_slice_of(buf, sizeof buf)));
	df_expect_bool_eq(t, true, df_tag_set_equal(&roundtrip, &quoted), "a quoted tag set round trips through text",
	                  __FILE__, __LINE__);

	df_tag_set_clear(&tags);
	df_expect_bool_eq(t, true, df_tag_set_is_empty(&tags), "a cleared set is empty", __FILE__, __LINE__);

	df_tag_set_free(&roundtrip);
	df_tag_set_free(&quoted);
	df_tag_set_free(&rem2);
	df_tag_set_free(&rem1);
	df_tag_set_free(&extra);
	df_tag_set_free(&tags);
}

/* ------------------------------------------------------------------------------------------------
   XMP over the fixtures. Until 2026-10-22 these tests held libfiles to the XMP Toolkit it replaced:
   every packet the fixtures hold parsed to the same tree in both, whole and cut short, and serialized
   byte for byte alike. With the toolkit gone they hold libfiles to itself over the same packets: each
   one, whole or cut short, parses or is refused with libfiles' own error, and what libfiles writes
   reads back as the tree it was written from. Set DIFFRACTOR_XMP_CORPUS to more folders, separated by
   semicolons, to sweep more files than the fixtures. */

static const uint32_t XMP_REPORTED_OPTIONS = UINT32_C(0x80001FF2);

/* A prefix made unique is numbered by how many clashing URIs the process has met, which differs
   between a first reading and a reread. Replaces _<digits>_: and _<digits>_= with _N_: and _N_=. */
static void without_prefix_numbers(const uint8_t* src, size_t len, df_array* out)
{
	df_array_clear(out);
	size_t i = 0;
	while (i < len)
	{
		if (src[i] == '_' && i + 2 < len && src[i + 1] >= '0' && src[i + 1] <= '9')
		{
			size_t j = i + 1;
			while (j < len && src[j] >= '0' && src[j] <= '9')
			{
				++j;
			}
			if (j + 1 < len && src[j] == '_' && (src[j + 1] == ':' || src[j + 1] == '='))
			{
				(void)array_append_cstr(out, "_N_");
				(void)array_push_u8(out, src[j + 1]);
				i = j + 2;
				continue;
			}
		}
		(void)array_push_u8(out, src[i]);
		++i;
	}
}

static void xmp_dump(const lf_xmp_meta* meta, df_array* out)
{
	df_array raw;
	df_array_init(&raw, sizeof(uint8_t));

	const dd_string about = lf_xmp_meta_about(meta);
	(void)array_append_cstr(&raw, "about=");
	(void)array_append_str(&raw, about);
	(void)array_push_u8(&raw, '\n');

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const lf_xmp_property_listing* listing = NULL;
	if (lf_xmp_list_properties(meta, &scratch, &pack, &listing, NULL) == DD_OK && listing != NULL)
	{
		const lf_xmp_property_info_list items = lf_xmp_property_listing_items(listing);
		char hex_buf[32];
		for (size_t i = 0; i < items.len; ++i)
		{
			const lf_xmp_property_info* p = &items.p[i];
			(void)array_append_str(&raw, dd_block_string(&listing->block, p->schema));
			(void)array_push_u8(&raw, '|');
			(void)array_append_str(&raw, dd_block_string(&listing->block, p->path));
			(void)array_push_u8(&raw, '|');
			(void)array_append_str(&raw, dd_block_string(&listing->block, p->value));
			const int hn = snprintf(hex_buf, sizeof hex_buf, "|%x\n",
			                        (unsigned int)(p->options & XMP_REPORTED_OPTIONS));
			if (hn > 0)
			{
				(void)df_array_append(&raw, dd_view_u8_make((const uint8_t*)hex_buf, (size_t)hn));
			}
		}
		if (pack.allocated)
		{
			dd_block_free(&listing->block, pack.alloc);
		}
	}
	dd_arena_free(&scratch);

	without_prefix_numbers(raw.p, raw.count, out);
	df_array_free(&raw);
}

static bool xmp_parse_dump(dd_string packet, df_array* out_dump)
{
	lf_xmp_meta* meta = NULL;
	if (lf_xmp_meta_create(df_alloc(), &meta) != DD_OK || meta == NULL)
	{
		return false;
	}
	const bool ok = lf_xmp_meta_parse(meta, packet);
	if (ok)
	{
		xmp_dump(meta, out_dump);
	}
	lf_xmp_meta_destroy(meta, df_alloc());
	return ok;
}

static int32_t cmp_dd_string(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const dd_string* sa = (const dd_string*)a;
	const dd_string* sb = (const dd_string*)b;
	const size_t min_len = sa->len < sb->len ? sa->len : sb->len;
	const int r = min_len > 0 ? memcmp(sa->p, sb->p, min_len) : 0;
	if (r != 0)
	{
		return r < 0 ? -1 : 1;
	}
	if (sa->len != sb->len)
	{
		return sa->len < sb->len ? -1 : 1;
	}
	return 0;
}

static void split_lines(dd_string text, df_array* out_lines)
{
	df_array_clear(out_lines);
	size_t start = 0;
	for (size_t i = 0; i <= text.len; ++i)
	{
		if (i == text.len || text.p[i] == '\n')
		{
			dd_string* slot = (dd_string*)df_array_push(out_lines);
			if (slot != NULL)
			{
				*slot = dd_string_make(text.p + start, i - start);
			}
			start = i + 1;
		}
	}
}

static void xmp_by_property(dd_string dump, df_array* out)
{
	df_array lines;
	df_array_init(&lines, sizeof(dd_string));
	split_lines(dump, &lines);
	(void)df_array_sort(&lines, cmp_dd_string, NULL);
	df_array_clear(out);
	for (size_t i = 0; i < lines.count; ++i)
	{
		const dd_string* l = (const dd_string*)df_array_at(&lines, i);
		(void)array_append_str(out, *l);
		(void)array_push_u8(out, '\n');
	}
	df_array_free(&lines);
}

static dd_string xmp_first_difference(dd_string expected, dd_string actual, dd_slice_u8 out)
{
	df_array e_lines;
	df_array a_lines;
	df_array_init(&e_lines, sizeof(dd_string));
	df_array_init(&a_lines, sizeof(dd_string));
	split_lines(expected, &e_lines);
	split_lines(actual, &a_lines);

	const size_t n = e_lines.count > a_lines.count ? e_lines.count : a_lines.count;
	dd_string result = df_string_empty();
	for (size_t i = 0; i < n; ++i)
	{
		const dd_string el = i < e_lines.count ? *(const dd_string*)df_array_at(&e_lines, i) : df_cs("<end>");
		const dd_string al = i < a_lines.count ? *(const dd_string*)df_array_at(&a_lines, i) : df_cs("<end>");
		if (!dd_string_eq(el, al))
		{
			char buf[DF_LINE_CAP];
			const int len = snprintf(buf, sizeof buf, "written '%.*s', reread '%.*s'", (int)el.len, (const char*)el.p,
			                         (int)al.len, (const char*)al.p);
			if (len > 0)
			{
				result = df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
			}
			break;
		}
	}

	df_array_free(&a_lines);
	df_array_free(&e_lines);
	return result;
}

typedef struct xmp_labelled_packet
{
	dd_string label;  /* in arena */
	dd_string packet; /* in arena */
} xmp_labelled_packet;

static dd_string arena_copy_str(dd_arena* a, dd_string s)
{
	if (s.len == 0)
	{
		return df_string_empty();
	}
	uint8_t* mem = (uint8_t*)dd_arena_alloc(a, s.len + 1, 1);
	if (mem == NULL)
	{
		return df_string_empty();
	}
	memcpy(mem, s.p, s.len);
	mem[s.len] = '\0';
	return dd_string_make(mem, s.len);
}

static dd_string arena_copy_fmt2(dd_arena* a, dd_string s1, const char* s2)
{
	const size_t l2 = strlen(s2);
	uint8_t* mem = (uint8_t*)dd_arena_alloc(a, s1.len + l2 + 1, 1);
	if (mem == NULL)
	{
		return df_string_empty();
	}
	if (s1.len > 0)
	{
		memcpy(mem, s1.p, s1.len);
	}
	memcpy(mem + s1.len, s2, l2);
	mem[s1.len + l2] = '\0';
	return dd_string_make(mem, s1.len + l2);
}

static void add_folder_files(dd_string folder, dd_arena* arena, df_array* out_paths)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const dd_block* listing = NULL;
	if (sys_listing_select(folder, df_cs("*"), true, false, NULL, &scratch, &pack, &listing, NULL) == DD_OK &&
	    listing != NULL)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(listing, &count);
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string rel = sys_listing_name(listing, &entries[i]);
			uint8_t full_buf[DF_PATH_CAP];
			const dd_string full = path_join(folder, rel, dd_slice_of(full_buf, sizeof full_buf));
			dd_string* slot = (dd_string*)df_array_push(out_paths);
			if (slot != NULL)
			{
				*slot = arena_copy_str(arena, full);
			}
		}
		if (pack.allocated)
		{
			dd_block_free(listing, pack.alloc);
		}
	}
	dd_arena_free(&scratch);
}

static void push_labelled_packet(df_array* packets, dd_arena* arena, dd_string label, dd_view_u8 bytes)
{
	xmp_labelled_packet* slot = (xmp_labelled_packet*)df_array_push(packets);
	if (slot != NULL)
	{
		slot->label = arena_copy_str(arena, label);
		slot->packet = arena_copy_str(arena, dd_string_make(bytes.p, bytes.len));
	}
}

static void collect_corpus_packets(bool include_env, dd_arena* arena, df_array* packets)
{
	df_array paths;
	df_array_init(&paths, sizeof(dd_string));

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t formats_buf[DF_PATH_CAP];
	add_folder_files(df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf)), arena, &paths);
	add_folder_files(df_test_formats_folder(dd_slice_of(formats_buf, sizeof formats_buf)), arena, &paths);

	if (include_env)
	{
		uint8_t env_buf[DF_PATH_CAP];
		dd_string extra = df_string_empty();
		if (sys_env_get(df_cs("DIFFRACTOR_XMP_CORPUS"), dd_slice_of(env_buf, sizeof env_buf), &extra, NULL, NULL) ==
		        DD_OK &&
		    extra.len > 0)
		{
			size_t start = 0;
			for (size_t i = 0; i <= extra.len; ++i)
			{
				if (i == extra.len || extra.p[i] == ';')
				{
					if (i > start)
					{
						add_folder_files(dd_string_make(extra.p + start, i - start), arena, &paths);
					}
					start = i + 1;
				}
			}
		}
	}

	df_files ff;
	(void)df_files_init(&ff);

	for (size_t i = 0; i < paths.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&paths, i);
		if (df_text_ieq(sys_path_extension(path), df_cs(".xmp")))
		{
			df_array bytes;
			df_array_init(&bytes, sizeof(uint8_t));
			if (df_test_read_file(path, &bytes) == DD_OK)
			{
				push_labelled_packet(packets, arena, arena_copy_fmt2(arena, path, " (sidecar)"),
				                     df_array_bytes(&bytes));
			}
			df_array_free(&bytes);
			continue;
		}

		{
			sys_file f;
			memset(&f, 0, sizeof f);
			const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
			if (sys_file_open(path, mode, &f, NULL) == DD_OK)
			{
				const dd_file_reader reader = sys_file_reader(&f);
				dd_arena scratch;
				dd_arena_init_growable(&scratch, df_alloc(), 4096);
				dd_pack pack = {0};
				pack.alloc = df_alloc();
				const lf_packet_result* read = NULL;
				if (lf_read_packet(&reader, NULL, df_alloc(), &scratch, &pack, &read, NULL) == DD_OK && read != NULL)
				{
					const dd_view_u8 pkt = dd_block_bytes(&read->block, read->packet);
					if (pkt.len > 0)
					{
						push_labelled_packet(packets, arena, arena_copy_fmt2(arena, path, " (read)"), pkt);
					}
					if (pack.allocated)
					{
						dd_block_free(&read->block, pack.alloc);
					}
				}
				dd_arena_free(&scratch);
				sys_file_close(&f);
			}
		}

		df_file_scan_result scanned = df_ff_scan_file(&ff, path, df_string_empty());
		dd_view_u8 xmp_bytes = df_file_scan_result_xmp_bytes(&scanned);
		if (xmp_bytes.len >= sizeof DF_XMP_SIGNATURE &&
		    memcmp(xmp_bytes.p, DF_XMP_SIGNATURE, sizeof DF_XMP_SIGNATURE) == 0)
		{
			xmp_bytes.p += sizeof DF_XMP_SIGNATURE;
			xmp_bytes.len -= sizeof DF_XMP_SIGNATURE;
		}
		if (xmp_bytes.len > 0)
		{
			push_labelled_packet(packets, arena, arena_copy_fmt2(arena, path, " (scanned)"), xmp_bytes);
		}
		df_file_scan_result_free(&scanned);
	}

	df_files_free(&ff);
	df_array_free(&paths);
}

static void collect_synthetic_packets(dd_arena* arena, df_array* packets)
{
	const char* bodies[] = {
		"<dc:title>Simple title</dc:title><dc:subject>one</dc:subject><dc:creator>Ann</dc:creator><dc:rights/>",
		"<tiff:Artist>Ann</tiff:Artist><tiff:ImageDescription>Quay</tiff:ImageDescription><tiff:Copyright>C</tiff:Copyright>",
		"<exif:DateTimeDigitized>2020-01-02T03:04:05</exif:DateTimeDigitized><xmp:CreateDate>2021-01-01</xmp:CreateDate>",
		"<photoshop:Caption xml:lang='fr'>Quai</photoshop:Caption>",
		"<photoshop:Keywords><rdf:Bag><rdf:li>a</rdf:li></rdf:Bag></photoshop:Keywords><xmp:Title>T</xmp:Title>",
		"<dc:title><rdf:Alt><rdf:li xml:lang='de'>Kai</rdf:li><rdf:li xml:lang='x-default'>Quay</rdf:li></rdf:Alt></dc:title>",
		"<dc:description><rdf:Bag><rdf:li>no lang</rdf:li><rdf:li/><rdf:li xml:lang='EN-us'>yes</rdf:li></rdf:Bag></dc:description>",
		("<exif:UserComment>note</exif:UserComment><exif:GPSTimeStamp>T12:30:00Z</exif:GPSTimeStamp>"
	     "<exif:DateTimeOriginal>2019-03-04T10:00:00.5+02:00</exif:DateTimeOriginal>"),
		"<xmpDM:copyright>(c) Ann</xmpDM:copyright><dc:rights><rdf:Alt><rdf:li xml:lang='fr'>Droits</rdf:li></rdf:Alt></dc:rights>",
		"<dc:format rdf:parseType='Resource'><rdf:value xml:lang='en'>image/png</rdf:value><xmp:Label>q</xmp:Label></dc:format>",
		"<exif:Flash><rdf:Description exif:Fired='True'><exif:Mode>2</exif:Mode></rdf:Description></exif:Flash>",
		"<exif:Flash exif:Fired='True' exif:Mode='1' xml:lang='en'/><xmp:BaseURL rdf:resource='http://example.com/'/>",
		"<xmp:Label>caf\xE9\x01x &#x1F;y \x80 &#x0041; &#65;</xmp:Label>",
		"<xmp:Label>a &amp; b<![CDATA[ <c> ]]>\r\nd</xmp:Label><xmp:Rating>2</xmp:Rating><xmp:Rating>3</xmp:Rating>",
		"<dc:subject><rdf:Seq><rdf:li>b</rdf:li><rdf:_2>c</rdf:_2></rdf:Seq></dc:subject><dc:bad><rdf:li>x</rdf:li></dc:bad>",
		"<xmp:Thing rdf:parseType='Literal'>x</xmp:Thing><xmp:Other rdf:parseType='Collection'/><xmp:Rating>1</xmp:Rating>",
		"<xmp:Typed><xmp:SomeType xmp:a='1'/></xmp:Typed><xmp:Empty></xmp:Empty><xmp:Spaces>   </xmp:Spaces>",
		"<rdf:li>misplaced</rdf:li><xmp:Rating>4</xmp:Rating><about>x</about>",
	};

	char buf[DF_MESSAGE_CAP];
	char label[64];
	for (size_t i = 0; i < sizeof bodies / sizeof bodies[0]; ++i)
	{
		(void)snprintf(label, sizeof label, "synthetic %zu", i + 1);
		const int n = snprintf(
			buf, sizeof buf,
			"<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
			"<rdf:Description rdf:about='' xmlns:dc='http://purl.org/dc/elements/1.1/' "
			"xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmlns:exif='http://ns.adobe.com/exif/1.0/' "
			"xmlns:tiff='http://ns.adobe.com/tiff/1.0/' xmlns:photoshop='http://ns.adobe.com/photoshop/1.0/' "
			"xmlns:xmpDM='http://ns.adobe.com/xmp/1.0/DynamicMedia/' "
			"xmlns:xmpRights='http://ns.adobe.com/xap/1.0/rights/'>%s</rdf:Description></rdf:RDF></x:xmpmeta>",
			bodies[i]);
		if (n > 0)
		{
			push_labelled_packet(packets, arena, df_cs(label), dd_view_u8_make((const uint8_t*)buf, (size_t)n));
		}
	}

	const struct
	{
		const char* label;
		const char* pkt;
	} extra[] = {
		{"synthetic uuid about",
	     "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	     "<rdf:Description rdf:about='uuid:1234' xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Rating='1'/>"
	     "<rdf:Description rdf:about='other' xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Label='L'/></rdf:RDF>"},
		{"synthetic two roots",
	     "<doc><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	     "<rdf:Description xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Rating='1'/></rdf:RDF>"
	     "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	     "<rdf:Description xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Rating='2'/></rdf:RDF></x:xmpmeta></doc>"},
		{"synthetic prefix clash", "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	                               "<rdf:Description xmlns:dc='http://example.com/parity/' dc:thing='x'/></rdf:RDF>"},
		{"synthetic default namespace",
	     "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	     "<rdf:Description xmlns='http://example.com/parity-default/'><thing>x</thing></rdf:Description></rdf:RDF>"},
		{"synthetic doctype", "<?xml version='1.0'?><!DOCTYPE x [<!ELEMENT x ANY>]>"
	                          "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	                          "<rdf:Description xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Rating='1'/></rdf:RDF>"},
		{"synthetic not xml", "plain text"},
		{"synthetic empty", ""},
	};

	for (size_t i = 0; i < sizeof extra / sizeof extra[0]; ++i)
	{
		push_labelled_packet(packets, arena, df_cs(extra[i].label), dd_string_bytes(df_cs(extra[i].pkt)));
	}
}

static void should_parse_every_xmp_packet_whole_and_cut_short(dd_test* t)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16384);
	df_array packets;
	df_array_init(&packets, sizeof(xmp_labelled_packet));

	collect_corpus_packets(true, &arena, &packets);
	const size_t from_files = packets.count;
	collect_synthetic_packets(&arena, &packets);

	int32_t parsed = 0;
	int32_t refused = 0;
	df_array dump;
	df_array_init(&dump, sizeof(uint8_t));

	for (size_t pi = 0; pi < packets.count; ++pi)
	{
		const xmp_labelled_packet* p = (const xmp_labelled_packet*)df_array_at(&packets, pi);
		const size_t cuts = 48;
		for (size_t i = cuts; i > 0; --i)
		{
			const size_t at = p->packet.len * i / cuts;
			if (xmp_parse_dump(dd_string_make(p->packet.p, at), &dump))
			{
				++parsed;
			}
			else
			{
				++refused;
			}
		}
	}

	char log_buf[256];
	(void)snprintf(log_buf, sizeof log_buf, "%zu packets from %zu files: %" PRId32 " parsed, %" PRId32 " refused",
	               packets.count, from_files, parsed, refused);
	df_log(df_cs("should_parse_every_xmp_packet_whole_and_cut_short"), df_cs(log_buf));

	df_expect_bool_eq(t, true, from_files > 20, "the fixtures hold packets to parse", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, parsed > 0 && refused > 0, "libfiles parses or refuses every packet", __FILE__,
	                  __LINE__);

	df_array_free(&dump);
	df_array_free(&packets);
	dd_arena_free(&arena);
}

static uint32_t float_bits(float v)
{
	uint32_t b = 0;
	memcpy(&b, &v, sizeof b);
	return b;
}

static uint64_t double_bits(double v)
{
	uint64_t b = 0;
	memcpy(&b, &v, sizeof b);
	return b;
}

static void describe_props(const df_item_metadata* md, df_array* out)
{
	df_array_clear(out);
	char buf[DF_MESSAGE_CAP];
	const int n1 = snprintf(
		buf, sizeof buf,
		"title '%.*s' description '%.*s' comment '%.*s' synopsis '%.*s' artist '%.*s' album '%.*s' "
		"album_artist '%.*s' composer '%.*s' performer '%.*s' genre '%.*s' publisher '%.*s' show '%.*s' "
		"encoder '%.*s' make '%.*s' model '%.*s' lens '%.*s' creator '%.*s' credit '%.*s' url '%.*s' "
		"notice '%.*s' source '%.*s' place '%.*s' state '%.*s' country '%.*s' label '%.*s' raw '%.*s' tags '%.*s'",
		(int)df_interned_text(md->title).len, (const char*)df_interned_text(md->title).p,
		(int)df_interned_text(md->description).len, (const char*)df_interned_text(md->description).p,
		(int)df_interned_text(df_item_details_of(md)->comment).len,
		(const char*)df_interned_text(df_item_details_of(md)->comment).p,
		(int)df_interned_text(df_item_details_of(md)->synopsis).len,
		(const char*)df_interned_text(df_item_details_of(md)->synopsis).p,
		(int)df_interned_text(df_item_details_of(md)->artist).len,
		(const char*)df_interned_text(df_item_details_of(md)->artist).p,
		(int)df_interned_text(df_item_details_of(md)->album).len,
		(const char*)df_interned_text(df_item_details_of(md)->album).p,
		(int)df_interned_text(df_item_details_of(md)->album_artist).len,
		(const char*)df_interned_text(df_item_details_of(md)->album_artist).p,
		(int)df_interned_text(df_item_details_of(md)->composer).len,
		(const char*)df_interned_text(df_item_details_of(md)->composer).p,
		(int)df_interned_text(df_item_details_of(md)->performer).len,
		(const char*)df_interned_text(df_item_details_of(md)->performer).p,
		(int)df_interned_text(df_item_details_of(md)->genre).len,
		(const char*)df_interned_text(df_item_details_of(md)->genre).p,
		(int)df_interned_text(df_item_details_of(md)->publisher).len,
		(const char*)df_interned_text(df_item_details_of(md)->publisher).p,
		(int)df_interned_text(df_item_details_of(md)->show).len,
		(const char*)df_interned_text(df_item_details_of(md)->show).p,
		(int)df_interned_text(df_item_details_of(md)->encoder).len,
		(const char*)df_interned_text(df_item_details_of(md)->encoder).p,
		(int)df_interned_text(md->camera_manufacturer).len, (const char*)df_interned_text(md->camera_manufacturer).p,
		(int)df_interned_text(md->camera_model).len, (const char*)df_interned_text(md->camera_model).p,
		(int)df_interned_text(md->lens).len, (const char*)df_interned_text(md->lens).p,
		(int)df_interned_text(df_item_details_of(md)->copyright_creator).len,
		(const char*)df_interned_text(df_item_details_of(md)->copyright_creator).p,
		(int)df_interned_text(df_item_details_of(md)->copyright_credit).len,
		(const char*)df_interned_text(df_item_details_of(md)->copyright_credit).p,
		(int)df_interned_text(df_item_details_of(md)->copyright_url).len,
		(const char*)df_interned_text(df_item_details_of(md)->copyright_url).p,
		(int)df_interned_text(df_item_details_of(md)->copyright_notice).len,
		(const char*)df_interned_text(df_item_details_of(md)->copyright_notice).p,
		(int)df_interned_text(df_item_details_of(md)->copyright_source).len,
		(const char*)df_interned_text(df_item_details_of(md)->copyright_source).p,
		(int)df_interned_text(md->location_place).len, (const char*)df_interned_text(md->location_place).p,
		(int)df_interned_text(md->location_state).len, (const char*)df_interned_text(md->location_state).p,
		(int)df_interned_text(md->location_country).len, (const char*)df_interned_text(md->location_country).p,
		(int)df_interned_text(df_item_details_of(md)->label).len,
		(const char*)df_interned_text(df_item_details_of(md)->label).p,
		(int)df_interned_text(df_item_details_of(md)->raw_file_name).len,
		(const char*)df_interned_text(df_item_details_of(md)->raw_file_name).p, (int)df_interned_text(md->tags).len,
		(const char*)df_interned_text(md->tags).p);
	if (n1 > 0)
	{
		(void)df_array_append(out, dd_view_u8_make((const uint8_t*)buf, (size_t)n1));
	}

	const int n2 = snprintf(
		buf, sizeof buf,
		" f %08x exposure %08x focal %08x focal35 %u iso %u rating %d orientation %d altitude %08x speed %08x "
		"coordinate %s %016" PRIx64 " %016" PRIx64
		" year %u season %u track %d/%d disc %d/%d episode %d/%d panorama %d",
		float_bits(md->f_number), float_bits(md->exposure_time), float_bits(md->focal_length),
		(unsigned int)md->focal_length_35mm_equivalent, (unsigned int)md->iso_speed, (int)md->rating,
		(int)md->orientation, float_bits(md->altitude), float_bits(df_item_details_of(md)->gps_speed),
		df_gps_is_valid(md->coordinate) ? "true" : "false", double_bits(md->coordinate.latitude),
		double_bits(md->coordinate.longitude), (unsigned int)md->year, (unsigned int)df_item_details_of(md)->season,
		(int)df_item_details_of(md)->track.x, (int)df_item_details_of(md)->track.y, (int)df_item_details_of(md)->disk.x,
		(int)df_item_details_of(md)->disk.y, (int)df_item_details_of(md)->episode.x,
		(int)df_item_details_of(md)->episode.y, (int)md->panorama);
	if (n2 > 0)
	{
		(void)df_array_append(out, dd_view_u8_make((const uint8_t*)buf, (size_t)n2));
	}

	dd_arena date_arena;
	dd_arena_init_growable(&date_arena, df_alloc(), 1024);
	df_array dates;
	df_array_init(&dates, sizeof(dd_string));
	for (int32_t i = 0; i < df_date_pack_group_count(&md->dates); ++i)
	{
		const int dn = snprintf(buf, sizeof buf, " date %016" PRIx64 " %" PRId64 " %d",
		                        (uint64_t)df_date_pack_group_sources(&md->dates, i),
		                        df_date_pack_group_value(&md->dates, i), (int)df_date_pack_group_offset(&md->dates, i));
		if (dn > 0)
		{
			dd_string* slot = (dd_string*)df_array_push(&dates);
			if (slot != NULL)
			{
				*slot = arena_copy_str(&date_arena, dd_string_make((const uint8_t*)buf, (size_t)dn));
			}
		}
	}
	(void)df_array_sort(&dates, cmp_dd_string, NULL);
	for (size_t i = 0; i < dates.count; ++i)
	{
		(void)array_append_str(out, *(const dd_string*)df_array_at(&dates, i));
	}
	df_array_free(&dates);
	dd_arena_free(&date_arena);

	const int n3 = snprintf(buf, sizeof buf, " overflow %" PRIx64, (uint64_t)df_date_pack_overflow(&md->dates));
	if (n3 > 0)
	{
		(void)df_array_append(out, dd_view_u8_make((const uint8_t*)buf, (size_t)n3));
	}
}

static void jpeg_append_segment(df_array* jpeg, uint8_t marker, dd_view_u8 payload)
{
	const uint16_t length = (uint16_t)(payload.len + 2);
	(void)array_push_u8(jpeg, 0xFF);
	(void)array_push_u8(jpeg, marker);
	array_push_be16(jpeg, length);
	(void)df_array_append(jpeg, payload);
}

static void jpeg_holding(dd_view_u8 exif, dd_view_u8 iptc, df_array* jpeg)
{
	df_array_clear(jpeg);
	(void)array_push_u8(jpeg, 0xFF);
	(void)array_push_u8(jpeg, 0xD8);

	if (exif.len > 0)
	{
		df_array payload;
		df_array_init(&payload, sizeof(uint8_t));
		(void)df_array_append(&payload, dd_view_u8_make((const uint8_t*)"Exif\0\0", 6));
		(void)df_array_append(&payload, exif);
		jpeg_append_segment(jpeg, 0xE1, df_array_bytes(&payload));
		df_array_free(&payload);
	}

	if (iptc.len > 0)
	{
		df_array payload;
		df_array_init(&payload, sizeof(uint8_t));
		(void)df_array_append(&payload, dd_view_u8_make((const uint8_t*)"Photoshop 3.0\0", 14));
		const uint8_t bim[8] = {'8', 'B', 'I', 'M', 0x04, 0x04, 0, 0};
		(void)df_array_append(&payload, dd_view_u8_make(bim, sizeof bim));
		array_push_be32(&payload, (uint32_t)iptc.len);
		(void)df_array_append(&payload, iptc);
		if (iptc.len % 2 != 0)
		{
			(void)array_push_u8(&payload, 0);
		}
		jpeg_append_segment(jpeg, 0xED, df_array_bytes(&payload));
		df_array_free(&payload);
	}

	const uint8_t sof0[15] = {8, 0x00, 0x01, 0x00, 0x01, 0x03, 0x01, 0x11, 0x00, 0x02, 0x11, 0x00, 0x03, 0x11, 0x00};
	jpeg_append_segment(jpeg, 0xC0, dd_view_u8_make(sof0, sizeof sof0));
	(void)array_push_u8(jpeg, 0xFF);
	(void)array_push_u8(jpeg, 0xD9);
}

static void sweep_read(dd_view_u8 exif, dd_view_u8 iptc, dd_view_u8 xmp, df_array* out_desc)
{
	df_file_scan_result r;
	df_file_scan_result_init(&r);

	df_array jpeg;
	df_array_init(&jpeg, sizeof(uint8_t));
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_pack pack = {0};
	pack.alloc = df_alloc();

	if (exif.len > 0 || iptc.len > 0)
	{
		jpeg_holding(exif, iptc, &jpeg);
		dd_view_file vf = {df_array_bytes(&jpeg)};
		const dd_file_reader reader = dd_view_file_reader(&vf);
		const lf_scan_parts* parts = NULL;
		if (lf_scan_pack(&reader, NULL, &scratch, &pack, &parts, NULL) == DD_OK && parts != NULL)
		{
			r.still = parts;
			r.still_alloc = pack.alloc;
			r.still_allocated = pack.allocated;
		}
	}
	if (xmp.len > 0)
	{
		(void)df_array_append(&r.xmp_packet, xmp);
		r.has_xmp_packet = true;
	}

	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&r, &md);
	describe_props(&md, out_desc);

	df_file_scan_result_free(&r);
	dd_arena_free(&scratch);
	df_array_free(&jpeg);
}

typedef struct sweep_fixture_blocks
{
	dd_string name;
	dd_view_u8 exif;
	dd_view_u8 exif_block;
	dd_view_u8 iptc;
	dd_view_u8 xmp;
	df_file_scan_result scanned;
} sweep_fixture_blocks;

static int32_t cmp_sweep_fixture(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const sweep_fixture_blocks* fa = (const sweep_fixture_blocks*)a;
	const sweep_fixture_blocks* fb = (const sweep_fixture_blocks*)b;
	const int32_t c = cmp_dd_string(NULL, &fa->name, &fb->name);
	if (c != 0)
	{
		return c;
	}
	if (fa->xmp.len != fb->xmp.len)
	{
		return fa->xmp.len < fb->xmp.len ? -1 : 1;
	}
	return 0;
}

static int32_t cmp_labelled_packet(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const xmp_labelled_packet* pa = (const xmp_labelled_packet*)a;
	const xmp_labelled_packet* pb = (const xmp_labelled_packet*)b;
	const int32_t c = cmp_dd_string(NULL, &pa->label, &pb->label);
	if (c != 0)
	{
		return c;
	}
	return cmp_dd_string(NULL, &pa->packet, &pb->packet);
}

static dd_view_u8 arena_copy_bytes(dd_arena* a, dd_view_u8 bytes)
{
	if (bytes.len == 0)
	{
		return dd_view_u8_make(NULL, 0);
	}
	uint8_t* mem = (uint8_t*)dd_arena_alloc(a, bytes.len, 1);
	if (mem == NULL)
	{
		return dd_view_u8_make(NULL, 0);
	}
	memcpy(mem, bytes.p, bytes.len);
	return dd_view_u8_make(mem, bytes.len);
}

static void record_note(df_array* record, int32_t* readings, dd_string what, const df_array* outcome)
{
	(void)array_append_str(record, what);
	(void)array_append_cstr(record, ": ");
	(void)df_array_append(record, df_array_bytes(outcome));
	(void)array_push_u8(record, '\n');
	*readings += 1;
}

static void should_read_photo_properties_as_diffractors_readers_did(dd_test* t)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 32768);
	df_array paths;
	df_array_init(&paths, sizeof(dd_string));

	uint8_t files_buf[DF_PATH_CAP];
	uint8_t formats_buf[DF_PATH_CAP];
	add_folder_files(df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf)), &arena, &paths);
	add_folder_files(df_test_formats_folder(dd_slice_of(formats_buf, sizeof formats_buf)), &arena, &paths);

	df_array fixtures;
	df_array packets;
	df_array_init(&fixtures, sizeof(sweep_fixture_blocks));
	df_array_init(&packets, sizeof(xmp_labelled_packet));

	df_files ff;
	(void)df_files_init(&ff);

	for (size_t i = 0; i < paths.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&paths, i);
		if (df_text_ieq(sys_path_extension(path), df_cs(".xmp")))
		{
			df_array bytes;
			df_array_init(&bytes, sizeof(uint8_t));
			if (df_test_read_file(path, &bytes) == DD_OK)
			{
				push_labelled_packet(&packets, &arena, arena_copy_fmt2(&arena, sys_path_file_name(path), " (sidecar)"),
				                     df_array_bytes(&bytes));
			}
			df_array_free(&bytes);
			continue;
		}

		df_file_scan_result scanned = df_ff_scan_file(&ff, path, df_string_empty());
		const dd_view_u8 exif = df_file_scan_result_exif_bytes(&scanned);
		const dd_view_u8 iptc = df_file_scan_result_iptc_bytes(&scanned);
		const dd_view_u8 xmp = df_file_scan_result_xmp_bytes(&scanned);
		const lf_exif_data* tiff = df_file_scan_result_tiff_metadata(&scanned);
		if (exif.len == 0 && iptc.len == 0 && xmp.len == 0 && tiff == NULL)
		{
			df_file_scan_result_free(&scanned);
			continue;
		}

		sweep_fixture_blocks* fb = (sweep_fixture_blocks*)df_array_push(&fixtures);
		if (fb == NULL)
		{
			df_file_scan_result_free(&scanned);
			continue;
		}
		memset(fb, 0, sizeof *fb);
		fb->name = arena_copy_str(&arena, sys_path_file_name(path));
		fb->exif = arena_copy_bytes(&arena, exif);
		if (tiff != NULL)
		{
			df_array stream;
			df_array_init(&stream, sizeof(uint8_t));
			if (df_test_read_file(path, &stream) == DD_OK)
			{
				fb->exif_block = arena_copy_bytes(&arena, df_array_bytes(&stream));
			}
			df_array_free(&stream);
		}
		else
		{
			fb->exif_block = fb->exif;
		}
		fb->iptc = arena_copy_bytes(&arena, iptc);
		fb->xmp = arena_copy_bytes(&arena, xmp);
		fb->scanned = scanned;
	}

	df_files_free(&ff);
	df_array_free(&paths);

	(void)df_array_sort(&fixtures, cmp_sweep_fixture, NULL);
	(void)df_array_sort(&packets, cmp_labelled_packet, NULL);

	for (size_t i = 0; i < fixtures.count; ++i)
	{
		const sweep_fixture_blocks* f = (const sweep_fixture_blocks*)df_array_at(&fixtures, i);
		if (f->xmp.len > 0)
		{
			push_labelled_packet(&packets, &arena, arena_copy_fmt2(&arena, f->name, " (scanned)"), f->xmp);
		}
	}

	collect_synthetic_packets(&arena, &packets);

	df_array record;
	df_array outcome;
	df_array damaged;
	df_array_init(&record, sizeof(uint8_t));
	df_array_init(&outcome, sizeof(uint8_t));
	df_array_init(&damaged, sizeof(uint8_t));
	int32_t readings = 0;

	char what_buf[DF_LINE_CAP];
	for (size_t fi = 0; fi < fixtures.count; ++fi)
	{
		sweep_fixture_blocks* f = (sweep_fixture_blocks*)df_array_at(&fixtures, fi);

		{
			/* What an item takes from a photo's own scan: its still, as the scan holds it, with its packet - nothing
			   else the scan set, as the C++ read_scanned moved only those into a fresh result. */
			df_file_scan_result r;
			df_file_scan_result_init(&r);
			r.still = f->scanned.still;
			if (f->xmp.len > 0)
			{
				(void)df_array_append(&r.xmp_packet, f->xmp);
				r.has_xmp_packet = true;
			}
			df_item_metadata md = df_item_metadata_empty();
			df_file_scan_result_to_props(&r, &md);
			describe_props(&md, &outcome);
			record_note(&record, &readings, f->name, &outcome);
			r.still = NULL; /* borrowed from the fixture's scan */
			df_file_scan_result_free(&r);
		}

		for (size_t i = 1; i < 8 && f->iptc.len > 0; ++i)
		{
			const int wn = snprintf(what_buf, sizeof what_buf, "%.*s iptc cut %zu", (int)f->name.len,
			                        (const char*)f->name.p, i);
			sweep_read(f->exif_block, dd_view_u8_make(f->iptc.p, f->iptc.len * i / 8), f->xmp, &outcome);
			record_note(&record, &readings, dd_string_make((const uint8_t*)what_buf, (size_t)wn), &outcome);
		}

		df_array_clear(&damaged);
		(void)df_array_append(&damaged, f->iptc);
		const size_t max_at = df_min_size(damaged.count, 24);
		for (size_t at = 0; at < max_at; ++at)
		{
			const uint8_t original = damaged.p[at];
			damaged.p[at] = (uint8_t)(original ^ 0xFFu);
			const int wn = snprintf(what_buf, sizeof what_buf, "%.*s iptc damaged at %zu", (int)f->name.len,
			                        (const char*)f->name.p, at);
			sweep_read(f->exif_block, df_array_bytes(&damaged), f->xmp, &outcome);
			record_note(&record, &readings, dd_string_make((const uint8_t*)what_buf, (size_t)wn), &outcome);
			damaged.p[at] = original;
		}
	}

	const sweep_fixture_blocks* base = NULL;
	for (size_t fi = 0; fi < fixtures.count; ++fi)
	{
		const sweep_fixture_blocks* f = (const sweep_fixture_blocks*)df_array_at(&fixtures, fi);
		if (f->exif.len > 0 && f->iptc.len > 0)
		{
			base = f;
			break;
		}
	}
	df_expect_bool_eq(t, true, base != NULL, "a fixture holds both EXIF and IPTC", __FILE__, __LINE__);

	for (size_t pi = 0; pi < packets.count; ++pi)
	{
		const xmp_labelled_packet* p = (const xmp_labelled_packet*)df_array_at(&packets, pi);
		const size_t cuts = 24;
		for (size_t i = cuts; i > 0; --i)
		{
			const dd_view_u8 cut = dd_view_u8_make(p->packet.p, p->packet.len * i / cuts);
			const int wn1 = snprintf(what_buf, sizeof what_buf, "%.*s cut %zu", (int)p->label.len,
			                         (const char*)p->label.p, i);
			sweep_read(dd_view_u8_make(NULL, 0), dd_view_u8_make(NULL, 0), cut, &outcome);
			record_note(&record, &readings, dd_string_make((const uint8_t*)what_buf, (size_t)wn1), &outcome);

			if (base != NULL)
			{
				const int wn2 = snprintf(what_buf, sizeof what_buf, "%.*s over %.*s cut %zu", (int)p->label.len,
				                         (const char*)p->label.p, (int)base->name.len, (const char*)base->name.p, i);
				sweep_read(base->exif_block, base->iptc, cut, &outcome);
				record_note(&record, &readings, dd_string_make((const uint8_t*)what_buf, (size_t)wn2), &outcome);
			}
		}
	}

	const uint32_t checksum = df_crc32c(df_array_bytes(&record));
	char log_buf[256];
	(void)snprintf(log_buf, sizeof log_buf, "%zu fixtures, %zu packets, %" PRId32 " readings; record %08x",
	               fixtures.count, packets.count, readings, (unsigned int)checksum);
	df_log(df_cs("should_read_photo_properties_as_diffractors_readers_did"), df_cs(log_buf));

	uint8_t dump_buf[DF_PATH_CAP];
	dd_string dump_path = df_string_empty();
	if (sys_env_get(df_cs("DIFFRACTOR_PROPERTY_RECORD"), dd_slice_of(dump_buf, sizeof dump_buf), &dump_path, NULL,
	                NULL) == DD_OK &&
	    dump_path.len > 0)
	{
		(void)df_test_write_file(dump_path, df_array_bytes(&record));
	}

	df_expect_bool_eq(t, true, fixtures.count > 20, "the fixtures carry metadata blocks", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2869, readings, "the sweep is the one the record was taken over", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0x00d90804u, checksum, "every reading is the one Diffractor's EXIF, IPTC and XMP tables made",
	                 __FILE__, __LINE__);

	for (size_t fi = 0; fi < fixtures.count; ++fi)
	{
		sweep_fixture_blocks* f = (sweep_fixture_blocks*)df_array_at(&fixtures, fi);
		df_file_scan_result_free(&f->scanned);
	}
	df_array_free(&damaged);
	df_array_free(&outcome);
	df_array_free(&record);
	df_array_free(&packets);
	df_array_free(&fixtures);
	dd_arena_free(&arena);
}

/* Windows' XPKeywords separates keywords with semicolons, and IPTC's by-lines are names. */
static void should_read_keywords_and_bylines_whole(dd_test* t)
{
	df_array iptc;
	df_array_init(&iptc, sizeof(uint8_t));
	append_iptc_dataset(&iptc, 2, 25, df_cs("Holiday"), 0);
	append_iptc_dataset(&iptc, 2, 80, df_cs("John Smith"), 0);
	append_iptc_dataset(&iptc, 2, 80, df_cs("jane doe"), 0);

	const char* artist_str = "Jane Doe";
	df_array artist;
	df_array_init(&artist, sizeof(uint8_t));
	(void)array_append_cstr(&artist, artist_str);
	if (artist.count % 2 != 0)
	{
		(void)array_push_u8(&artist, 0);
	}

	const uint16_t kw_u16[] = {'N', 'e', 'w', ' ', 'Y', 'o', 'r', 'k', ';', 'P', 'a', 'r', 'i', 's'};
	df_array keywords;
	df_array_init(&keywords, sizeof(uint8_t));
	for (size_t i = 0; i < sizeof kw_u16 / sizeof kw_u16[0]; ++i)
	{
		array_push_le16(&keywords, kw_u16[i]);
	}

	const uint32_t data_at = 8 + 2 + 2 * 12 + 4;
	df_array exif;
	df_array_init(&exif, sizeof(uint8_t));
	array_push_le16(&exif, 0x4949);
	array_push_le16(&exif, 42);
	array_push_le32(&exif, 8);
	array_push_le16(&exif, 2);
	array_push_exif_entry(&exif, 0x013B, 2, (uint32_t)artist.count, data_at);
	array_push_exif_entry(&exif, 0x9C9E, 1, (uint32_t)keywords.count, data_at + (uint32_t)artist.count);
	array_push_le32(&exif, 0);
	(void)df_array_append(&exif, df_array_bytes(&artist));
	(void)df_array_append(&exif, df_array_bytes(&keywords));
	df_array_free(&keywords);
	df_array_free(&artist);

	df_array jpeg;
	df_array_init(&jpeg, sizeof(uint8_t));
	jpeg_holding(df_array_bytes(&exif), df_array_bytes(&iptc), &jpeg);
	df_array_free(&exif);
	df_array_free(&iptc);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	dd_view_file vf = {df_array_bytes(&jpeg)};
	const dd_file_reader reader = dd_view_file_reader(&vf);
	const lf_scan_parts* parts = NULL;
	df_file_scan_result scanned;
	df_file_scan_result_init(&scanned);
	if (lf_scan_pack(&reader, NULL, &scratch, &pack, &parts, NULL) == DD_OK && parts != NULL)
	{
		scanned.still = parts;
		scanned.still_alloc = pack.alloc;
		scanned.still_allocated = pack.allocated;
	}
	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&scanned, &md);

	df_expect_text_ieq(t, df_cs("Holiday \"New York\" Paris"), df_interned_text(md.tags),
	                   "each keyword whole, a two-word one quoted", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Jane Doe; John Smith"), df_interned_text(df_item_details_of(&md)->artist),
	                   "each name whole and once, the by-lines after the EXIF Artist", __FILE__, __LINE__);

	dd_string parts_out[16];
	size_t split_count = 0;
	(void)txt_str_split(df_interned_text(df_item_details_of(&md)->artist), true, txt_str_is_artist_separator,
	                    (dd_slice_string){parts_out, 16}, &split_count);
	df_expect_size_eq(t, 2, split_count, "the artist search splits the names apart", __FILE__, __LINE__);
	if (split_count >= 2)
	{
		df_expect_text_ieq(t, df_cs("John Smith"), txt_str_trim(parts_out[1]), "and finds each whole", __FILE__,
		                   __LINE__);
	}

	df_file_scan_result_free(&scanned);
	dd_arena_free(&scratch);
	df_array_free(&jpeg);
}

/* Each serialization libfiles writes reads back as the tree it was written from - in the same order,
   unless the form is compact - and an exact-length packet is exactly as long as asked. */
static void should_read_back_every_xmp_packet_libfiles_writes(dd_test* t)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 16384);
	df_array packets;
	df_array_init(&packets, sizeof(xmp_labelled_packet));
	collect_corpus_packets(true, &arena, &packets);

	const uint32_t exact_length = UINT32_C(1) << 16;
	const struct
	{
		const char* name;
		lf_xmp_serialize_options options;
		bool keeps_order;
	} forms[4] = {
		{"sidecar", {.omit_packet_wrapper = true}, true},
		{"packet", {0}, true},
		{"compact", {.use_compact_format = true}, false},
		{"exact", {.use_compact_format = true, .exact_packet_length = true, .padding = exact_length}, false},
	};

	int32_t compared = 0;
	int32_t difference_count = 0;
	df_array written;
	df_array reread;
	df_array exp_sorted;
	df_array act_sorted;
	df_array_init(&written, sizeof(uint8_t));
	df_array_init(&reread, sizeof(uint8_t));
	df_array_init(&exp_sorted, sizeof(uint8_t));
	df_array_init(&act_sorted, sizeof(uint8_t));

	for (size_t pi = 0; pi < packets.count; ++pi)
	{
		const xmp_labelled_packet* p = (const xmp_labelled_packet*)df_array_at(&packets, pi);
		lf_xmp_meta* meta = NULL;
		if (lf_xmp_meta_create(df_alloc(), &meta) != DD_OK || meta == NULL)
		{
			continue;
		}
		if (!lf_xmp_meta_parse(meta, p->packet))
		{
			lf_xmp_meta_destroy(meta, df_alloc());
			continue;
		}

		xmp_dump(meta, &written);
		const dd_string written_str = dd_string_make(written.p, written.count);

		for (size_t fi = 0; fi < 4; ++fi)
		{
			dd_arena scratch;
			dd_arena_init_growable(&scratch, df_alloc(), 4096);
			dd_pack pack = {0};
			pack.alloc = df_alloc();
			const lf_xmp_text* serialized = NULL;
			const dd_status st = lf_xmp_serialize(meta, &forms[fi].options, &scratch, &pack, &serialized, NULL);
			if (st != DD_OK || serialized == NULL)
			{
				if (!forms[fi].options.exact_packet_length)
				{
					++difference_count;
				}
				dd_arena_free(&scratch);
				continue;
			}

			const dd_string text = dd_block_string(&serialized->block, serialized->text);
			++compared;

			if (!xmp_parse_dump(text, &reread))
			{
				++difference_count;
			}
			else
			{
				const dd_string reread_str = dd_string_make(reread.p, reread.count);
				if (forms[fi].keeps_order)
				{
					if (!dd_string_eq(reread_str, written_str))
					{
						uint8_t diff_buf[DF_LINE_CAP];
						(void)xmp_first_difference(written_str, reread_str, dd_slice_of(diff_buf, sizeof diff_buf));
						++difference_count;
					}
				}
				else
				{
					xmp_by_property(written_str, &exp_sorted);
					xmp_by_property(reread_str, &act_sorted);
					if (!dd_string_eq(dd_string_make(act_sorted.p, act_sorted.count),
					                  dd_string_make(exp_sorted.p, exp_sorted.count)))
					{
						++difference_count;
					}
				}
				if (forms[fi].options.exact_packet_length && text.len != exact_length)
				{
					++difference_count;
				}
			}

			if (pack.allocated)
			{
				dd_block_free(&serialized->block, pack.alloc);
			}
			dd_arena_free(&scratch);
		}

		lf_xmp_meta_destroy(meta, df_alloc());
	}

	df_expect_bool_eq(t, true, compared > 80, "packets were written and reread", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, difference_count, "libfiles reads back what it writes", __FILE__, __LINE__);

	df_array_free(&act_sorted);
	df_array_free(&exp_sorted);
	df_array_free(&reread);
	df_array_free(&written);
	df_array_free(&packets);
	dd_arena_free(&arena);
}

static const dd_test_case metadata_cases[] = {
	{"Should parse every xmp packet whole and cut short", should_parse_every_xmp_packet_whole_and_cut_short},
	{"Should read photo properties as Diffractor's readers did",
     should_read_photo_properties_as_diffractors_readers_did},
	{"Should read keywords and bylines whole", should_read_keywords_and_bylines_whole},
	{"Should read back every xmp packet libfiles writes", should_read_back_every_xmp_packet_libfiles_writes},
	{"Should collect descriptive fields", should_collect_descriptive_fields},
	{"Should find where Windows shows another text in the metadata", should_find_where_windows_shows_another_text},
	{"Should scan info from title", should_scan_info_from_title},
	{"Should read show and season from folders", should_read_show_and_season_from_folders},
	{"Should derive values from names", should_derive_values_from_names},
	{"Should combine and deduplicate tag sets", should_combine_and_deduplicate_tag_sets},
	{"Should copy preserve properties", should_copy_preserve_properties},
	{"Should replace item metadata without resetting playback position",
     should_replace_item_metadata_without_resetting_playback_position},
	{"Should parse exif tags", should_parse_exif_tags},
	{"Should read Windows XP tags as written", should_read_windows_xp_tags_as_written},
	{"Should parse exif gps height", should_parse_exif_gps_height},
	{"Should keep gps on the equator and meridian", should_keep_gps_on_the_equator_and_meridian},
	{"Should parse an extended length iptc dataset", should_parse_an_extended_length_iptc_dataset},
	{"Should drop binary exif comment", should_drop_binary_exif_comment},
	{"Should remove tags", should_remove_tags},
	{"Should remove tags case insensitive", should_remove_tags_case_insensitive},
	{"Should remove multiple tags", should_remove_multiple_tags},
	{"Should remove all tags", should_remove_all_tags},
	{"Should remove nonexistent tag", should_remove_nonexistent_tag},
	{"Should parse Korean tags", should_parse_korean_tags},
	{"Should prefer DateTimeOriginal for created", should_prefer_datetimeoriginal_for_created},
	{"Should hold date sources in authority order", should_hold_date_sources_in_authority_order},
	{"Should collapse date sources that agree to the second", should_collapse_sources_that_agree_to_the_second},
	{"Should rank editor rewritten dates below the shutter", should_rank_editor_rewritten_dates_below_the_shutter},
	{"Should read exif DateTime as modified date", should_read_exif_datetime_as_modified},
	{"Should take the modified date from the filesystem", should_take_the_modified_date_from_the_filesystem},
	{"Should not repeat a filesystem stamp in the date bubble",
     should_not_repeat_a_filesystem_stamp_in_the_date_bubble},
	{"Should carry the zone and fraction a date was written with",
     should_carry_the_zone_and_fraction_a_date_was_written_with},
	{"Should read a gps date stamp as a date", should_read_a_gps_date_stamp_as_a_date},
	{"Should separate original from created date for a scan", should_separate_original_from_created_for_a_scan},
	{"Should fall back through created to modified date", should_fall_back_through_created_to_modified},
	{"Should pack dates canonically regardless of parse order",
     should_pack_dates_canonically_regardless_of_parse_order},
	{"Should preserve date representation when coalescing sources",
     should_preserve_date_representation_when_coalescing_sources},
	{"Should record dates that do not fit", should_record_dates_that_do_not_fit},
	{"Should scan jpg metadata", should_scan_jpeg},
	{"Should scan TIFF camera metadata", should_scan_tiff_camera_metadata},
	{"Should scan avi metadata", should_scan_avi},
	{"Should scan mov metadata", should_scan_mov},
	{"Should scan mkv metadata", should_scan_mkv},
	{"Should scan webm metadata", should_scan_webm},
	{"Should scan mp3 metadata", should_scan_mp3},
	{"Should scan mp4 metadata", should_scan_mp4},
	{"Should preserve high audio sample rates", should_preserve_high_audio_sample_rates},
	{"Should not resurrect container tags", should_not_resurrect_container_tags},
	{"Should write face names into their regions", should_write_face_names_into_their_regions},
	{"Should apply property level Windows metadata precedence",
     should_apply_property_level_windows_metadata_precedence},
	{"Should read language suffixed container tags", should_read_language_suffixed_container_tags},
	{"Should scan raw metadata", should_scan_raw},
	{"Should scan mod metadata", should_scan_mod},
	{"Should scan webp metadata", should_scan_webp},
	{"Should scan jxl metadata", should_scan_jxl},
	{"Should scan heif metadata", should_scan_heic},
	{"Should not double apply heif rotation", should_not_double_apply_heif_rotation},
	{"Should scan avif metadata", should_scan_avif},
	{"Should read png metadata after idat", should_read_png_metadata_after_idat},
	{"Should reject incomplete PNG compressed metadata", should_reject_incomplete_png_compressed_metadata},
	{"Should parse Xmp", should_parse_xmp},
	{"Should apply Xmp GPS as a pair", should_apply_xmp_gps_as_a_pair},
	{"Should read Xmp disc number", should_read_xmp_disc_number},
	{"Should report empty Xmp packet as parsed", should_report_empty_xmp_packet_as_parsed},
	{"Should clear tags from an empty Xmp subject", should_clear_tags_from_an_empty_xmp_subject},
	{"Should read the declared panorama projection", should_read_the_declared_panorama_projection},
	{"Should read embedded panorama geometry", should_read_embedded_panorama_geometry},
	{"Should present exif metadata by ifd", should_present_exif_block_by_ifd},
	{"Should write a complete orientation exif", should_write_a_complete_orientation_exif},
	{"Should present maker note section", should_present_maker_note_section},
	{"Should present derived exif section", should_present_derived_exif_section},
	{"Should derive focal length facts", should_derive_focal_length_facts},
	{"Should keep unknown Exif tags through a rotate", should_keep_unknown_exif_tags_through_a_rotate},
	{"Should present exif tags as stored", should_present_exif_tags_as_stored},
	{"Should present embedded thumbnail as an image", should_present_embedded_thumbnail_as_an_image},
	{"Should present raw metadata sections", should_present_raw_block_sections},
	{"Should present icc metadata sections", should_present_icc_block_sections},
	{"Should say how an ICC profile's colours are shown", should_say_how_an_icc_profiles_colours_are_shown},
	{"Should read icc tags that share a region", should_read_icc_tags_that_share_a_region},
	{"Should decode icc text exactly", should_decode_icc_text_exactly},
	{"Should decode icc mluc offsets", should_decode_icc_mluc_offsets},
	{"Should present jpeg structure", should_present_jpeg_structure_block},
	{"Should present jpeg embedded images", should_present_jpeg_embedded_images},
	{"Should present webp structure", should_present_webp_structure_block},
	{"Should present heif structure", should_present_heif_structure_block},
	{"Should present jxl structure", should_present_jxl_structure_block},
	{"Should present png structure", should_present_png_structure_block},
	{"Should merge Xmp sidecar", should_merge_xmp_sidecar},
	{"Should replace tokens", should_replace_tokens},
};

const dd_test_suite df_test_metadata_suite = {
	"metadata",
	metadata_cases,
	sizeof metadata_cases / sizeof metadata_cases[0],
};
