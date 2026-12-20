// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Codec adapter declarations for HEIF/AVIF, JPEG XL, and camera raw files (files_heif.c, files_jxl.c,
// files_raw.c). Kept in its own header, apart from files.h.

#ifndef DF_FILES_CODECS_H
#define DF_FILES_CODECS_H

#include "files.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Consumes the decoded image reference and returns the original or a fitted replacement. */
df_image* df_files_fit_owned(df_files* self, df_image* decoded, ld_size ceiling);

/* ---- HEIF / AVIF (files_heif.c) ------------------------------------------------------------------------------ */

/* Registers FFmpeg's HEVC decoder plugin with libheif once and returns "ffmpeg", or NULL if libheif refused it.
   Thread-safe. */
const char* df_heif_hevc_decoder_id(void);

/* Returns the registered decoder plugin id libheif chose for the primary image in reader, or NULL. Reads reader. */
const char* df_heif_primary_decoder_id(const dd_file_reader* reader);

/* Scans a HEIF/AVIF stream through libfiles, decoding its thumbnail item when want_thumbnail is true.
   Returned df_file_scan_result owns any retained blocks/surfaces; caller frees with df_file_scan_result_free. */
df_file_scan_result df_scan_heif_libfiles(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                          df_files* decoder);

/* Decodes a HEIF/AVIF image from data. With edit non-NULL, requests 16-bit and HDR signal when within the decode
   budget and writes edit->tone_mapped / edit->hdr / edit->narrowed. diagnostic may be NULL. Returns a df_image with
   refs 1 (caller releases with df_image_release), or NULL on failure/budget refusal. */
df_image* df_load_heif(dd_view_u8 data, df_load_diagnostic* diagnostic, df_picture_signal* edit, bool map_to_srgb);

/* Probes for or decodes a HEIF/AVIF gain map from data. With probe true, returns true if found without allocating
   pixels (out may be NULL). With probe false, writes *out (out->pixels has refs 1; caller releases with
   df_image_release) and returns true on success. */
bool df_load_heif_gain_map(dd_view_u8 data, bool probe, df_gain_map_surface* out);

/* Returns the unpublished gain-map image with refs 1; writes metadata only on success. */
df_image* df_load_heif_gain_map_owned(dd_view_u8 data, lf_gain_map_metadata* metadata);

/* Encodes surface_in as AVIF with metadata and params. When orientation_override != DD_ORIENTATION_NONE, it overrides
   surface_in->orientation. Returns an encoded image (caller releases with df_encoded_image_release), or NULL. */
df_encoded_image* df_save_avif(const df_image* surface_in, const lf_embedded_metadata* metadata,
                               const df_file_encode_params* params, dd_orientation orientation_override,
                               dd_error* error);

/* ---- JPEG XL (files_jxl.c) ----------------------------------------------------------------------------------- */

/* Scans a JPEG XL stream through libfiles. Caller frees result with df_file_scan_result_free. */
df_file_scan_result df_scan_jxl_libfiles(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                         df_files* decoder);

/* Decodes a JPEG XL image from data. With edit non-NULL, requests 16-bit and HDR signal when within the decode budget.
   diagnostic may be NULL. Returns a df_image with refs 1 (caller releases with df_image_release), or NULL. */
df_image* df_load_jxl(dd_view_u8 data, df_load_diagnostic* diagnostic, df_picture_signal* edit);

/* Encodes surface_in as JPEG XL with metadata and params. When orientation_override != DD_ORIENTATION_NONE, it overrides
   surface_in->orientation. Returns an encoded image (caller releases with df_encoded_image_release), or NULL. */
df_encoded_image* df_save_jxl(const df_image* surface_in, const lf_embedded_metadata* metadata,
                              const df_file_encode_params* params, dd_orientation orientation_override,
                              dd_error* error);

/* ---- Camera raw (files_raw.c) -------------------------------------------------------------------------------- */

/* Loads a camera raw file at path: its largest embedded preview if can_load_preview, or developed raw data (at 16 bits
   when wide is true and within the decode budget). Caller frees result with df_file_load_result_free. */
df_file_load_result df_load_raw(dd_string path, bool can_load_preview, bool wide);

/* Scans a camera raw file at path via LibRaw, optionally loading a thumbnail scaled to max_thumb and reading an XMP
   sidecar named xmp_sidecar. Caller frees result with df_file_scan_result_free. */
df_file_scan_result df_files_scan_raw(dd_string path, dd_string xmp_sidecar, bool load_thumb, ld_size max_thumb,
                                      lf_scan_intent intent);

#ifdef __cplusplus
}
#endif

#endif
