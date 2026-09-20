// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The metadata blocks a file carries - EXIF, IPTC, XMP and ICC profiles - which libfiles reads,
// writes and lists: the EXIF written with a re-encoded or turned image, the edits Diffractor makes
// written into XMP packets in files and sidecars, and each block listed for the verbose pane. What an
// item takes from a block is libfiles' one table, which apply_properties maps onto the item.

#ifndef DF_METADATA_H
#define DF_METADATA_H

#include "df_base.h"
#include "model_property.h"
#include "util_interfaces.h"

#include "libfiles/xmp.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_metadata_edits;

/* ---- EXIF orientation block ---------------------------------------------------------------------------------- */

/* Minimal 26-byte little-endian TIFF stream carrying only IFD0 Orientation. */
typedef struct df_orientation_exif
{
	uint8_t bytes[26];
} df_orientation_exif;

static inline df_orientation_exif df_make_orientation_exif(dd_orientation orientation)
{
	/* One IFD and nothing after it. The block used to link an empty IFD1 whose next-IFD offset was
	   cut to two of its four bytes, so every reader following the chain read past the end of it. */
	df_orientation_exif block = {{
		0x49, 0x49, 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00,                                         /* ifd0 offset */
		0x01, 0x00,                                                                             /* ifd0 entrycount */
		0x12, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, (uint8_t)orientation, 0x00, 0x00, 0x00, /* orientation */
		0x00, 0x00, 0x00, 0x00                                                                  /* no next ifd */
	}};
	return block;
}

/* ---- Rationals ----------------------------------------------------------------------------------------------- */

typedef struct df_urational32
{
	uint32_t numerator;
	uint32_t denominator;
} df_urational32;

typedef struct df_srational32
{
	int32_t numerator;
	int32_t denominator;
} df_srational32;

static inline df_urational32 df_urational32_make(uint32_t n, uint32_t d)
{
	df_urational32 r;
	r.numerator = n;
	r.denominator = d;
	return r;
}

static inline df_srational32 df_srational32_make(int32_t n, int32_t d)
{
	df_srational32 r;
	r.numerator = n;
	r.denominator = d;
	return r;
}

static inline bool df_urational32_eq(df_urational32 a, df_urational32 b)
{
	return a.numerator == b.numerator && a.denominator == b.denominator;
}

static inline bool df_srational32_eq(df_srational32 a, df_srational32 b)
{
	return a.numerator == b.numerator && a.denominator == b.denominator;
}

static inline double df_urational32_to_real(df_urational32 r)
{
	if (r.denominator == 0)
	{
		return 0.0;
	}
	return (double)r.numerator / (double)r.denominator;
}

static inline double df_srational32_to_real(df_srational32 r)
{
	if (r.denominator == 0)
	{
		return 0.0;
	}
	return (double)r.numerator / (double)r.denominator;
}

static inline bool df_urational32_is_empty(df_urational32 r)
{
	return r.numerator == 0 || r.denominator == 0;
}

static inline bool df_srational32_is_empty(df_srational32 r)
{
	return r.numerator == 0 || r.denominator == 0;
}

static inline int64_t df_urational32_to_int64(df_urational32 r)
{
	int64_t i = (int64_t)r.numerator;
	i <<= 32;
	i |= (int64_t)r.denominator;
	return i;
}

static inline int64_t df_srational32_to_int64(df_srational32 r)
{
	int64_t i = (int64_t)(uint32_t)r.numerator;
	i <<= 32;
	i |= (int64_t)(uint32_t)r.denominator;
	return i;
}

/* ---- EXIF metadata ------------------------------------------------------------------------------------------- */

/* The orientation an EXIF block gives, or DD_ORIENTATION_TOP_LEFT when it gives none: libfiles' one rule. */
dd_orientation df_metadata_exif_orientation(dd_view_u8 cs);

/* The verbose pane's rows: each directory's entries named and rendered, the maker note decoded, the facts derived from
   them and the thumbnail, through libfiles' listing. Appends rows into out (caller initializes/frees out). */
dd_status df_metadata_exif_to_info(dd_view_u8 data, df_metadata_kv_list* out, dd_error* error);

/* A losslessly turned picture's block, from its "Exif" signature: the orientation upright and the dimensions those
   given, set where the block holds them, and every other byte as it was. Writes uint8_t bytes into out (an initialized
   df_array of uint8_t). */
dd_status df_metadata_exif_fix_dims(dd_view_u8 cs, int32_t image_width, int32_t image_height, df_array* out);

/* A fresh EXIF block, from its "Exif" signature, for a picture whose file carries none: libfiles writes it as libexif
   wrote it. Writes uint8_t bytes into out (an initialized df_array of uint8_t). */
dd_status df_metadata_exif_make(const df_item_metadata* md, df_array* out, dd_error* error);

/* ---- IPTC metadata ------------------------------------------------------------------------------------------- */

/* Lists IPTC datasets into out (caller initializes/frees out). */
dd_status df_metadata_iptc_to_info(dd_view_u8 cs, df_metadata_kv_list* out, dd_error* error);

/* ---- XMP metadata -------------------------------------------------------------------------------------------- */

typedef struct df_xmp_update_result
{
	bool success;
	char xmp_path[DF_PATH_CAP];
} df_xmp_update_result;

/* Applies edits (including face name edits) to an XMP packet. Writes meta; returns DD_OK or an error if the packet
   refused an edit or face regions are stale. */
dd_status df_metadata_edits_apply(const struct df_metadata_edits* edits, lf_xmp_meta* meta, dd_error* error);

/* Resolves the sidecar XMP path for src_path (using xmp_name if non-empty, else src_path with ".xmp" extension).
   Writes into out and returns a view of it. */
dd_string df_probe_xmp_path(dd_string src_path, dd_string xmp_name, dd_slice_u8 out);

/* What a sidecar at path states, onto pd, read by libfiles' one table: each property the packet states replaces pd's. */
dd_status df_metadata_xmp_parse(df_item_metadata* pd, dd_string path, dd_error* error);

/* Which patch of the sphere a panorama declares it holds. An undeclared or contradictory crop comes back invalid. */
df_panorama_geometry df_metadata_xmp_panorama(dd_string path);

/* Whether a file's metadata is read from and written to its sidecar rather than the file. */
bool df_metadata_xmp_sidecar_holds_metadata(dd_string path, dd_string xmp_name);

/* Updates embedded or sidecar XMP metadata. When has_src_in_sidecar is true, uses src_in_sidecar instead of probing
   again. packet_for may be empty. Writes *out on success. */
dd_status df_metadata_xmp_update(dd_string update_path, dd_string src_path, const struct df_metadata_edits* edits,
                                 dd_string src_xmp_name, dd_string dst_xmp_path, bool has_src_in_sidecar,
                                 bool src_in_sidecar, dd_string packet_for, df_xmp_update_result* out, dd_error* error);

/* Builds the serialized XMP packet for a file about to be encoded at dst_path. Writes uint8_t bytes into out (an
   initialized df_array of uint8_t; empty if the packet holds nothing). */
dd_status df_metadata_xmp_encoded_packet(dd_string src_path, dd_string dst_path, const struct df_metadata_edits* edits,
                                         dd_string src_xmp_name, df_array* out, dd_error* error);

/* Stages a metadata-only edit at stage_path when the format supports libfiles updates. Sets *handled to true if staged
   (writing *out), or false with nothing written for any other file. */
dd_status df_metadata_xmp_stage_update(dd_string stage_path, dd_string src_path, const struct df_metadata_edits* edits,
                                       dd_string src_xmp_name, bool* handled, df_xmp_update_result* out,
                                       dd_error* error);

/* Patches a metadata-only edit into path in place when it fits. Sets *patched to true if patched, or false with nothing
   written when it does not fit or uses a sidecar. */
dd_status df_metadata_xmp_patch(dd_string path, const struct df_metadata_edits* edits, dd_string src_xmp_name,
                                bool* patched, dd_error* error);

/* Whether libfiles writes a packet into path, by what the file holds. */
bool df_metadata_xmp_can_store_packet(dd_string path);

/* Applies edits to the XMP packet text in buffer and writes the serialized UTF-8 bytes into out (an initialized
   df_array of uint8_t). */
dd_status df_metadata_xmp_update_buffer(dd_string buffer, const struct df_metadata_edits* edits, df_array* out,
                                        dd_error* error);

/* Lists an XMP packet's properties into out (caller initializes/frees out). parsed (may be NULL) is false only when
   the packet could not be read; a valid empty packet sets *parsed = true. */
dd_status df_metadata_xmp_to_info(dd_view_u8 xmp, df_metadata_kv_list* out, bool* parsed, dd_error* error);

/* Test hooks. */
void df_metadata_xmp_set_test_raw_source_xmp(dd_string path, dd_view_u8 xmp);
void df_metadata_xmp_set_test_update_failure_sequence(dd_view_i32 actions);

/* ---- ICC colour profiles ------------------------------------------------------------------------------------- */

/* Lists an ICC profile into out (caller initializes/frees out), ending its summary with how Diffractor shows its
   colours (or HDR description when hdr is true). */
dd_status df_metadata_icc_to_info(dd_view_u8 data, bool hdr, df_metadata_kv_list* out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
