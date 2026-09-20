// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: View state coordination and navigation. df_view_state owns the scope and query, results,
// grouping, filtering, selection and history, and the current display - whose type, with its media
// playback, is in model_display.h - plus the durable states the Movie and Edit views keep, the session's
// recent changes and the last bulk change, which Undo puts back. Also the batch write's description, and
// how long-running work reports its progress for the taskbar button.

#ifndef DF_MODEL_H
#define DF_MODEL_H

#include "app_command_ids.h"
#include "app_icons.h"
#include "app_settings.h"
#include "app_text.h"
#include "av_format.h"
#include "av_host.h"
#include "av_subtitle.h"
#include "av_tracker.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/panorama.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/sync.h"
#include "lib64/sid_render.h"
#include "model_items.h"
#include "model_locations.h"
#include "model_movie.h"
#include "model_property.h"
#include "model_search.h"
#include "model_visits.h"
#include "model_zoom.h"
#include "ui_panorama.h"
#include "ui_view.h"
#include "util_interfaces.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct df_av_player;
struct df_bulk_change;
struct df_display_state;
struct df_index_state;

/* ---- Grading vocabulary and badges --------------------------------------------------------------------------- */

/* Packed 0xAABBGGRR colours (converted from C++ core::bgr). */
static const uint32_t DF_COLOR_FOR_DELETE = UINT32_C(0xFF1122AA);
static const uint32_t DF_COLOR_FOR_ACTION = UINT32_C(0xFF1166CC);
static const uint32_t DF_COLOR_RATE_REJECTED = UINT32_C(0xFF2B1CE0);
static const uint32_t DF_COLOR_LABEL_APPROVED = UINT32_C(0xFF58C96F);
static const uint32_t DF_COLOR_LABEL_TO_DO = UINT32_C(0xFFE08CD0);
static const uint32_t DF_COLOR_LABEL_SELECT = UINT32_C(0xFF6064FD);
static const uint32_t DF_COLOR_LABEL_REVIEW = UINT32_C(0xFFF2B752);
static const uint32_t DF_COLOR_LABEL_SECOND = UINT32_C(0xFF51CCF2);

/* The grading vocabulary. One definition drives the grading control, the thumbnail badge, the
   sidebar filters, and the Rate or Label menu, so a mark is learned once and recognized everywhere.
   Reject is a rating of -1 rather than a colour label, so it leads the row with an empty key.
   Each mark has its own glyph as well as its own colour so the row stays readable without colour. */
typedef struct df_rate_label_def
{
	dd_string key;
	uint32_t clr;
	df_icon icon;
} df_rate_label_def;

enum
{
	DF_RATE_LABEL_DEF_COUNT = 6
};

extern const df_rate_label_def df_rate_label_defs[DF_RATE_LABEL_DEF_COUNT];

/* Finds the grading definition matching label (case-insensitive), or NULL. Any thread. */
const df_rate_label_def* df_find_rate_label_def(dd_string label);

/* One badge definition for every surface: the thumbnail flag, the detail row, and the selection
   panel control all draw the same mark for the same state. UI thread. */
void df_draw_rate_label_badge(draw_recorder* dc, dd_string label, int32_t rating, ld_rect logical_bounds, float alpha);

/* The pin mark is the same orange badge wherever it appears, so the held item reads the same in the
   item grid, the selection collage and the panel control. UI thread. */
void df_draw_pin_badge(draw_recorder* dc, ld_rect logical_bounds, float alpha);

/* ---- Texture and sampler helpers ----------------------------------------------------------------------------- */

/* The extent a texture's destination is shaped by. A decoded video frame can carry non-square
   pixels, so the stored frame is not the shape to fill: the container's declared display
   dimensions are. A photo keeps its texture's own shape, because a stand-in staged before the
   decode need not match the item's declared dimensions and stretching it would distort the
   picture until the decode landed (#78). */
ld_size df_calc_draw_shape(ld_size oriented_texture_extent, ld_size display_dimensions, bool is_video);

draw_sampler df_calc_sampler(ld_size draw_extent, ld_size texture_extent, dd_orientation orientation, bool interactive,
                             bool provisional);

/* The sampler for a video frame drawn into picture_extent: bilinear when it is minified, otherwise as
   df_calc_sampler chooses for the picture's own extent. */
draw_sampler df_calc_video_sampler(df_sized picture_extent, ld_size texture_extent, dd_orientation orientation,
                                   bool interactive);

void df_draw_texture_info(draw_recorder* rc, ld_rect media_bounds, draw_texture_ref tex, dd_image_view tex_view,
                          dd_orientation orientation, draw_sampler sampler, float alpha);

/* ---- Media preview state ------------------------------------------------------------------------------------- */

typedef struct df_media_preview_state
{
	df_av_format_decoder* decoder1;
	df_av_format_decoder* decoder2;

	/* Held with the decoders because constructing one runs jpeg_create_compress and
	   jpeg_create_decompress, which a pointer move should not pay for. */
	df_files encoder;
	bool has_encoder;

	/* Owned by the preview worker: non-zero while a newer hover waits behind the one running. */
	const df_cancel* superseded;
	uint32_t superseded_gen;
} df_media_preview_state;

void df_media_preview_state_init(df_media_preview_state* self);
void df_media_preview_state_free(df_media_preview_state* self);
void df_media_preview_state_close(df_media_preview_state* self);
bool df_media_preview_state_open1(df_media_preview_state* self, dd_string file_path);
bool df_media_preview_state_open2(df_media_preview_state* self, dd_string file_path);

/* ---- Work progress reports ----------------------------------------------------------------------------------- */

enum
{
	DF_MAX_WORK_PROGRESS_REPORTS = 8
};

typedef struct df_work_progress_report
{
	const void* source;
	int64_t done;
	int64_t total;
} df_work_progress_report;

/* The work the taskbar button shows. A task view and a progress dialog can both be running, so each
   reports under its own key and the button follows whichever reported last. UI thread only. */
typedef struct df_work_progress_reports
{
	df_work_progress_report items[DF_MAX_WORK_PROGRESS_REPORTS];
	size_t count;
} df_work_progress_reports;

void df_work_progress_reports_init(df_work_progress_reports* self);
void df_work_progress_reports_update(df_work_progress_reports* self, const void* source, int64_t done, int64_t total);
bool df_work_progress_reports_finish(df_work_progress_reports* self, const void* source);
bool df_work_progress_reports_latest(const df_work_progress_reports* self, df_work_progress_report* out);

/* ---- Recent state -------------------------------------------------------------------------------------------- */

enum
{
	DF_RECENT_MAX_SIZE = 64
};

/* Recent strings (folders, searches, apps, tags, locations). Strings are interned with df_intern. */
typedef struct df_recent_state
{
	dd_string items[DF_RECENT_MAX_SIZE];
	size_t count;
} df_recent_state;

void df_recent_state_init(df_recent_state* self);
void df_recent_state_add(df_recent_state* self, dd_string v);
bool df_recent_state_is_damaged_entry(dd_string entry);
void df_recent_state_read(df_recent_state* self, dd_string section, dd_string key, const sys_settings* properties);
void df_recent_state_write(const df_recent_state* self, dd_string section, dd_string key, sys_settings* properties);

/* Appends/updates df_string_count records in results (df_array of df_string_count). */
dd_status df_recent_state_count_strings(const df_recent_state* self, df_array* results, int32_t weight,
                                        dd_string prefix);

/* ---- History state ------------------------------------------------------------------------------------------- */

enum
{
	DF_HISTORY_MAX_SIZE = 32,
	DF_HISTORY_AROUND_MAX = 8
};

/* A search Items listed, with the items selected in it; or a view a search is opened from - Explore or Faces -
   which Back and Forward return to as it was left, over the listing behind it. */
typedef struct df_history_entry
{
	df_search search;
	df_array selected; /* dd_string (interned paths) */
	df_view_type view;
	/* docs/product.md#navigation-and-search: the items after the selection, nearest first, then those before it, as
	   the listing showed them: where Back lands when what was selected has gone from the listing since. */
	dd_string around[DF_HISTORY_AROUND_MAX]; /* interned paths */
	size_t around_count;
} df_history_entry;

static inline bool df_history_entry_is_view(const df_history_entry* e)
{
	return e->view != DF_VIEW_TYPE_ITEMS;
}

typedef struct df_history_state
{
	df_history_entry entries[DF_HISTORY_MAX_SIZE];
	size_t count;
	ptrdiff_t pos;
} df_history_state;

void df_history_state_init(df_history_state* self);
void df_history_state_free(df_history_state* self);

static inline bool df_history_state_is_history_view(df_view_type v)
{
	return v == DF_VIEW_TYPE_EXPLORE || v == DF_VIEW_TYPE_FACES;
}

static inline bool df_history_state_can_browse_forward(const df_history_state* self)
{
	return self->pos + 1 < (ptrdiff_t)self->count;
}

static inline bool df_history_state_can_browse_back(const df_history_state* self)
{
	return self->pos > 0;
}

const df_history_entry* df_history_state_back_entry(const df_history_state* self);
const df_history_entry* df_history_state_forward_entry(const df_history_state* self);
bool df_history_state_move_pos(df_history_state* self, int32_t n, dd_view_string selected, df_history_entry* out);
bool df_history_state_entry_at(const df_history_state* self, int32_t n, const df_history_entry** out);
void df_history_state_commit_pos(df_history_state* self, int32_t n, dd_view_string selected, dd_view_string around);
void df_history_state_replace_current_search(df_history_state* self, const df_search* expected,
                                             const df_search* replacement);
void df_history_state_add(df_history_state* self, const df_search* link, dd_view_string selected,
                          dd_view_string around);
void df_history_state_add_view(df_history_state* self, df_view_type v, dd_view_string selected, const df_search* scope,
                               dd_view_string around);
df_view_type df_history_state_current_view(const df_history_state* self);
void df_history_state_return_to_items(df_history_state* self, const df_search* search, dd_view_string selected,
                                      dd_view_string around);

dd_status df_history_state_count_strings(const df_history_state* self, df_array* results, int32_t weight);

/* ---- Texture state ------------------------------------------------------------------------------------------- */

static const size_t DF_MAX_TEXTURE_BYTES = (size_t)256u * 1024u * 1024u;
static const int32_t DF_MAX_TEXTURE_DIMENSION = 16384;

typedef struct df_texture_source_version
{
	int64_t file;
	int64_t thumbnail;
} df_texture_source_version;

static inline bool df_texture_source_version_eq(df_texture_source_version a, df_texture_source_version b)
{
	return a.file == b.file && a.thumbnail == b.thumbnail;
}

typedef struct df_retained_texture_budget_entry
{
	bool displayed;
	size_t decoded_bytes;
} df_retained_texture_budget_entry;

typedef struct df_retained_texture_budget_entry_view
{
	const df_retained_texture_budget_entry* p;
	size_t len;
} df_retained_texture_budget_entry_view;

/* Appends size_t indexes to evict into out_indexes (df_array of size_t). */
dd_status df_retained_texture_eviction_indexes(df_retained_texture_budget_entry_view entries, size_t budget,
                                               df_array* out_indexes);

/* Why the media area has nothing to draw, so it can say so instead of showing an empty frame. */
typedef enum df_display_problem
{
	DF_DISPLAY_PROBLEM_NONE = 0,
	DF_DISPLAY_PROBLEM_TOO_LARGE,
	DF_DISPLAY_PROBLEM_FAILED
} df_display_problem;

/* A shown item's picture: what was read of its file, the surfaces decoded from it, and the textures the views draw.
   The UI thread owns it. Workers touch preview_rendering and decode_cancel atomically and record delivery refusals
   under the texture delivery lock. A worker's task holds a reference and posts its result back.
   tex, vid_tex, zoom_texture, panorama_tex and panorama_gpu_tex are textures the state put in the window's table and
   owns: whatever replaces or forgets one removes it, and the last release removes them all. last_draw_tex and
   fade_out_tex only copy one of those refs and are never removed through. */
typedef struct df_texture_state
{
	df_shared shared;         /* kind DF_SHARED_TEXTURE_STATE */
	draw_texture_ref tex;     /* owned */
	draw_texture_ref vid_tex; /* owned */

	dd_string path; /* interned */
	df_file_load_result loaded;
	const df_image* staged_surface;   /* retained */
	const df_image* retained_surface; /* retained */
	df_cancel decode_cancel;
	uint32_t decode_cancel_gen;

	df_texture_source_version photo_version;
	ld_size loading_scale_hint;
	bool loading_packed;
	uint64_t decode_generation;
	uint64_t load_generation;
	bool decode_delivery_refused;
	bool load_delivery_refused;
	int32_t load_retry_count;

	draw_texture_ref last_draw_tex; /* borrowed */
	ld_rect last_draw_source_rect;
	draw_sampler last_drawn_sampler;

	draw_texture_ref fade_out_tex; /* borrowed */
	ld_rect fade_out_source_rect;
	draw_sampler fade_out_sampler;

	float display_alpha;
	float display_alpha_start;
	float display_alpha_target;
	uint32_t preview_rendering; /* atomic via sys_atomic_*_u32 */

	ld_rect display_bounds;
	ld_size presentation_extent;

	draw_texture_ref zoom_texture;       /* owned */
	const df_image* zoom_staged_surface; /* retained */
	df_texture_source_version zoom_version;

	df_panorama_request panorama;
	const df_image* panorama_source; /* retained */
	draw_panorama_source* panorama_projection;
	const dd_allocator* panorama_alloc;
	df_image* panorama_surface;
	draw_texture_ref panorama_tex;       /* owned */
	const df_image* panorama_gpu_source; /* retained */
	draw_texture_ref panorama_gpu_tex;   /* owned */
	df_panorama_view panorama_rendered_view;
	df_panorama_geometry panorama_rendered_geometry;
	bool panorama_rendered;

	bool is_video_tex;
	bool tex_invalid;
	bool is_photo;
	bool is_raw;
	bool photo_loaded;
	bool is_placeholder;
	bool display_geometry_known;
	bool load_retry_pending;
	bool retain_visuals_on_modify;

	dd_orientation display_orientation;
	ld_size display_dimensions;
	df_display_problem display_problem;
	int32_t preview_quarter_turns;

	ld_rect last_picture_bounds;
	float last_picture_alpha;
	ld_rect last_picture_drawn;
} df_texture_state;

/* Creates a texture_state for item (refs 1). Caller releases with df_texture_state_release; the last release removes the
   state's textures from the window's table. UI thread. */
df_texture_state* df_texture_state_create(const df_item* item);
const df_texture_state* df_texture_state_retain(const df_texture_state* self);
void df_texture_state_release(const df_texture_state* self);

bool df_texture_state_prepare_picture(df_texture_state* self, draw_recorder* rc, draw_textures* textures);
void df_texture_state_load_image(df_texture_state* self, const df_item* item);
/* Reads the full RAW on DF_QUEUE_LOAD_RAW. Only the newest read waits; df_texture_state_clear_pending_raw frees one
   still waiting once that queue has stopped. */
void df_texture_state_load_raw(df_texture_state* self);
void df_texture_state_clear_pending_raw(void);
void df_texture_state_seed_placeholder(df_texture_state* self, const df_item* item);
void df_texture_state_refresh(df_texture_state* self, const df_item* item);
void df_texture_state_mark_visuals_current(df_texture_state* self);
void df_texture_state_publish_written_image(df_texture_state* self, dd_string path, df_file_load_result* loaded,
                                            int64_t modified);
void df_texture_state_draw(df_texture_state* self, draw_recorder* rc, draw_textures* textures, ld_point offset,
                           int32_t compare_pos, bool first_texture, bool interactive);
void df_texture_state_draw_in(df_texture_state* self, draw_recorder* rc, draw_textures* textures, ld_rect media_bounds,
                              ld_point offset, int32_t compare_pos, bool first_texture, bool interactive);
void df_texture_state_draw_panorama(df_texture_state* self, draw_recorder* rc, draw_textures* textures, ld_point offset,
                                    const df_panorama_geometry* geometry, const df_panorama_view* view);
void df_texture_state_layout(df_texture_state* self, ld_rect bounds, const df_item* item);
void df_texture_state_layout_presentation(df_texture_state* self, ld_rect bounds, const df_item* item);
void df_texture_state_end_presentation(df_texture_state* self);
ld_size df_texture_state_calc_display_dimensions(const df_texture_state* self);
bool df_texture_state_is_empty(const df_texture_state* self);
void df_texture_state_fade_out(df_texture_state* self);
void df_texture_state_set_display_dimensions(df_texture_state* self, ld_size dims);
bool df_texture_state_step(df_texture_state* self, float part);
void df_texture_state_free_graphics_resources(df_texture_state* self, draw_textures* textures);
void df_texture_state_release_decoded_surfaces(df_texture_state* self, draw_textures* textures);
void df_texture_state_update_surface(df_texture_state* self, const df_image* staged_surface);
void df_texture_state_update_loaded(df_texture_state* self, df_file_load_result* loaded);
void df_texture_state_complete_load(df_texture_state* self, df_file_load_result* loaded, uint64_t generation, bool raw);
void df_texture_state_update_decode(df_texture_state* self);
void df_texture_state_cancel_pending_decode(df_texture_state* self);
ld_size df_texture_state_calc_scale_hint(const df_texture_state* self);
draw_texture_ref df_texture_state_zoom_texture(df_texture_state* self, draw_textures* textures, ld_size extent);
bool df_texture_state_has_visual(const df_texture_state* self);
bool df_texture_state_is_provisional(const df_texture_state* self, const draw_textures* textures);
size_t df_texture_state_retained_decoded_bytes(const df_texture_state* self);

static inline ld_size df_texture_state_decode_extent(const df_texture_state* self)
{
	ld_size s = {df_max_i32(self->display_bounds.right - self->display_bounds.left, self->presentation_extent.width),
	             df_max_i32(self->display_bounds.bottom - self->display_bounds.top, self->presentation_extent.height)};
	return s;
}

static inline bool df_texture_state_can_preview(const df_texture_state* self)
{
	return self->is_raw;
}

static inline bool df_texture_state_is_preview(const df_texture_state* self)
{
	return !df_file_load_result_is_empty(&self->loaded) && self->loaded.is_preview;
}

static inline bool df_texture_state_is_preview_rendering(const df_texture_state* self)
{
	return sys_atomic_load_u32(&self->preview_rendering) != 0;
}

/* ---- Panorama session and common display state --------------------------------------------------------------- */

typedef struct df_panorama_session
{
	dd_string path; /* interned */
	ld_size source;
	int64_t modified;
	df_panorama_geometry geometry;
	df_panorama_view view;
	bool resolved;
	bool reset_view_on_resolve;
	bool flat;
} df_panorama_session;

enum
{
	DF_MAX_RECENT_TEXTURES = 5
};

typedef struct df_recent_texture_entry
{
	dd_string path; /* interned */
	df_texture_state* texture;
} df_recent_texture_entry;

typedef struct df_common_display_state
{
	bool is_slideshow;
	df_zoom_view_state zoom;
	df_zoom_view_state other_zoom;
	df_panorama_session panorama;
	df_recent_texture_entry recent_textures[DF_MAX_RECENT_TEXTURES];
	size_t recent_texture_count;
} df_common_display_state;

void df_common_display_state_init(df_common_display_state* self);
void df_common_display_state_free(df_common_display_state* self);
void df_common_display_state_retain_texture(df_common_display_state* self, dd_string path, df_texture_state* texture);
void df_common_display_state_release_undisplayed(df_common_display_state* self, df_texture_state* displayed1,
                                                 df_texture_state* displayed2, draw_textures* textures);
void df_common_display_state_clear_retained_textures(df_common_display_state* self);

/* ---- Group and item pair ------------------------------------------------------------------------------------- */

typedef struct df_group_and_item
{
	const df_item_group* group;
	df_item* item;
} df_group_and_item;

/* ---- Filter -------------------------------------------------------------------------------------------------- */

enum
{
	DF_FILTER_MAX_GROUPS = 16
};

typedef struct df_filter
{
	df_file_group_ref groups[DF_FILTER_MAX_GROUPS];
	size_t group_count;
	char text[DF_LINE_CAP];
	char input_text[DF_LINE_CAP];
} df_filter;

void df_filter_init(df_filter* self);
bool df_filter_match_group(const df_filter* self, df_file_group_ref group);
bool df_filter_has_group(const df_filter* self, df_file_group_ref group);
void df_filter_add_group(df_filter* self, df_file_group_ref group);
bool df_filter_match_text(const df_filter* self, dd_string text);
bool df_filter_match(const df_filter* self, const df_item* item);
void df_filter_toggle(df_filter* self, df_file_group_ref g);
void df_filter_clear(df_filter* self);
void df_filter_wildcard(df_filter* self, dd_string text);
dd_string df_filter_text(const df_filter* self);
bool df_filter_is_empty(const df_filter* self);

dd_string df_media_filter_to_string(const df_filter* filter, dd_slice_u8 out);
df_filter df_media_filter_from_string(dd_string text);

/* ---- Parent search ------------------------------------------------------------------------------------------- */

/* Parent broadens a scope one named term or one folder level at a time. An empty parent means the
   scope is already as wide as it gets. */
df_search_parent df_find_parent_search(const df_search* search);

/* ---- Item edits, batch edit spec, session change ------------------------------------------------------------- */

typedef struct df_item_edits
{
	df_metadata_edits metadata;
	df_image_edits image;
} df_item_edits;

void df_item_edits_init(df_item_edits* self);
void df_item_edits_free(df_item_edits* self);

/* What a batch write needs beyond the items. The edits are produced per item, on the worker, because
   a pixel edit depends on the file it is applied to; everything behind the write is the same either way. */
typedef struct df_batch_edit_spec
{
	bool (*make_edits)(void* ctx, dd_string path, df_item_edits* out);
	df_process_items_type process_type;
	df_file_encode_params encode_params;
	bool changes_presentation;
	df_icon change_icon;
	char change_title[DF_LINE_CAP];
	df_item_status (*check_review)(void* ctx, df_files* ff, dd_string path, dd_string xmp_name);
	void (*finished)(void* ctx, dd_view_string written, dd_view_string skipped);
	void* ctx;
} df_batch_edit_spec;

enum
{
	DF_MAX_SESSION_CHANGES = 12
};

/* One change the user made to their files this session - what it did, and the items it changed, by their paths as
   they are now - kept in sight as the session's recent changes: docs/product.md#recent-changes. */
typedef struct df_session_change
{
	df_icon icon;
	char what[DF_LINE_CAP];
	df_array paths; /* dd_string (interned) */
} df_session_change;

/* ---- Selection panel rows (filled by model_selection.c for libdesktop views) --------------------------------- */

typedef struct df_selection_row
{
	uint64_t key;
	df_icon icon;
	df_command command;
	dd_string label;
	dd_string value;
	dd_string other_value; /* second file's value in a comparison */
	df_search link;
	uint32_t group; /* consecutive facts on the same selection-panel line; 0 starts a new line */
	bool has_link;
	bool important;
} df_selection_row;

/* ---- View state ---------------------------------------------------------------------------------------------- */

typedef struct df_sibling_folders
{
	df_search scope;
	dd_string next;     /* interned */
	dd_string previous; /* interned */
} df_sibling_folders;

typedef struct df_on_this_day_answer
{
	uint32_t key;   /* month * 32 + day */
	df_array years; /* int32_t */
	bool stale;
} df_on_this_day_answer;

typedef struct df_hover_thumbnail_request
{
	uint64_t item_key;
	dd_string path; /* interned */
	int64_t modified;
	double pos_numerator;
	double pos_denominator;
} df_hover_thumbnail_request;

typedef struct df_unpublished_open
{
	df_search search;
	df_array selection; /* dd_string (interned paths) */
	bool path_changed;
} df_unpublished_open;

typedef struct df_pending_history_move
{
	df_search search;
	int32_t direction;
	df_array selected; /* dd_string (interned paths) */
	dd_string around[DF_HISTORY_AROUND_MAX];
	size_t around_count;
} df_pending_history_move;

typedef struct df_history_landing
{
	df_search search;
	dd_string around[DF_HISTORY_AROUND_MAX];
	size_t around_count;
} df_history_landing;

typedef struct df_pending_edit_crop
{
	dd_string path; /* interned */
	df_rectd normalised;
} df_pending_edit_crop;

typedef struct df_pending_media_start
{
	dd_string path; /* interned */
	double time;
	uint32_t face;
	uint64_t asked_ms;
} df_pending_media_start;

typedef struct df_drawn_region
{
	dd_string path; /* interned */
	df_rectd region;
	df_rectd restore;
	bool dragging;
} df_drawn_region;

typedef struct df_detail_choice_entry
{
	df_group_key key;
	df_group_by grouping;
	df_detail_group_choice choice;
} df_detail_choice_entry;

typedef struct df_resolved_place_entry
{
	df_attribution_cell cell;
	df_located_place place;
} df_resolved_place_entry;

typedef struct df_day_count_entry
{
	uint32_t day_key;
	uint64_t count;
} df_day_count_entry;

typedef struct df_view_state
{
	struct df_index_state* item_index;
	struct df_av_player* player;
	draw_textures* textures; /* texture table for display and thumbnail textures */

	int32_t file_handle_detach_count;
	uint64_t detached_display_item_key;
	dd_string detached_display_item_path; /* interned */
	bool detached_display_is_playable;
	bool detached_display_is_playing;
	bool detached_display_should_reopen;
	int32_t detached_display_video_track;
	int32_t detached_display_audio_track;
	sys_file detached_display_handle;
	bool has_detached_display_handle;

	df_listing listing;
	df_item_set search_items;
	df_item_set display_items;
	df_item_set selected;
	uint32_t selection_generation;

	uint64_t focus_key;
	uint64_t selection_anchor_key;
	uint64_t hover_key;
	uint64_t edit_item_key;
	/* Set only through df_view_state_set_edit_item, which holds a reference to the snapshot's folder block; read
	   through df_view_state_edit_item. */
	df_item edit_item_snapshot;
	bool has_edit_item_snapshot;
	uint64_t pin_item_key;

	df_file_group_histogram summary_shown;
	df_file_group_histogram summary_total;

	df_search search;
	df_search_parent parent_search;
	df_sibling_folders sibling_folders;

	df_array map_locations; /* df_map_location_area */
	df_filter filter;
	df_common_display_state common_display_state;

	bool play_next_on_open;
	bool search_is_favorite;
	bool search_is_in_collection;

	df_group_by group_order;
	df_sort_by sort_order;
	df_view_type view_mode;

	df_array detail_choices; /* df_detail_choice_entry */
	bool hold_items_scroll;
	uint32_t group_title_generation;

	df_array resolved_places;  /* df_resolved_place_entry */
	df_array resolving_places; /* df_gps */
	int32_t resolved_places_language;
	uint32_t resolved_places_generation;

	df_array day_counts;    /* df_day_count_entry */
	df_array counting_days; /* uint32_t */
	uint32_t day_counts_generation;

	df_array on_this_day;          /* df_on_this_day_answer */
	df_array counting_on_this_day; /* uint32_t */
	uint32_t on_this_day_generation;
	uint32_t on_this_day_index_generation;

	const df_visit_timeline* visits;
	struct df_visits_work* visits_pending;

	dd_string hydration_rescan_done; /* interned */

	uint64_t hover_thumbnail_generation;
	uint64_t hover_thumbnail_cancelled;
	bool hover_thumbnail_pending;
	df_hover_thumbnail_request hover_thumbnail_request;

	uint64_t capture_generation;

	bool has_unpublished_open;
	df_unpublished_open unpublished_open;
	bool open_query_pending; /* the open's query never started: the tick asks again */

	bool has_pending_history_move;
	df_pending_history_move pending_history_move;

	bool has_history_landing;
	df_history_landing history_landing;

	struct df_display_state* display;
	uint32_t display_generation; /* advances on replacement, even with the same selection */

	double playback_end;
	double playback_end_last_position;

	bool has_pending_edit_crop;
	df_pending_edit_crop pending_edit_crop;

	bool has_pending_face;
	uint32_t pending_face;

	bool has_pending_faces_folder;
	dd_string pending_faces_folder; /* interned */

	bool has_pending_faces_person;
	char pending_faces_person[DF_NAME_CAP];

	bool has_pending_media_start;
	df_pending_media_start pending_media_start;

	bool has_opened_face;
	uint32_t opened_face;

	df_drawn_region drawn_region;

	bool is_full_screen;
	df_history_state history;

	df_gps globe_facing;
	uint32_t globe_turns;

	df_session_change session_changes[DF_MAX_SESSION_CHANGES];
	size_t session_change_count;
	df_array changed_this_session; /* dd_string (interned) */
	const struct df_bulk_change* bulk_change;

	df_recent_state recent_folders;
	df_recent_state recent_searches;
	df_recent_state recent_apps;
	df_recent_state recent_tags;
	df_recent_state recent_locations;

	df_cancel open_cancel;
} df_view_state;

/* Returns the application's single static view_state instance. UI thread. */
df_view_state* df_view_state_instance(void);

/* Resets the static view_state instance for tests. UI thread. */
void df_view_state_reset(void);

/* Overrides df_view_state_instance() for headless test fixtures; pass NULL to restore. */
void df_view_state_set_test_instance(df_view_state* vs);

void df_view_state_init(df_view_state* self, struct df_index_state* item_index, struct df_av_player* player);
void df_view_state_free(df_view_state* self);

/* Gives an initialised view state the index and player it works with. The instance is made on first use, which can
   come before both exist, so the application binds them rather than initialising it again. UI thread. */
void df_view_state_bind(df_view_state* self, struct df_index_state* item_index, struct df_av_player* player);

dd_string df_view_state_save_path(const df_view_state* self, dd_slice_u8 out);
int32_t df_view_state_displayed_rating(const df_view_state* self);
void df_view_state_toggle_rating(df_view_state* self, const df_results* results, const df_item_set* items, int32_t r);

void df_view_state_rescan_hydrated_display_item(df_view_state* self);
void df_view_state_load_hover_thumb(df_view_state* self, const df_item* item, double pos_numerator,
                                    double pos_denominator);
void df_view_state_clear_hover_codec(df_view_state* self);

void df_view_state_publish_written_image(const df_view_state* self, dd_string path, df_file_load_result* loaded,
                                         int64_t modified);
void df_view_state_publish_written_handle(df_view_state* self, dd_string path, sys_file file);
dd_status df_view_state_displayed_photo_paths(const df_view_state* self, df_array* out_paths);
dd_string df_view_state_detached_display_av_path(const df_view_state* self);

void df_view_state_browse_back(df_view_state* self);
void df_view_state_browse_forward(df_view_state* self);
static inline bool df_view_state_is_items_or_media_view(const df_view_state* self)
{
	return self->view_mode == DF_VIEW_TYPE_ITEMS || self->view_mode == DF_VIEW_TYPE_MEDIA;
}
static inline bool df_view_state_can_browse_history(const df_view_state* self)
{
	return df_view_state_is_items_or_media_view(self) || df_history_state_is_history_view(self->view_mode);
}
void df_view_state_open_in_history(df_view_state* self, df_view_type v, const df_search* scope);

void df_view_state_record_change(df_view_state* self, df_icon icon, dd_string what, dd_view_string paths);
void df_view_state_move_changed_files(df_view_state* self, dd_view_string from_paths, dd_view_string to_paths);
void df_view_state_move_changed_folders(df_view_state* self, df_folder_move_view folder_moves);
bool df_view_state_changed_this_session(const df_view_state* self, dd_string path);
bool df_view_state_open_changed(df_view_state* self, dd_view_string paths);

typedef void df_capture_display_fn(void* ctx, const df_file_load_result* result);
void df_view_state_capture_display(df_view_state* self, df_capture_display_fn* fn, void* ctx);

void df_view_state_set_view_mode(df_view_state* self, df_view_type m);
void df_view_state_play(df_view_state* self);
void df_view_state_pause(df_view_state* self);
bool df_view_state_can_seek_steps(const df_view_state* self);
void df_view_state_seek_steps(const df_view_state* self, int32_t steps);
dd_string df_view_state_other_screen_caption(df_view_state* self, dd_slice_u8 out);
bool df_view_state_other_screen_caption_shown(const df_view_state* self);
void df_view_state_toggle_slideshow(df_view_state* self);
void df_view_state_stop(df_view_state* self);

/* Takes and clears file when non-NULL, even on refusal. */
void df_view_state_open_av_session(const df_view_state* self, struct df_display_state* d, const df_item* item,
                                   bool auto_play, int32_t video_track, int32_t audio_track, bool use_last_played_pos,
                                   sys_file* file, bool has_start_at, double start_at);
void df_view_state_select_sid_song(const df_view_state* self, int32_t song);
void df_view_state_mix_sid_voices(const df_view_state* self, const c64_sid_voice_mix* mix);
void df_view_state_mix_tracker_channels(const df_view_state* self, const df_tracker_channel_mix* mix);
void df_view_state_start_c64(const df_view_state* self, size_t row);
void df_view_state_stop_c64(const df_view_state* self);
bool df_view_state_c64_key_down(const df_view_state* self, uint16_t key, uint16_t mods);
void df_view_state_c64_joystick_port(const df_view_state* self, int32_t port);
void df_view_state_change_tracks(const df_view_state* self, int32_t video_track, int32_t audio_track);
void df_view_state_change_subtitles(const df_view_state* self, const df_subtitle_choice* choice);
void df_view_state_change_audio_device(const df_view_state* self, dd_string id);

void df_view_state_toggle_group_order(df_view_state* self);
void df_view_state_set_group_order(df_view_state* self, bool has_group, df_group_by group, bool has_order,
                                   df_sort_by order);
void df_view_state_sort_detail_group(df_view_state* self, const df_group_key* key, df_detail_column column,
                                     bool first_ascending);
bool df_view_state_take_items_scroll_hold(df_view_state* self);
void df_view_state_size_detail_column(df_view_state* self, const df_group_key* key, df_detail_column column,
                                      double logical_width);
const df_detail_group_choice* df_view_state_detail_choice(const df_view_state* self, const df_group_key* key);
dd_status df_view_state_set_group_display(df_view_state* self, df_item_group* group, df_item_group_display display);

const df_encoded_image* df_view_state_first_selected_thumb(const df_view_state* self);
/* The item the edit view edits: a copy holding its own reference to its folder block, released when it is replaced
   or forgotten; NULL forgets it. */
void df_view_state_set_edit_item(df_view_state* self, const df_item* item);
/* The edited item as listed now, else the copy taken when editing began; NULL when none. Borrowed until the listing
   or the edit item next changes. */
const df_item* df_view_state_edit_item(const df_view_state* self);
dd_status df_view_state_existing_items(const df_view_state* self, df_array* out_items);
void df_view_state_append_items(df_view_state* self, df_item_set* items, dd_view_string selection, bool is_first,
                                bool is_complete);
void df_view_state_remove_items(df_view_state* self, const df_item_set* gone, uint64_t next_key);
bool df_view_state_displays_one_of(const df_view_state* self, const df_item_set* items);
bool df_view_state_update_selection(df_view_state* self);

df_item* df_view_state_find_displayed_item_by_name(const df_view_state* self, dd_string file_name);
df_item* df_view_state_find_displayed_item_by_path(const df_view_state* self, dd_string path);
bool df_view_state_select_by_name(df_view_state* self, dd_string file_name, bool toggle);
void df_view_state_select_item(df_view_state* self, uint64_t item_key, bool toggle, bool extend,
                               bool continue_slideshow);
typedef enum df_selection_mode
{
	DF_SELECT_REPLACE,
	DF_SELECT_ADD,
	DF_SELECT_TOGGLE
} df_selection_mode;
void df_view_state_select_items(df_view_state* self, const df_item_set* items, df_selection_mode mode);
void df_view_state_unselect_item(df_view_state* self, uint64_t item_key);
void df_view_state_hover_item(df_view_state* self, uint64_t item_key, bool is_hover);
bool df_view_state_is_item_displayed(const df_view_state* self, uint64_t item_key);
df_group_and_item df_view_state_first_selected(const df_view_state* self);
df_group_and_item df_view_state_selected_item_group(const df_view_state* self);

void df_view_state_select_all(df_view_state* self);
void df_view_state_select_nothing(df_view_state* self);
void df_view_state_select_inverse(df_view_state* self);
void df_view_state_select_end(df_view_state* self, bool forward, bool toggle, bool extend);
void df_view_state_select_next(df_view_state* self, bool forward, bool toggle, bool extend);
void df_view_state_move_focus(df_view_state* self, uint64_t item_key);
void df_view_state_focus_next(df_view_state* self, bool forward);
void df_view_state_focus_end(df_view_state* self, bool forward);
void df_view_state_toggle_focus(df_view_state* self);
void df_view_state_select_next_media(df_view_state* self, bool forward);
bool df_view_state_enter(df_view_state* self);

/* ---- Selection panel & remaining view_state functions (implemented in model_selection.c) ------------------------- */

dd_status df_view_state_populate_single_media_controls(df_view_state* self, const struct df_display_state* d,
                                                       bool compact, df_array* out_rows);
dd_status df_view_state_populate_single_file_controls(df_view_state* self, const df_item* item, df_array* out_rows);
dd_status df_view_state_populate_comparison_controls(df_view_state* self, const struct df_display_state* d,
                                                     bool compact, df_array* out_rows);
dd_status df_view_state_populate_multi_selection_controls(df_view_state* self, const df_item_set* selected,
                                                          bool compact, df_array* out_rows);
dd_status df_view_state_create_selection_controls(df_view_state* self, bool compact, df_array* out_rows);
dd_string df_view_state_create_selection_description(const df_view_state* self, dd_slice_u8 out_title,
                                                     dd_slice_u8 out_text);

const df_located_place* df_view_state_derived_location(df_view_state* self, df_gps coord);
const uint64_t* df_view_state_day_item_count(df_view_state* self, int64_t d);
void df_view_state_invalidate_day_counts(df_view_state* self);
const df_array* df_view_state_on_this_day_years(df_view_state* self, int32_t month, int32_t day);
void df_view_state_forget_on_this_day(df_view_state* self);
void df_view_state_refresh_visits(df_view_state* self);
void df_view_state_clear_visits(df_view_state* self);

uint64_t df_view_state_count_total(const df_view_state* self, df_file_group_ref fg);
df_item* df_view_state_command_item(const df_view_state* self);

typedef struct df_selection_status_result
{
	bool is_playing;
	bool is_playing_media;
	bool is_slideshow;
	bool can_play_media;
	bool can_zoom;
	bool has_single_media_selection;
	bool has_single_folder_selection;
	bool showing_image;
} df_selection_status_result;

df_selection_status_result df_view_state_selection_status(const df_view_state* self);
bool df_view_state_can_edit_media(const df_view_state* self);
bool df_can_edit_in_edit_view(const df_item* item);
bool df_can_edit_metadata_of(const df_item* item);
bool df_view_state_should_show_overlays(const df_view_state* self);
void df_view_state_stop_slideshow(const df_view_state* self);
void df_view_state_reset_state(df_view_state* self);
void df_view_state_update_search_is_favorite_or_collection_root(df_view_state* self);
void df_view_state_update_pixel_difference(const df_view_state* self);
bool df_view_state_escape(df_view_state* self);

void df_view_state_open_text(df_view_state* self, dd_string text);
void df_view_state_open_file(df_view_state* self, dd_string path);
bool df_view_state_open_external_file(df_view_state* self, dd_string path);
bool df_view_state_resolve_area_search(const df_view_state* self, df_search* search);
bool df_finding_areas_only_adds(const df_search* search);
bool df_view_state_open(df_view_state* self, const df_search* path, dd_view_string selection);
void df_view_state_open_item(df_view_state* self, uint64_t item_key);

df_item* df_view_state_next_unselected_item(const df_view_state* self);
df_item* df_view_state_end_item(const df_view_state* self, bool forward);
df_item* df_view_state_next_item(const df_view_state* self, bool forward);
df_item* df_view_state_next_episode(const df_view_state* self, const df_item* current);
df_item* df_view_state_next_media_item(const df_view_state* self, bool forward, bool wrap);
df_item* df_view_state_next_item_where(const df_view_state* self, bool forward, bool wrap,
                                       bool (*eligible)(void* ctx, const df_item* item), void* ctx);
bool df_view_state_can_slideshow(const df_view_state* self);
df_item* df_view_state_next_group_item(const df_view_state* self, bool forward);
dd_status df_view_state_selected_tags(const df_view_state* self, df_array* out_counts);

void df_view_state_load_display_state(df_view_state* self);
void df_view_state_close(const df_view_state* self);
void df_view_state_tick(df_view_state* self, double time_now);

df_process_result df_view_state_can_process_selection_and_mark_errors(df_view_state* self,
                                                                      df_process_items_type file_types);
df_process_result df_view_state_can_process_items_and_mark_errors(df_view_state* self, const df_item_set* items,
                                                                  df_process_items_type file_types);
bool df_view_state_can_process_selection(const df_view_state* self, df_process_items_type file_types);
df_process_result df_view_state_selection_process_result(const df_view_state* self, df_process_items_type file_types);

/* Appends df_folder_count records to out_counts, one per folder (compared ignoring case), weighted by where it is known
   from: the index, the listing, the recent folders, the history, the import and write folders. Reads no file: a known
   folder may have gone since. UI thread. */
dd_status df_view_state_known_folders(const df_view_state* self, df_array* out_counts);
dd_string df_view_state_next_path(const df_view_state* self, bool forward, dd_slice_u8 out);
bool df_view_state_has_next_path(const df_view_state* self, bool forward);
void df_view_state_open_next_path(df_view_state* self, bool forward);

void df_view_state_update_item_groups(df_view_state* self);

/* A batch holds its own copy of results (df_results_retain), so a caller may release its status at once. */
void df_view_state_modify_items(df_view_state* self, const df_results* results, df_icon icon, dd_string title,
                                const df_item_set* items_to_modify, const df_metadata_edits* edits);
void df_view_state_modify_items_batch(df_view_state* self, const df_results* results,
                                      const df_item_set* items_to_modify, const df_batch_edit_spec* spec);
/* Optional UI notification after Undo state is settled, including a refusal or a partial write. */
typedef struct df_bulk_completion
{
	uint64_t generation;
	void (*finished)(uint64_t generation, uint64_t id, bool undo, dd_view_string written, dd_view_string skipped);
} df_bulk_completion;

uint64_t df_view_state_run_bulk_change(df_view_state* self, const df_results* results,
                                       const struct df_bulk_change* change, const df_item_set* items,
                                       df_bulk_completion completion);
void df_view_state_undo_bulk_change(df_view_state* self, const df_results* results, df_bulk_completion completion);
dd_status df_view_state_bulk_change_items(const df_view_state* self, const struct df_bulk_change* change,
                                          df_item_set* out_items);

/* ---- Detach file handles guard -------------------------------------------------------------------------------- */

typedef struct df_detach_file_handles
{
	df_view_state* state;
	bool reopen_display;
} df_detach_file_handles;

void df_detach_file_handles_begin(df_detach_file_handles* self, df_view_state* s);
void df_detach_file_handles_end(df_detach_file_handles* self);
static inline void df_detach_file_handles_keep_display_closed(df_detach_file_handles* self)
{
	self->reopen_display = false;
}

/* ---- Movie view state ---------------------------------------------------------------------------------------- */

typedef enum df_movie_playing
{
	DF_MOVIE_PLAYING_NOTHING = 0,
	DF_MOVIE_PLAYING_MOVIE,
	DF_MOVIE_PLAYING_CLIP
} df_movie_playing;

/* The Movie view's durable state. Held by the application so a timeline survives leaving Movie and
   coming back; UI-thread-owned, and read by nothing else. docs/movie.md owns the behaviour. */
typedef struct df_movie_view_state
{
	df_movie_project* project;
	df_movie_playing playing;
	double playhead;
	double clip_playhead;
	int32_t load_problems;
	df_array built_from; /* dd_string (interned) */
	int32_t hold_tenths;
	char item_text[DF_MOVIE_MAX_TEXT_BYTES + 1];
	bool stabilize;
	bool youtube_short;
} df_movie_view_state;

void df_movie_view_state_init(df_movie_view_state* self);
void df_movie_view_state_free(df_movie_view_state* self);
static inline bool df_movie_view_state_is_playing(const df_movie_view_state* self)
{
	return self->playing != DF_MOVIE_PLAYING_NOTHING;
}
void df_movie_view_state_read_from_project(df_movie_view_state* self);

/* ---- Edit view state ----------------------------------------------------------------------------------------- */

typedef struct df_edit_view_state
{
	df_view_state* state;
	float grid_alpha;
	float grid_alpha_target;

	double straighten;
	double perspective_horizontal;
	double perspective_vertical;
	double vibrance;
	double darks;
	double midtones;
	double lights;
	double contrast;
	double brightness;
	double saturation;
	double temperature;
	double tint;
	bool preview_mode;

	df_image_edits edits;
	df_image_edits original_edits;

	double trim_start;
	double trim_end;
	bool remove_sound;
	int32_t quarter_turns;
} df_edit_view_state;

void df_edit_view_state_init(df_edit_view_state* self, df_view_state* s);
bool df_edit_view_state_has_av_changes(const df_edit_view_state* self);
void df_edit_view_state_clear_av(df_edit_view_state* self);
void df_edit_view_state_color_reset(df_edit_view_state* self);
void df_edit_view_state_reset(df_edit_view_state* self, const df_item_metadata* md, ld_size dimensions,
                              dd_orientation orientation);
bool df_edit_view_state_has_pixel_changes(const df_edit_view_state* self);
df_quadd df_edit_view_state_initial_crop(ld_size dimensions, dd_orientation orientation);
/* Initializes a fresh save record. The caller owns it and frees it with df_metadata_edits_free. */
void df_edit_view_state_save_metadata_edits(df_metadata_edits* out, bool has_pixel_changes,
                                            dd_orientation stored_orientation);
df_quadd df_edit_view_state_crop_from_displayed_rect(df_rectd normalised, ld_size dimensions,
                                                     dd_orientation orientation, bool was_rotated);
double df_edit_view_state_calc_straighten(double a);
void df_edit_view_state_changed(df_edit_view_state* self, ld_size extent, bool straighten_tracking);

/* ---- Inline helpers on df_view_state ------------------------------------------------------------------------- */

static inline df_group_by df_view_state_effective_group_order(const df_view_state* self)
{
	return df_search_has_related(&self->search) ? DF_GROUP_BY_RELATED : self->group_order;
}

static inline void df_view_state_turn_globes(df_view_state* self, df_gps facing)
{
	self->globe_facing = facing;
	++self->globe_turns;
}

static inline bool df_view_state_has_error_items(const df_view_state* self)
{
	for (size_t i = 0; i < self->listing.items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&self->listing.items, i);
		if ((item->flags & DF_ITEM_ERROR) != 0)
		{
			return true;
		}
	}
	return false;
}

static inline void df_view_state_clear_error_items(df_view_state* self)
{
	for (size_t i = 0; i < self->listing.items.count; ++i)
	{
		df_item* item = (df_item*)df_array_at(&self->listing.items, i);
		item->flags &= ~(uint32_t)DF_ITEM_ERROR;
	}
}

static inline df_rectd df_view_state_drawn_region(const df_view_state* self, dd_string path)
{
	if (path.len == 0 || !dd_string_eq(self->drawn_region.path, path))
	{
		df_rectd empty = {0.0, 0.0, 0.0, 0.0};
		return empty;
	}
	return self->drawn_region.region;
}

static inline void df_view_state_set_drawn_region(df_view_state* self, dd_string path, df_rectd region)
{
	if (path.len == 0)
	{
		return;
	}
	if (!dd_string_eq(self->drawn_region.path, path))
	{
		self->drawn_region.path = df_intern(path);
		memset(&self->drawn_region.region, 0, sizeof self->drawn_region.region);
		memset(&self->drawn_region.restore, 0, sizeof self->drawn_region.restore);
		self->drawn_region.dragging = false;
	}
	self->drawn_region.region = region;
}

static inline void df_view_state_begin_region_drag(df_view_state* self, dd_string path, bool replaces)
{
	if (path.len == 0)
	{
		return;
	}
	const df_rectd previous = df_view_state_drawn_region(self, path);
	self->drawn_region.path = df_intern(path);
	if (replaces)
	{
		memset(&self->drawn_region.region, 0, sizeof self->drawn_region.region);
	}
	else
	{
		self->drawn_region.region = previous;
	}
	self->drawn_region.restore = previous;
	self->drawn_region.dragging = true;
}

static inline void df_view_state_end_region_drag(df_view_state* self)
{
	self->drawn_region.dragging = false;
}

static inline bool df_view_state_take_pending_edit_crop(df_view_state* self, dd_string path, df_rectd* out)
{
	if (!self->has_pending_edit_crop || !dd_string_eq(self->pending_edit_crop.path, path))
	{
		return false;
	}
	*out = self->pending_edit_crop.normalised;
	self->has_pending_edit_crop = false;
	return true;
}

void df_view_state_display_language_changed(df_view_state* self);
bool df_view_state_has_selection(const df_view_state* self);
const df_item_set* df_view_state_selected_items(const df_view_state* self);
bool df_view_state_has_gps(const df_view_state* self);
void df_view_state_open_gps_on_google_maps(const df_view_state* self);
dd_status df_view_state_rename_item(df_view_state* self, uint64_t item_key, dd_string new_name, dd_error* err);

/* A copy or move of the selection into dest, run on DF_QUEUE_WORK and finished on the UI thread. */
typedef struct df_transfer_request
{
	dd_string dest;
	bool is_move;
	/* DF_COLLISION_BLOCK_RUN refuses before anything is moved if a destination exists; DF_COLLISION_AUTO_RENAME
	   writes the next free name; DF_COLLISION_REPLACE replaces. DF_COLLISION_SKIP is refused. */
	df_collision_policy collisions;
	/* Opens dest afterwards when the setting show_results is on, even if the selection has changed. */
	bool show_results;
	/* Adds dest to the recent folders once the transfer succeeds. */
	bool remember;
	/* Hears the outcome on the UI thread, after the transfer is no longer pending. Null: the status bar. */
	void (*report)(dd_status status, dd_string title, dd_string message);
	/* When set, a worker first counts the items that would land on an existing one. With none the transfer runs as
	   collisions says; with any, ask hears how many on the UI thread, and nothing is written before
	   df_selection_transfer_answer. Null: collisions decides alone. */
	void (*ask)(bool is_move, size_t collisions, dd_string first_name);
} df_transfer_request;

/* Copies the selection and queues the work. DD_EXISTS while another transfer is pending; DD_NOT_FOUND for a
   selection with no files or folders. Reads request for the duration of the call. UI thread. */
dd_status df_view_state_queue_selection_transfer(df_view_state* self, const df_transfer_request* request);
/* Answers the question a pending transfer's ask put: DF_COLLISION_AUTO_RENAME or DF_COLLISION_REPLACE runs it with
   that policy; anything else ends it as DD_CANCELLED, which its report hears. DD_NOT_FOUND when no transfer waits for
   an answer. UI thread. */
dd_status df_selection_transfer_answer(df_collision_policy answer);
bool df_selection_transfer_pending(void);
void df_selection_transfer_discard_at_shutdown(void);
void df_set_during_detach_file_handles_for_test(void (*fn)(void));
void df_view_state_set_menu_open_for_test(bool open);

#ifdef __cplusplus
}
#endif

#endif
