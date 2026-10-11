// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Edit view. Implements a photo's pixel adjustments and comparison, and the lossless trim, sound
// removal and turn of a video or a sound file, copied in its own format or as an MP4.

#ifndef DF_VIEW_EDIT_H
#define DF_VIEW_EDIT_H

#include "av_format.h"
#include "files.h"
#include "model.h"
#include "ui_view.h"

#include "libdesktop/draw/grade.h"
#include "libdesktop/platform/dialogs.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- View operations table ----------------------------------------------------------------------------------- */

/* The Edit view's operations table for DF_VIEW_TYPE_EDIT (ui_view.h). */
extern const df_view_ops df_view_edit_ops;
ui_view* df_edit_panel_view(void);

/* ---- Document detection & correction ------------------------------------------------------------------------- */

typedef struct df_document_detection_result
{
	df_pointd corners[4];
	ld_size extent;
	double confidence;
} df_document_detection_result;

static inline bool df_document_detection_result_valid(const df_document_detection_result* r)
{
	return r != NULL && r->extent.width > 0 && r->extent.height > 0;
}

/* The straighten, perspective and crop that present a detected page upright. Expressed in the same
   controls the user already has, so the image morphs and the crop stays a rectangle they can adjust. */
typedef struct df_document_correction
{
	double straighten;
	double perspective_horizontal;
	double perspective_vertical;
	df_quadd crop;
} df_document_correction;

static inline bool df_document_correction_valid(const df_document_correction* c)
{
	return c != NULL && !df_quadd_is_empty(c->crop);
}

/* Detects a document page in picture, reporting corners in source_extent coordinates. Reads picture (may be NULL).
   Pure computation; safe to call from any thread. */
df_document_detection_result df_detect_document(const df_image* picture, ld_size source_extent);

/* Fits straighten, perspective and crop for the 4 page corners in extent with orientation.
   Pure computation; safe to call from any thread. */
df_document_correction df_fit_document_correction(const df_pointd corners[4], ld_size extent,
                                                  dd_orientation orientation);

/* ---- Auto colour --------------------------------------------------------------------------------------------- */

/* What Auto colour sets the controls to: the tone from the picture's luma histogram, and the white balance
   that brings its near-neutral pixels to grey. */
typedef struct df_auto_color_settings
{
	double brightness;
	double contrast;
	double darks;
	double lights;
	double midtones;
	double vibrance;
	double temperature;
	double tint;
} df_auto_color_settings;

/* Analyzes picture for auto-colour adjustments. Reads picture (may be NULL), writes *out.
   Returns false when the picture has no opaque pixel to measure. Safe to call from any thread. */
bool df_analyze_auto_color(const df_image* picture, df_auto_color_settings* out);

/* ---- Pure load / preview / decision helpers ------------------------------------------------------------------ */

bool df_edit_load_has_source_pixels(const df_file_load_result* loaded);
dd_string df_edit_load_status_text(const df_file_load_result* loaded, bool source_loading);
bool df_should_accept_edit_async_result(size_t current_display_generation, size_t result_display_generation);
bool df_should_accept_edit_preview_result(size_t current_display_generation, size_t result_display_generation,
                                          size_t current_preview_generation, size_t result_preview_generation,
                                          ld_size current_request_dimensions, ld_size result_dimensions);
bool df_should_accept_edit_analysis(size_t current_display_generation, size_t result_display_generation,
                                    size_t current_edit_generation, size_t result_edit_generation);

/* Whether the preview in hand answers the size the view now wants. The decode treats its request as
   a ceiling - it can land a pixel short on one axis, or at the native size of a picture smaller than
   the view - so a preview is judged by the request it answered, never by its own extent. */
bool df_edit_preview_is_current(const df_image* preview, ld_size answered_request, ld_size wanted);

/* Loading a JPEG, PNG or WebP reads only its header, so the preview is the first full decode. One that
   produced nothing is named as a failed load would be: too large when the decode budget refused it. */
df_file_load_failure df_edit_preview_failure(const df_image* preview, const df_file_load_result* loaded,
                                             ld_size request);

/* The load state once the first preview has failed: no pixels to edit, and the reason the status names.
   Returned struct owns nothing (no retained pointers). */
df_file_load_result df_edit_load_without_preview(const df_file_load_result* loaded, df_file_load_failure failure);

/* Computes the crop quad from a pending normalised crop rect when loaded has source pixels.
   Writes *out and returns true on success. */
bool df_edit_pending_crop_for_loaded_photo(bool has_pending_crop, df_rectd pending_crop,
                                           const df_file_load_result* loaded, bool show_rotated, df_quadd* out);

bool df_edit_pixel_controls_visible(bool is_bitmap, bool can_edit_pixels);

/* An adjustment as its entry box shows it, to two places. A quarter turn negates an unset perspective,
   so a value that rounds to zero is shown unsigned rather than as a -0.00 the user never set.
   Writes into out and returns a view of it. */
dd_string df_format_edit_adjustment(double value, dd_slice_u8 out);

/* Where an edited photo is offered to be saved beside its source: "<name>-edit", numbered past names
   taken, in the source's format when Diffractor can write it and as JPEG otherwise - or as AVIF, where `as_avif` says
   a JPEG would lose what the edit holds - never the name of a file already there, such as the camera's own JPEG beside
   a RAW. A video or a sound file is copied in its own format where Edit writes it, and as MP4 where Edit does not.
   Writes into out and returns a view of it. */
dd_string df_edit_save_suggestion(dd_string source, bool (*exists)(void* ctx, dd_string path), void* exists_ctx,
                                  bool as_avif, dd_slice_u8 out);

/* Whether an edited copy of a photo Diffractor does not write is offered as an AVIF rather than a JPEG: a HEIF whose
   edit holds what a JPEG would lose - more than eight bits a channel, an HDR signal, or a gain map. */
bool df_edit_offers_avif(dd_string source, const df_file_load_result* loaded);

/* What a photo saved as `destination` would lose of its range, said as the save asks whether to go on: its HDR, in a
   format that holds none, or its gain map, in one that leaves it out. Empty where the format keeps it, and for a format
   Diffractor does not encode, which is only turned in place or copied whole. `repacks`: a JPEG goes into a JPEG XL
   whole, gain map and all. Writes into out and returns a view of it. */
dd_string df_edit_save_loss(const df_picture_signal* signal, dd_string destination, bool repacks, dd_slice_u8 out);

/* What the Edit panel says of a photo's depth and range: that it is HDR, and edited so; that it is too large to edit
   in HDR; or that it is too large to edit at its full depth. Empty for a photo edited as it is. Static storage. */
dd_string df_edit_photo_note(const df_picture_signal* signal);

/* ---- Histogram ----------------------------------------------------------------------------------------------- */

enum
{
	DF_EDIT_HISTOGRAM_LEVELS = 64
};

/* How many of a picture's pixels fall at each level of red, green and blue: the Edit panel's histogram of a photo as
   its colour is edited. */
typedef struct df_edit_histogram
{
	uint32_t counts[3][DF_EDIT_HISTOGRAM_LEVELS];
	uint32_t samples;
} df_edit_histogram;

/* One sampled RGB pixel (0..1) for histogram counting. */
typedef struct df_edit_rgb_sample
{
	float c[3];
} df_edit_rgb_sample;

typedef struct df_edit_rgb_sample_view
{
	const df_edit_rgb_sample* p;
	size_t len;
} df_edit_rgb_sample_view;

/* The fullest level of any channel short of black and white, where clipped pixels pile up: what the panel scales
   the histogram to. */
uint32_t df_edit_histogram_peak(const df_edit_histogram* h);

/* Red, green and blue from 0 to 1 of about `most` of a packed or sixteen-bit picture's pixels, spread over all of it
   and leaving out any wholly transparent, a byte's channel read as somewhere within the step it was rounded to: what
   the histogram counts, graded again as the colour changes. Appends df_edit_rgb_sample records to out (initialized
   with stride sizeof(df_edit_rgb_sample)). Any thread. */
dd_status df_edit_histogram_samples(const df_image* surface, int32_t most, df_array* out);

/* The samples counted as `grade` - the colour the preview is drawn with - leaves them, or as they are when grade is
   NULL. Any thread. */
df_edit_histogram df_count_edit_histogram(df_edit_rgb_sample_view samples, const draw_transform* grade);

/* The handles under the histogram, one each for the darks, the midtones and the lights: where one stands, 0 to 1 across
   the histogram, for its slider's value - the point of the tone curve that slider moves, a fifth, a half or four fifths
   along, moved as far as the curve moves it, a tenth at most - and the value a handle dragged to a place sets. */
double df_edit_tone_handle_position(int32_t handle, double value);
double df_edit_tone_handle_value(int32_t handle, double position);

/* What Save As offers a copy of a video or a sound file: its own format where Edit writes it, under each of its
   extensions, the source's first, and MP4 where `offers_mp4` says an MP4 copy can be made. Returns the number of
   filters written into out (0..2); pattern_bufs holds the pattern strings referenced by out[i].patterns. */
size_t df_edit_save_filters(dd_string source, bool offers_mp4, pf_file_filter out[2], char pattern_bufs[2][128]);

/* A trim point as the panel shows it: minutes, seconds and a tenth, with hours once there are any.
   Writes into out and returns a view of it. */
dd_string df_format_trim_time(double seconds, dd_slice_u8 out);

/* What a repairing copy says once it is saved: that the file was damaged, the parts it left out, and where it ends
   when it could be read no further - an ended_at that is negative says it read to the end.
   Writes into out and returns a view of it. */
dd_string df_edit_repair_report(int32_t skipped, double ended_at, dd_slice_u8 out);

typedef struct df_edit_preview_render_decision
{
	bool draw_texture;
	bool show_loading;
	bool crop_interactive;
} df_edit_preview_render_decision;

df_edit_preview_render_decision df_decide_edit_preview_render(bool has_texture, bool has_current_preview,
                                                              bool has_loading_status);

typedef struct df_edit_request_coalescing_decision
{
	bool start_now;
	bool remember_latest;
} df_edit_request_coalescing_decision;

df_edit_request_coalescing_decision df_decide_edit_request_coalescing(bool request_in_flight);
bool df_should_start_edit_follow_up_request(bool has_latest_request);

/* The track's x where the before-and-after handle rests: clear of the picture's left edge where the view has room,
   else as far left as the view shows the whole handle. */
int32_t df_edit_compare_rest_x(int32_t picture_left, int32_t knob_diameter, int32_t margin, int32_t edge_gap);

/* Builds a small preview thumbnail surface with edits applied. Caller owns the returned df_image* and must release
   with df_image_release. Returns NULL on invalid input or failure. Any thread. */
const df_image* df_edit_build_preview_surface(const df_image* source, ld_size loaded_dimensions,
                                              const df_image_edits* edits);

/* ---- Edit view commands & state queries (UI thread) ---------------------------------------------------------- */

void df_edit_view_save_current(void);
void df_edit_view_save_and_close(void);
void df_edit_view_save_and_next(bool forward);
void df_edit_view_save_as(void);
void df_edit_view_rotate_anticlockwise(void);
void df_edit_view_rotate_clockwise(void);
void df_edit_view_rotate_reset(void);
void df_edit_view_color_reset(void);
void df_edit_view_auto_color(void);
void df_edit_view_auto_straighten(void);
void df_edit_view_auto_document(void);
void df_edit_view_toggle_preview(void);
bool df_edit_view_has_changes(void);
void df_edit_view_select_item(const df_item* item);
void df_edit_view_options_changed(void);
bool df_edit_view_is_photo(void);
bool df_edit_view_can_edit_pixels(void);
bool df_edit_view_edits_av(void);
void df_edit_view_media_changed(bool frame);
bool df_edit_view_can_undo_av(void);
bool df_edit_view_undo_av(void);
void df_edit_view_trim(double start, double end);
void df_edit_view_trim_drag(bool active);
void df_edit_view_trim_start_here(void);
void df_edit_view_trim_end_here(void);
void df_edit_view_trim_clear(void);
void df_edit_view_set_av_plan_for_tests(const df_av_edit_plan* plan);
struct df_av_edits df_edit_view_av_draft(void);
bool df_edit_view_preview_mode(void);
void df_edit_view_reset(void);
const df_edit_histogram* df_edit_view_histogram(void);
float df_edit_view_compare_position(void);
bool df_edit_view_av_plan_pending(void);
const df_av_edit_plan* df_edit_view_av_plan(void);
void df_edit_view_remove_sound(bool remove);
uint32_t df_edit_view_histogram_id_for_tests(void);
ui_canvas_state* df_edit_view_histogram_canvas_for_tests(void);
uint32_t df_edit_view_canvas_id_for_tests(void);
ui_canvas_state* df_edit_view_canvas_for_tests(void);
ld_rect df_edit_view_compare_handle_for_tests(void);
void df_edit_view_settle_compare_for_tests(void);
void df_edit_view_post_save_selection_for_tests(dd_view_u8 payload);
void df_edit_view_set_brightness_for_tests(double v);
void df_edit_view_set_straighten_for_tests(double v);
uint32_t df_edit_view_brightness_edit_id_for_tests(void);
const char* df_edit_view_brightness_text_for_tests(void);
double df_edit_view_brightness_for_tests(void);
df_quadd df_edit_view_crop_for_tests(void);
df_rectd df_edit_view_crop_bounds_for_tests(void);
double df_edit_view_darks_for_tests(void);
double df_edit_view_edits_darks_for_tests(void);

#ifdef __cplusplus
}
#endif

#endif
