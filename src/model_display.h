// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What one opened display shows: the item or items on screen, their textures and decoders,
// the player session, zoom and panorama views, comparison, and the subtitles and media controls drawn
// over them. Split from model.h so the many files that only need view_state do not compile the audio and
// video headers this depends on.

#ifndef DF_MODEL_DISPLAY_H
#define DF_MODEL_DISPLAY_H

#include "av_format.h"
#include "av_player.h"
#include "av_sid.h"
#include "av_tracker.h"
#include "files_c64.h"
#include "lib64/host/session.h"
#include "model.h"
#include "model_document.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct df_sid_monitor_motion;
struct df_tracker_monitor_motion;

enum
{
	DF_DISPLAY_MAX_SURFACES = 24,
	DF_DISPLAY_MAX_TABLE_CHOICES = 8
};

typedef struct df_display_table_choice
{
	char name[DF_SHORT_TEXT_CAP];
	df_array sizes; /* double */
	int32_t sort_column;
	bool ascending;
} df_display_table_choice;

typedef struct df_zoom_layout_state
{
	ld_sizef source_extent;
	ld_sizef viewport_extent;
	ld_pointf viewport_origin;
	ld_pointf pending_source_anchor;
	ld_pointf pending_client_anchor;
	bool pending_reanchor;
} df_zoom_layout_state;

typedef struct df_subtitle_texture_entry
{
	const df_image* surface; /* retained */
	draw_texture_ref tex;
} df_subtitle_texture_entry;

typedef struct df_display_state
{
	df_shared shared; /* kind DF_SHARED_DISPLAY_STATE */
	df_common_display_state* common;

	bool comparing;
	df_comparison_zoom_state comparison_zoom;

	df_av_session* session; /* retained */
	/* Bumped whenever the session is torn down or superseded. An open that completes after a bump has
	   lost the display and must close what it was handed, not publish it. UI thread only. */
	uint32_t av_generation;
	/* The position a display with no session draws at; see df_display_state_playback_position. */
	bool has_position_override;
	double position_override;

	df_array selected_item_data; /* uint8_t */
	df_document_state document;
	bool has_document;
	df_array archive_items; /* df_archive_item */
	bool archive_loaded;
	/* The Commodore 64 file an archive is shown as, its bytes in selected_item_data; NONE shows the archive's listing. */
	df_c64_media c64_media;
	uint64_t c64_member;        /* the listing's row the user opened; 0 when the archive stands for its only one */
	uint64_t c64_failed_member; /* the row that could not be opened */
	uint32_t c64_request;       /* counts the changes, so that only the last request's answer is taken */
	char c64_name[DF_NAME_CAP];
	bool c64_unlisted; /* a Commodore file lib64 cannot list, shown as its bytes */
	dd_status preview_status;
	uint64_t preview_size;
	uint32_t preview_mode;
	bool preview_wrap;
	struct txt_buffer* preview_buffer;
	double preview_offset_x;
	double preview_offset_y;
	char preview_find[256];
	int32_t disk_first_row;
	int32_t disk_selection;
	df_display_table_choice table_choices[DF_DISPLAY_MAX_TABLE_CHOICES];
	size_t table_choice_count;

	df_av_media_info player_media_info;
	bool full_metadata_loaded;
	bool media_info_scanned;
	int64_t media_info_version;
	uint32_t media_info_generation;

	bool av_open_failed;

	df_texture_state* selected_texture1; /* retained */
	df_texture_state* selected_texture2; /* retained */

	uint64_t item1_key;
	uint64_t item2_key;

	int32_t scrubber_width;
	int32_t hover_scrubber_pos;
	int32_t time_width;
	double photo_shown_seconds; /* how long a slideshow has shown the photo */
	double photo_shown_at;      /* when that was last counted; 0 before the first */
	bool media_end_handled;

	draw_pixel_difference pixel_difference;
	int32_t last_scrubber_pos;
	int32_t last_duration;
	int32_t last_seconds;

	char duration[DF_SHORT_TEXT_CAP];
	char time[DF_SHORT_TEXT_CAP];

	double trim_start;
	double trim_end;
	bool trim_handles;
	bool mute_preview;

	const df_image* hover_surface; /* retained */
	int32_t seek_preview_wanted;   /* percentage plus one; 0 means no request */
	bool seek_preview_pending;
	double compare_video_duration[2];

	df_av_visualizer_frame audio_vis_frame;
	ld_point audio_element_offset;
	ld_rect audio_element_bounds;
	float audio_element_alpha;

	df_av_visualizer_frame other_audio_vis_frame;
	ld_point other_audio_element_offset;
	float other_audio_element_alpha;

	ld_rect present_bounds;
	bool present_whole;
	ld_rect invalid_bounds;
	bool invalid_whole;
	ld_rect scrubber_bounds;

	df_av_sid_render* sid; /* retained */
	int32_t sid_song;
	c64_sid_voice_mix sid_mix;
	struct df_sid_monitor_motion* sid_motion;
	ld_rect sid_monitor_bounds;
	struct df_sid_monitor_motion* other_sid_motion;

	df_tracker_tune_render* tracker; /* retained */
	df_tracker_channel_mix tracker_mix;
	double tracker_drawn_time;
	double tracker_drawn_position;
	uint64_t tracker_drawn_revision;
	ld_rect tracker_panel_bounds;
	struct df_tracker_monitor_motion* tracker_motion;
	bool tracker_follow;
	int32_t tracker_top_row;
	int32_t tracker_first_channel;

	c64_session* c64;
	c64_host_keys c64_keyboard;
	uint64_t c64_generation;

	bool has_subtitle_choice;
	df_subtitle_choice subtitle_choice;
	df_array subtitle_textures; /* df_subtitle_texture_entry */
	uint64_t subtitles_drawn_key;
	uint64_t subtitles_requested_key;

	int32_t overlay_top;
	int32_t other_overlay_top;

	int32_t compare_hover_loc;
	int32_t compare_video_pos;
	bool compare_video_pending;
	bool compare_video_synced;
	ld_size compare_pane_extents[2];
	bool temporary_zoom;
	uint64_t zoom_activity_generation;
	double zoom_activity_time;
	ld_rect compare_control_bounds;
	ld_rect compare_bounds;
	ld_rect compare_limits;
	ld_rect compare_video_control_bounds;
	ld_rect compare_video_scrubber_bounds;
	ld_rect pane_marker_bounds[2];
	bool can_compare;
	bool is_compare_video;
	bool comparison_eligible;
	bool is_one;
	bool is_two;
	bool is_multi;
	bool can_zoom;

	df_zoom_layout_state zoom_layouts[2];
	df_zoom_layout_state other_zoom_layout;

	dd_string panorama_read_path; /* interned */
	ld_size panorama_read_source;
	int64_t panorama_read_modified;

	df_array surfaces;            /* const df_image* (retained) */
	df_array collage_source_keys; /* uint64_t */
	df_array textures;            /* draw_texture_ref */
	size_t selection_item_count;
	ld_point media_offset;

	float loading_alpha;
	float loading_alpha_target;
} df_display_state;

/* Creates a display_state (refs 1). Caller releases with df_display_state_release. UI thread. */
df_display_state* df_display_state_create(df_common_display_state* common);
df_display_state* df_display_state_create_in(const dd_allocator* alloc, df_common_display_state* common);
const df_display_state* df_display_state_retain(const df_display_state* self);
void df_display_state_release(const df_display_state* self);
/* Takes the collage's textures (textures) out of the run's texture table and empties the list: when its pictures change,
   when it goes, and when graphics are freed. UI thread. */
void df_display_free_collage_textures(df_display_state* self);

/* Returns the application's single static media_preview_state instance (used on DF_QUEUE_MEDIA_PREVIEW). */
df_media_preview_state* df_media_preview_instance(void);

/* Preview work on DF_QUEUE_MEDIA_PREVIEW takes the epoch when it is queued. Closing the view supersedes it
   (df_media_preview_supersede, UI thread), and work superseded, or run while file handles are detached, skips its
   decode but still reports back, so the flags its caller set clear and what it holds is freed. Any thread. */
uint32_t df_media_preview_epoch(void);
void df_media_preview_supersede(void);
bool df_media_preview_superseded(uint32_t epoch);

void df_display_state_populate(df_display_state* self, df_view_state* state);

static inline bool df_display_state_is_one(const df_display_state* self)
{
	return self != NULL && self->is_one;
}

static inline bool df_display_state_is_two(const df_display_state* self)
{
	return self != NULL && self->is_two;
}

static inline bool df_display_state_is_comparison(const df_display_state* self)
{
	return self != NULL && self->is_two && self->comparison_eligible;
}

static inline bool df_display_state_is_multi(const df_display_state* self)
{
	return self != NULL && self->is_multi;
}

static inline bool df_display_state_player_has_video(const df_display_state* self)
{
	return self != NULL && self->player_media_info.has_video;
}

static inline bool df_display_state_can_play_media(const df_display_state* self)
{
	return self != NULL && (self->player_media_info.has_video || self->player_media_info.has_audio) &&
	       self->session != NULL;
}

static inline bool df_display_state_is_playing_media(const df_display_state* self)
{
	return self != NULL && (self->player_media_info.has_video || self->player_media_info.has_audio) &&
	       self->session != NULL && df_av_session_is_playing(self->session);
}

static inline bool df_display_state_is_slideshow(const df_display_state* self)
{
	return self != NULL && self->common != NULL && self->common->is_slideshow;
}

static inline bool df_display_state_is_playing(const df_display_state* self)
{
	return df_display_state_is_slideshow(self) || df_display_state_is_playing_media(self);
}

static inline bool df_display_state_is_playing_slideshow(const df_display_state* self)
{
	return df_display_state_is_slideshow(self) && (self->session == NULL || !df_av_session_is_playing(self->session));
}

static inline double df_display_state_playback_position(const df_display_state* self, double time_now)
{
	if (self == NULL)
	{
		return 0.0;
	}
	if (self->has_position_override)
	{
		return self->position_override;
	}
	return self->session != NULL ? df_av_session_pos(self->session, time_now) : 0.0;
}

static inline double df_display_state_media_start(const df_display_state* self)
{
	return self != NULL ? self->player_media_info.start : 0.0;
}

double df_display_state_media_end(const df_display_state* self);
bool df_display_state_sid_has_ended(const df_display_state* self, double time_now);
bool df_display_state_can_seek_steps(const df_display_state* self);
double df_display_state_seek_steps_target(const df_display_state* self, int32_t steps, double time_now);
bool df_display_state_is_running_c64(const df_display_state* self);
void df_display_state_stop_slideshow(df_display_state* self);
bool df_display_state_display_item_has_trait(const df_display_state* self, const df_view_state* state,
                                             df_file_traits t);
int32_t df_display_state_slideshow_pos(const df_display_state* self);
void df_display_state_update_scrubber(df_display_state* self, bool controls_shown);
bool df_display_state_step(df_display_state* self, float part);

ld_size df_display_state_compare_preview_max_dim(ld_size pane_extent, dd_orientation orientation, bool show_rotated);
void df_display_state_layout_compare_panes(df_display_state* self, const df_view_state* state, ld_rect bounds);
/* Lays the selected pictures out as a viewer shows them - oriented, in the viewer's pixels (port), side by side for a
   comparison with gap pixels between them, in zoom zs or, while full, at their full size as a press inspects them - and
   gives each picture its destination, from which the size it is decoded at follows. */
void df_display_state_layout_pictures(df_display_state* self, const df_view_state* state, const df_zoom_view_state* zs,
                                      ld_sizef port, float gap, bool full, draw_textures* textures);
void df_display_state_load_compare_preview(df_display_state* self, const df_view_state* state,
                                           int32_t elapsed_numerator, int32_t elapsed_denominator);
void df_display_state_compare_video_time(const df_display_state* self, const df_view_state* state, dd_slice_u8 out);
void df_display_state_compare_video_durations(const df_display_state* self, const df_view_state* state,
                                              double durations[2]);
typedef void df_seek_preview_fn(void* ctx);
void df_display_state_load_seek_preview(df_display_state* self, const df_view_state* state, int32_t percent,
                                        df_seek_preview_fn* fn, void* ctx);

void df_display_state_update_av_session(df_display_state* self, const df_view_state* state, df_av_session* ses);
bool df_display_state_publish_av_session(df_display_state* self, df_av_session* ses, uint32_t generation);
void df_display_state_load_selected_item_data(df_display_state* self, const df_view_state* state);

/* Shows the archive on display as the C64 file in data, which is moved out. UI thread. */
void df_display_state_set_archive_c64(df_display_state* self, df_array* data, df_c64_media media, uint64_t member,
                                      dd_string name);
/* Opens the C64 file that a row of the archive's listing is; false when it is none. UI thread. */
bool df_display_state_open_archive_member(df_display_state* self, const df_view_state* state, uint64_t key);
/* Returns from the C64 file opened that way to the archive's listing. UI thread. */
void df_display_state_close_archive_member(df_display_state* self);
void df_display_state_load_xmp_sidecar(df_display_state* self, const df_view_state* state);
void df_display_state_scan_media_info(df_display_state* self, const df_view_state* state);
void df_display_state_refresh_media_info(df_display_state* self, const df_view_state* state);
void df_display_state_calc_pixel_difference(df_display_state* self);

df_render_valid df_display_state_update_for_present(df_display_state* self, df_view_state* state, double time_now);
void df_display_state_draw_subtitles(df_display_state* self, draw_recorder* dc, draw_textures* textures,
                                     ld_rect picture, double time_now, float scale_factor);

/* ---- Zoom and panorama controls on display_state ------------------------------------------------------------- */

static inline df_zoom_pane df_display_state_active_zoom_pane(const df_display_state* self)
{
	return self->is_two ? self->comparison_zoom.active : DF_ZOOM_PANE_PRIMARY;
}

static inline const df_zoom_view_state* df_display_state_current_zoom_state(const df_display_state* self)
{
	return self->is_two ? (self->comparison_zoom.active == DF_ZOOM_PANE_PRIMARY ? &self->comparison_zoom.primary
	                                                                            : &self->comparison_zoom.secondary)
	                    : &self->common->zoom;
}

bool df_display_state_is_zoom_mode(const df_display_state* self);
bool df_display_state_zoom(const df_display_state* self);
void df_display_state_set_zoom(df_display_state* self, bool zoom);
void df_display_state_toggle_zoom(df_display_state* self);
void df_display_state_toggle_zoom_fit(df_display_state* self);
double df_display_state_zoom_fit_scale(const df_display_state* self, df_zoom_pane pane);
int32_t df_display_state_zoom_scale_percent(const df_display_state* self);
void df_display_state_zoom_layout(df_display_state* self, ld_sizef source, ld_sizef viewport, ld_pointf origin,
                                  df_zoom_pane pane);

bool df_display_state_declares_equirectangular(const df_display_state* self, const df_view_state* state);
bool df_display_state_panorama_projects(const df_display_state* self, const df_view_state* state);
/* Whether the display's panorama shows through the sphere: while a zoom is kept on a picture that projects. Fitted, and
   while a press inspects it, it shows flat. */
bool df_display_state_is_panorama_projected(const df_display_state* self, const df_view_state* state);
df_panorama_request df_display_state_panorama_draw_request(const df_display_state* self, const df_view_state* state);
void df_display_state_panorama_item(df_display_state* self, dd_string path, ld_size source, int64_t modified);
void df_display_state_panorama_geometry(df_display_state* self, dd_string path, const df_panorama_geometry* declared,
                                        ld_size source, int64_t modified);

struct df_item;
const struct df_item* df_display_state_item1(const df_display_state* self);
bool df_display_state_can_place_faces(const df_display_state* self);
double df_display_state_media_pos(const df_display_state* self);
bool df_display_state_can_zoom(const df_display_state* self);
ld_rectf df_display_state_other_shown_source(const df_display_state* self);
/* Lays the pictures the other screen shows out as its viewer shows them - oriented, in its pixels (port), side by side
   for a comparison with gap pixels between them, in its own zoom oz or, while full, at their full size as a press
   inspects them - and decodes each for the screen, or for as large as it is magnified there. */
void df_display_state_layout_other_screen(df_display_state* self, df_zoom_view_state* oz, ld_sizef port, float gap,
                                          bool full, draw_textures* textures);
double df_display_state_other_zoom_fit_scale(const df_display_state* self);
bool df_display_state_other_screen_zooms(const df_display_state* self);
int32_t df_display_state_other_zoom_percent(const df_display_state* self);
bool df_display_state_other_zoom_magnified(const df_display_state* self);
/* Centres the other screen's zoom, or the window's, on center - fractions of the oriented picture - as near it as the
   picture's edges let it, at the zoom it shows now: the navigator's thumbnail, pressed. */
void df_display_state_other_zoom_center(df_display_state* self, df_pointd center);
void df_display_state_zoom_center(df_display_state* self, df_pointd center);
/* A declared equirectangular panorama shown flat goes into the sphere, and one in the sphere comes out flat at 100%. */
void df_display_state_toggle_panorama_projection(df_display_state* self);
ld_rectf df_display_state_window_shown_source(const df_display_state* self);
ld_rect df_comparison_divider_device_bounds(ld_rect logical_bounds, ld_point media_offset);
void df_display_state_pan_zoom_by(df_display_state* self, df_pointd delta);
void df_display_state_pan_zoom_to_horizontal_edge(df_display_state* self, bool right);
void df_display_state_adjust_zoom_scale(df_display_state* self, int32_t direction);
void df_display_state_zoom_scale(df_display_state* self, double scale);
void df_display_state_zoom_fit_variant(df_display_state* self, df_zoom_scale_mode mode);
void df_display_state_flip_zoom_pane(df_display_state* self);
void df_display_state_zoom_100(df_display_state* self);
void df_display_state_mark_zoom_activity(df_display_state* self);
void df_display_state_pan_zoom(df_display_state* self, ld_pointf client_delta, const df_zoom_view_state* start);

#ifdef __cplusplus
}
#endif

#endif
