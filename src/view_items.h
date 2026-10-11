// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Main thumbnail grid and list view. Displays file collections with thumbnail rendering,
// selection, and navigation, its scroll bar a minimap of the list. Also builds the selection detail
// pane, including the verbose metadata block tree, and the stack of panels a selection is presented
// as, which fullscreen shares; and the line above the results that says how a search was answered, or
// that the collection is being read the first time, with what it counts in the background.

#ifndef DF_VIEW_ITEMS_H
#define DF_VIEW_ITEMS_H

#include "df_base.h"
#include "model.h"
#include "model_search.h"
#include "ui_elements.h"
#include "ui_view.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_index_state;

/* ---- Media presentation -------------------------------------------------------------------------------------- */

/* What one selection is shown as, classified once for both the items view's media column and
   fullscreen so the two present it alike. */
typedef enum df_media_presentation_kind
{
	DF_MEDIA_PRES_NONE = 0,
	DF_MEDIA_PRES_PHOTO,
	DF_MEDIA_PRES_VIDEO,
	DF_MEDIA_PRES_COMPARISON,
	DF_MEDIA_PRES_COLLAGE,
	DF_MEDIA_PRES_SID,
	DF_MEDIA_PRES_TRACKER,
	DF_MEDIA_PRES_AUDIO,
	DF_MEDIA_PRES_C64_RUNNING,
	DF_MEDIA_PRES_C64_CARTRIDGE,
	DF_MEDIA_PRES_C64_DISK,
	DF_MEDIA_PRES_ARCHIVE,
	DF_MEDIA_PRES_DOCUMENT
} df_media_presentation_kind;

typedef struct df_media_presentation
{
	df_media_presentation_kind kind;
	/* A photo, a video, a running Commodore 64, a comparison or a collage: fullscreen gives it the screen and
	   floats the panel over it. Everything else is a stack of panels in fullscreen as in items. */
	bool picture;
	/* Content that can run on for screens: nothing is held above the fold, and the column scrolls
	   as one. */
	bool scrolls;
	bool has_below_bank;
	bool has_below_listing;
	bool document_truncated;
} df_media_presentation;

/* Classifies the current display_state for presentation in Items or Fullscreen. Reads state and
   display. UI thread. */
df_media_presentation df_classify_media_presentation(const df_view_state* state, const struct df_display_state* display,
                                                     bool fullscreen);
/* A viewer control's size in its view's pixels, as the viewer lays its pictures out: the model's zoom and each
   picture's decode are worked out in it. UI thread. */
ld_sizef df_view_viewer_port(const ui_view* view, const ui_control* ctl);
/* Points viewer v at the display's pictures, shown at zoom zs - fit is the scale that fits the primary picture to the
   viewer's pixels - and projected through pano, NULL or flat for a picture shown flat. UI thread. */
void df_view_sync_viewer(ui_viewer_state* v, const struct df_display_state* display, const df_zoom_view_state* zs,
                         double fit, const df_panorama_session* pano);
/* Takes what a viewer's UI_EV_VIEW settled on - fitted, actual size or a zoom about its centre - into z. Returns
   false, z unchanged, while the viewer shows no picture. UI thread. */
bool df_view_zoom_from_viewer(df_zoom_view_state* z, const ui_viewer_state* v);
/* The panorama session the window's viewers project the display's picture through: s's while the display shows a
   panorama through the sphere (df_display_state_is_panorama_projected), else NULL, flat. UI thread. */
const df_panorama_session* df_view_projected_panorama(const df_view_state* s, const struct df_display_state* display);
/* Takes what one of the window's viewers settled on into s's model: the camera it turned or zoomed through the sphere,
   or else its zoom, which ends a press's inspect; a panorama kept at 100% shows flat from then on. UI thread. */
void df_view_take_viewer(df_view_state* s, const ui_viewer_state* v);
/* The wheel over a picture that nothing under the pointer took (docs/zoom.md#the-wheel): each notch down shows the
   next item and each up the previous, Shift extending the selection; parts of a notch add up in *acc. Returns false,
   leaving the wheel to others, for a tilt, with Control, Alt or the system key, and with no display. UI thread. */
bool df_view_wheel_navigate(df_view_state* s, float* acc, const ui_input* in);
/* Whether at is over control c and c's scroller has more to show down it than room: a wheel turned there reads on,
   and at the end of what it shows stops rather than stepping to another item. UI thread. */
bool df_view_scrolls_at(const ui_control* c, const ui_scroller* sc, ld_pointf at);

/* The zoom navigator over a viewer (docs/zoom.md#the-navigator): the scale and the zoom's buttons, and the picture
   small with what the viewer shows outlined, at the viewer's top right. The viewer's hold is the navigator, so its
   pointer comes to the view and not to the picture. */
typedef struct df_zoom_nav
{
	df_animate_alpha alpha;
	df_zoom_overlay_layout layout; /* as last painted, in the viewer's dips */
	float top;                     /* dips at the viewer's top its owner keeps for its own controls */
	uint8_t hover;                 /* df_zoom_part */
	uint8_t pressed;               /* df_zoom_part a held press began on */
	bool shown;
	bool readout_only;
	bool inspect;
	bool other_screen;
} df_zoom_nav;

/* Shows or hides the navigator over viewer viewer_id of view for s's display, as the viewer v was just synced, and
   asks the viewer for the paint over its picture while it shows. other_screen: v is the other screen's, at that
   screen's zoom. top: the dips at the viewer's top the navigator stays below. UI thread. */
void df_zoom_nav_sync(df_zoom_nav* nav, ui_view* view, uint32_t viewer_id, ui_viewer_state* v, const df_view_state* s,
                      bool other_screen, float top);
/* Draws the navigator for the viewer's UI_EV_PAINT over its picture and lays out the hold from it. UI thread. */
void df_zoom_nav_paint(df_zoom_nav* nav, const ui_paint_event* p, ui_viewer_state* v, df_view_state* s);
/* The viewer's UI_EV_POINTER over the hold: a press on the picture moves the zoom there, and a button acts when
   released over itself. Returns false, the pointer left to others, while the navigator is hidden. UI thread. */
bool df_zoom_nav_pointer(df_zoom_nav* nav, ui_view* view, uint32_t viewer_id, ui_viewer_state* v, df_view_state* s,
                         const ui_input* in);
/* Fades the navigator in or out as the pointer moves or rests; from the view's timer. UI thread. */
void df_zoom_nav_tick(df_zoom_nav* nav, ui_view* view, uint32_t viewer_id, ui_viewer_state* v, const df_view_state* s);
/* Hides the navigator and frees the viewer's hold. */
void df_zoom_nav_clear(df_zoom_nav* nav, ui_viewer_state* v);

void df_view_items_paint_collage(const ui_paint_event* paint, df_view_state* state);
void df_view_items_paint_rotation(const ui_paint_event* paint, df_view_state* s, ld_rect before, ld_rect after,
                                  draw_simple_transform turn);
bool df_display_has_verbose_metadata_for_test(const df_view_state* state, const struct df_display_state* display);

/* ---- Search notice (docs/product.md#navigation-and-search) ---------------------------------------------------- */

/* What a background pass finds out for the line that says how a search was answered. Each count is
   omitted (has_* = false) where only walking folders could give it, or while the collection is read. */
typedef struct df_search_notice_facts
{
	bool has_term_count[2];
	uint64_t term_count[2];
	bool has_either_count;
	uint64_t either_count;

	bool folder_known;
	bool folder_has_files;
	bool folder_has_subfolders;
	bool has_subfolders_count;
	uint64_t subfolders_count;

	bool has_listed_count;
	uint64_t listed_count;
	bool has_occasion_count;
	uint64_t occasion_count;
} df_search_notice_facts;

/* The line above Items' results, or in its empty state, and the button that is its way out. */
typedef struct df_search_notice
{
	char text[DF_LINE_CAP];
	char action[DF_LINE_CAP];
	df_search action_search;
	bool has_text;
	bool has_action;
} df_search_notice;

/* Whether the line for search waits on a background pass, and so whether one is worth asking for.
   Reads search and df_setting()->language. UI thread. */
bool df_search_notice_needs_facts(const df_search* search, bool listed_nothing);

/* Runs the background pass: never on the UI thread, since it counts searches and reads the index's
   folders. language is the interface language read on the UI thread. */
df_search_notice_facts df_find_search_notice_facts(struct df_index_state* index, const df_search* search,
                                                   bool listed_nothing, bool reading, dd_string language,
                                                   const df_cancel* cancel, uint32_t cancel_gen);

/* Builds the notice for search from facts (which may be NULL while not yet answered). Returns true
   when a notice should be shown and writes it to *out. UI thread. */
bool df_make_search_notice(const df_search* search, bool listed_nothing, const df_search_notice_facts* facts,
                           df_search_notice* out);

/* ---- View operations ----------------------------------------------------------------------------------------- */

/* Operations table for the Items view (DF_VIEW_TYPE_ITEMS). Defined in view_items.c. */
extern const df_view_ops df_view_items_ops;

/* Stop borrowing s's listing storage before the model clears, rebuilds or frees it. Does nothing unless the gallery is
   bound over s's listing. UI thread. */
void df_view_items_unbind_listing(const df_view_state* s);

/* Applies the current thumbnail size without rebuilding the listing. UI thread. */
void df_view_items_sync_thumbnail_size(void);

/* Gives the keyboard to the list of files, empty or not, or to a running Commodore 64; false where it does not show. UI thread. */
bool df_view_items_focus_list(void);

/* Called by app.c's tick to advance first-read collection polling and thumbnail retries while Items
   is active. UI thread. */
void df_view_items_tick(df_view_state* state, double time_now);
void df_view_items_update_playback(const df_view_state* state);
void df_view_items_video_frame_changed(const struct df_display_state* display);
void df_view_items_c64_frame_changed(const df_view_state* state);

/* Releases the thumbnails beyond the tiles shown and half a page either side when they have moved half a page since the
   last trim, show another listing, or the store is over its budget - or always, when force is set. UI thread. */
void df_view_items_trim_offscreen(df_view_state* s, bool force);
/* The tile collection's control id, for tests to address its events. */
uint32_t df_view_items_tiles_id_for_tests(void);
void df_view_items_show_hover_frame(df_view_state* state, uint64_t key, int64_t timestamp, const df_image* frame,
                                    bool poster_changed);
struct ui_slider_state;
typedef struct df_media_clocks
{
	char elapsed[32];
	char duration[32];
	int32_t elapsed_seconds;
	int32_t duration_seconds;
} df_media_clocks;

/* Update only changed transport values. The clocks can be shared by two layouts of the same view. */
void df_media_update_timeline(const df_view_state* s, ui_view* view, df_media_clocks* clocks, uint32_t elapsed_id,
                              uint32_t duration_id, uint32_t scrubber_id);
void df_media_timeline_pointer(df_view_state* s, ui_view* view, const ui_event* event);
uint32_t df_media_timeline_tooltip(const df_view_state* s, const struct ui_slider_state* slider, ui_reply* reply);
uint32_t df_media_options_tooltip(const df_view_state* s, ui_reply* reply);
uint32_t df_view_items_reply_thumbnail(df_view_state* s, uint64_t key, ui_reply* reply, bool hover);

const df_keyboard_region* df_view_items_keyboard_region(df_keyboard_area area);

typedef struct df_media_column_item
{
	ld_size desired;
	bool is_media;
	ld_rect bounds;
} df_media_column_item;

int32_t df_layout_media_column(df_media_column_item* const* priority, size_t priority_count,
                               df_media_column_item* const* detail, size_t detail_count,
                               df_media_column_item* const* all, size_t all_count, ld_rect pane,
                               df_media_column_item* media);
int32_t df_view_items_test_drag_for(df_view_state* state, int32_t scenario);
void df_view_items_test_pointer_release(df_view_state* state, uint64_t key, bool with_press);
/* Whether the tiles show item_key: it is in the range they last reported, in a section that is not collapsed. */
bool df_view_items_is_visible(uint64_t item_key);
void df_view_items_make_visible(uint64_t item_key);
void df_view_items_sync_selection(const df_view_state* s);
/* A view state about to be freed: the items view stops reading it, drops the window and the marks it made in its
   listing, and forgets the cached tile textures, removing them from its texture table when they are in it. UI
   thread. */
void df_view_items_forget_model(const df_view_state* s);
/* Readies the surfaces of the window's tiles and of the items the display shows, for when they were released. */
void df_view_items_stage_visible_thumbnails(void);
/* Coalesces staged thumbnail changes for the bound Items gallery. UI thread. */
bool df_view_items_note_thumbnail_stage(uint64_t key, bool has_surface);
/* Repaints staged thumbnails once per pass, or discards paint work superseded by a relayout. UI thread. */
bool df_view_items_paint_staged_thumbnails(bool paint_only);
void df_view_items_line_up(bool primary, bool shift);
void df_view_items_line_down(bool primary, bool shift);
dd_string df_view_items_reading_line_for_test(void);
/* The view state the items view keeps to read, NULL when it keeps none. */
const df_view_state* df_view_items_model_for_tests(void);
/* The bounds of the media pane's viewer and of the zoom viewer that takes the view while zoomed, in dips. */
void df_view_items_viewer_bounds_for_tests(ld_rectf* out_media, ld_rectf* out_zoom);
/* The zoom viewer, or else the media pane's, as each was last synced. */
const ui_viewer_state* df_view_items_viewer_for_tests(bool zoom);
/* The navigator over the zoom viewer. */
const df_zoom_nav* df_view_items_zoom_nav_for_tests(void);

#ifdef __cplusplus
}
#endif

#endif
