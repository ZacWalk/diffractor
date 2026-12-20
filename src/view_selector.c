// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Compact horizontal item selector used by edit and locate workflows, picked from by the pointer or, once
// Tab has brought the keyboard to it, by the arrows and Enter; its scroll bar maps where the selection is.

#include "view_selector.h"

#include "app.h"
#include "app_icons.h"
#include "app_settings.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/types.h"
#include "model.h"
#include "model_index.h"
#include "ui_elements.h"

enum
{
	SEL_ID_CANVAS = 1
};

typedef struct selector_item
{
	uint64_t key;
	df_item item; /* copy with retained folder */
	ld_rect bounds;
	draw_texture_ref texture;
	uint64_t texture_version; /* the version of the tile surface the texture was made from */
} selector_item;

typedef struct df_view_selector_state
{
	ui_view view;
	ui_canvas_state canvas;

	df_selector_filter_fn* filter_fn;
	void* filter_ctx;

	df_array items; /* selector_item */
	uint64_t selection_anchor;
	uint64_t key_item;
	uint64_t key_from;

	ld_size extent;
	float scale;
	int32_t scroll_x;
	int32_t content_width;
	int32_t gap;
	int32_t scrollbar_height;

	bool active;
	bool enabled;
	bool scroll_to_focus;
	bool has_focus_anchor;
	int32_t focus_anchor;

	bool tracking_item;
	bool dragging_item;
	uint64_t pressed_key;
	ld_pointf press_start;
	ld_pointf last_loc;

	bool tracking_scroll;
	bool scroll_hot;
	int32_t scroll_grab;
	uint64_t hot_key;

	/* The keys the strip asks the index to read, on screen first: the plan the index holds while the strip owns it. */
	df_array visible_keys; /* uint64_t */
} df_view_selector_state;

static const ui_def selector_def[] = {
	{.kind = UI_CANVAS,
     .id = SEL_ID_CANVAS,
     .grow = 1,
     .flags = UI_FOCUSABLE,
     .state = offsetof(df_view_selector_state, canvas)},
};

static df_view_selector_state state = {
	.view = {.def = selector_def,
             .count = (uint32_t)(sizeof selector_def / sizeof selector_def[0]),
             .size = (uint32_t)sizeof(df_view_selector_state),
             .name = DD_STR("selector")},
	.canvas = {.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_WHEEL | UI_CANVAS_KEYS | UI_CANVAS_SNAPSHOT},
	.enabled = true,
	.scale = 1.0f,
};

static bool state_initialized = false;
static df_view_state* test_model = NULL;

static inline df_view_state* selector_vs(void)
{
	return test_model != NULL ? test_model : df_view_state_instance();
}

void df_view_selector_set_model_for_tests(struct df_view_state* vs)
{
	test_model = vs;
}

static void ensure_init(void);

size_t df_view_selector_scrollbar_mark_count_for_test(void)
{
	ensure_init();
	const df_view_state* vs = selector_vs();
	const uint64_t focus_key = vs != NULL ? vs->focus_key : 0;
	const selector_item* items = (const selector_item*)state.items.p;
	size_t count = 0;
	for (size_t i = 0; i < state.items.count; ++i)
	{
		if (items[i].key == focus_key || df_item_is_selected(&items[i].item))
		{
			++count;
		}
	}
	return count;
}

static void ensure_init(void)
{
	if (state_initialized)
	{
		return;
	}
	state_initialized = true;
	df_array_init(&state.items, sizeof(selector_item));
	state.items.alloc = df_alloc_process();
	df_array_init(&state.visible_keys, sizeof(uint64_t));
	state.visible_keys.alloc = df_alloc_process();
	state.enabled = true;
	state.scale = 1.0f;
}

/* Gives up entry's texture: taken out of textures when there is a table, and forgotten either way. */
static void release_entry_texture(selector_item* entry, draw_textures* textures)
{
	if (entry->texture.generation != 0 && textures != NULL)
	{
		draw_textures_remove(textures, entry->texture);
	}
	memset(&entry->texture, 0, sizeof entry->texture);
	entry->texture_version = 0;
}

static void retire_entry_resources(selector_item* entry)
{
	df_view_state* vs = selector_vs();
	release_entry_texture(entry, vs != NULL ? vs->textures : NULL);
}

static void free_selector_items(df_array* items)
{
	selector_item* p = (selector_item*)items->p;
	for (size_t i = 0; i < items->count; ++i)
	{
		retire_entry_resources(&p[i]);
		if (p[i].item.folder != NULL)
		{
			df_index_folder_release(p[i].item.folder);
			p[i].item.folder = NULL;
		}
	}
	df_array_clear(items);
}

/* ---- Geometry & scrolling ------------------------------------------------------------------------------------ */

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
	if (v < lo)
	{
		return lo;
	}
	if (v > hi)
	{
		return hi;
	}
	return v;
}

static inline ld_rect rect_xywh(int32_t x, int32_t y, int32_t w, int32_t h)
{
	return (ld_rect){x, y, x + w, y + h};
}

static inline int32_t rect_w(ld_rect r)
{
	return r.right - r.left;
}

static inline int32_t rect_h(ld_rect r)
{
	return r.bottom - r.top;
}

static bool rect_contains_pt(ld_rect r, int32_t x, int32_t y)
{
	return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

static bool can_scroll(void)
{
	return state.content_width > state.extent.width && state.extent.width > 0;
}

static void clamp_scroll(void)
{
	const int32_t max_scroll = state.content_width > state.extent.width ? state.content_width - state.extent.width : 0;
	state.scroll_x = clamp_i32(state.scroll_x, 0, max_scroll);
}

static ld_rect scrollbar_bounds(void)
{
	const int32_t pad = state.scrollbar_height / 4 > 2 ? state.scrollbar_height / 4 : 2;
	return rect_xywh(pad, state.extent.height - state.scrollbar_height + pad, state.extent.width - pad * 2,
	                 state.scrollbar_height - pad * 2);
}

static ld_rect scrollbar_thumb_bounds(void)
{
	const ld_rect track = scrollbar_bounds();
	const int32_t track_w = rect_w(track);
	const int32_t track_h = rect_h(track);
	if (state.content_width <= 0 || track_w <= 0)
	{
		return track;
	}
	const int32_t min_w = state.scrollbar_height * 3;
	const int32_t prop_w = (int32_t)(((int64_t)track_w * state.extent.width) / state.content_width);
	const int32_t thumb_w = prop_w > min_w ? prop_w : min_w;
	const int32_t clamped_w = thumb_w < track_w ? thumb_w : track_w;
	const int32_t travel = track_w - clamped_w;
	const int32_t max_scroll = state.content_width > state.extent.width ? state.content_width - state.extent.width : 1;
	const int32_t left = track.left + (travel > 0 ? (int32_t)(((int64_t)state.scroll_x * travel) / max_scroll) : 0);
	return rect_xywh(left, track.top, clamped_w, track_h);
}

static void scroll_to_show_entry(const selector_item* entry)
{
	if (entry->bounds.left < state.scroll_x)
	{
		state.scroll_x = entry->bounds.left - state.gap;
	}
	else if (entry->bounds.right > state.scroll_x + state.extent.width)
	{
		state.scroll_x = entry->bounds.right - state.extent.width + state.gap;
	}
	clamp_scroll();
}

static ld_rect resource_logical_bounds(void)
{
	const int32_t inf = state.extent.width / 2;
	return rect_xywh(state.scroll_x - inf, 0, state.extent.width + inf * 2, state.extent.height);
}

static void retire_off_band_resources(void)
{
	if (state.extent.width <= 0 || state.extent.height <= 0)
	{
		return;
	}
	const ld_rect logical = resource_logical_bounds();
	selector_item* p = (selector_item*)state.items.p;
	for (size_t i = 0; i < state.items.count; ++i)
	{
		if (!ld_rect_intersects(p[i].bounds, logical) && p[i].texture.generation != 0)
		{
			retire_entry_resources(&p[i]);
		}
	}
}

/* Takes back the VISIBLE marks the strip set on the listing, so neither a trim nor a retry is held by an entry the
   strip no longer shows. The next layout marks what it shows again. */
static void clear_visible_marks(void)
{
	if (state.items.count == 0)
	{
		return;
	}
	df_view_state* vs = selector_vs();
	if (vs == NULL)
	{
		return;
	}
	const selector_item* p = (const selector_item*)state.items.p;
	for (size_t i = 0; i < state.items.count; ++i)
	{
		df_item* li = df_listing_find(&vs->listing, p[i].key);
		if (li != NULL)
		{
			df_item_set_visible(li, false);
		}
	}
}

static void push_visible_key(uint64_t key)
{
	uint64_t* slot = (uint64_t*)df_array_push(&state.visible_keys);
	if (slot != NULL)
	{
		*slot = key;
	}
}

/* Marks the band the strip shows and asks the index for its thumbnails as the items view does, those on screen
   first: the index asks the database for what it holds and reads the rest on the thumbnailing threads, so neither a
   tile waiting on the database nor the picture the view loads waits on the other. The band's surfaces are readied
   before its tiles scroll in; the shown ones ask for their own as they paint. */
static void update_visible_items(void)
{
	if (!state.active || state.extent.width <= 0 || state.extent.height <= 0)
	{
		return;
	}
	df_view_state* vs = selector_vs();
	const ld_rect logical = resource_logical_bounds();
	const ld_rect shown = rect_xywh(state.scroll_x, 0, state.extent.width, state.extent.height);
	df_array_clear(&state.visible_keys);
	selector_item* p = (selector_item*)state.items.p;
	for (size_t i = 0; i < state.items.count; ++i)
	{
		const bool in_band = ld_rect_intersects(p[i].bounds, logical);
		df_item* li = df_listing_find(&vs->listing, p[i].key);
		if (li != NULL)
		{
			df_item_set_visible(li, in_band);
			if (in_band && ld_rect_intersects(p[i].bounds, shown))
			{
				push_visible_key(p[i].key);
			}
		}
	}
	for (size_t i = 0; i < state.items.count; ++i)
	{
		if (ld_rect_intersects(p[i].bounds, logical) && !ld_rect_intersects(p[i].bounds, shown))
		{
			push_visible_key(p[i].key);
		}
	}
	if (vs->item_index != NULL)
	{
		df_index_state_load_visible_thumbnails(vs->item_index, &state, &state.visible_keys);
	}
	for (size_t i = 0; i < state.visible_keys.count; ++i)
	{
		df_item* li = df_listing_find(&vs->listing, *(const uint64_t*)df_array_at(&state.visible_keys, i));
		if (li != NULL && df_item_tile_surface(li).needs_stage)
		{
			df_item_stage_thumbnail_surface(li, false);
		}
	}
	retire_off_band_resources();
}

static const selector_item* find_entry_by_key(uint64_t key, size_t* out_idx)
{
	if (key == 0)
	{
		return NULL;
	}
	const selector_item* p = (const selector_item*)state.items.p;
	for (size_t i = 0; i < state.items.count; ++i)
	{
		if (p[i].key == key)
		{
			if (out_idx != NULL)
			{
				*out_idx = i;
			}
			return &p[i];
		}
	}
	return NULL;
}

static bool focus_screen_left(int32_t* out_left)
{
	const uint64_t fk = selector_vs()->focus_key;
	const selector_item* e = find_entry_by_key(fk, NULL);
	if (e == NULL || rect_w(e->bounds) <= 0 || rect_h(e->bounds) <= 0)
	{
		return false;
	}
	const int32_t left = e->bounds.left - state.scroll_x;
	if (left >= state.extent.width || left + rect_w(e->bounds) <= 0)
	{
		return false;
	}
	*out_left = left;
	return true;
}

static void rebuild_items(void)
{
	if (!state.active)
	{
		return;
	}

	const df_view_state* vs = selector_vs();
	df_array ordered;
	df_array_init(&ordered, sizeof(df_item));
	(void)df_array_reserve(&ordered, vs->listing.order.count);

	for (size_t i = 0; i < vs->listing.order.count; ++i)
	{
		const df_item* item = df_listing_at_order(&vs->listing, i);
		if (item != NULL && (state.filter_fn == NULL || state.filter_fn(state.filter_ctx, item)))
		{
			df_item* dst = (df_item*)df_array_push(&ordered);
			if (dst != NULL)
			{
				*dst = *item;
			}
		}
	}

	bool same = state.items.count == ordered.count;
	if (same)
	{
		selector_item* sp = (selector_item*)state.items.p;
		const df_item* op = (const df_item*)ordered.p;
		for (size_t i = 0; i < ordered.count; ++i)
		{
			if (sp[i].key != op[i].key)
			{
				same = false;
				break;
			}
			if (sp[i].item.modified != op[i].modified)
			{
				retire_entry_resources(&sp[i]);
				sp[i].item.modified = op[i].modified;
			}
			sp[i].item.ui_state = op[i].ui_state;
			sp[i].item.width = op[i].width;
			sp[i].item.height = op[i].height;
			sp[i].item.orientation = op[i].orientation;
		}
	}

	if (!same)
	{
		clear_visible_marks();
		int32_t fl = 0;
		if (!state.has_focus_anchor && focus_screen_left(&fl))
		{
			state.has_focus_anchor = true;
			state.focus_anchor = fl;
		}

		df_hash old_map;
		df_hash_init(&old_map);
		selector_item* old_p = (selector_item*)state.items.p;
		for (size_t i = 0; i < state.items.count; ++i)
		{
			(void)df_hash_put(&old_map, old_p[i].key, (uint64_t)(i + 1));
		}

		df_array rebuilt;
		df_array_init(&rebuilt, sizeof(selector_item));
		rebuilt.alloc = df_alloc_process();
		(void)df_array_reserve(&rebuilt, ordered.count);
		const df_item* op = (const df_item*)ordered.p;

		for (size_t i = 0; i < ordered.count; ++i)
		{
			selector_item* dst = (selector_item*)df_array_push(&rebuilt);
			if (dst == NULL)
			{
				break;
			}
			uint64_t idx_p1 = 0;
			if (df_hash_get(&old_map, op[i].key, &idx_p1) && idx_p1 > 0)
			{
				const size_t oi = (size_t)(idx_p1 - 1);
				*dst = old_p[oi];
				memset(&old_p[oi], 0, sizeof(selector_item));
				if (dst->item.modified != op[i].modified)
				{
					retire_entry_resources(dst);
				}
				if (dst->item.folder != NULL)
				{
					df_index_folder_release(dst->item.folder);
				}
				dst->item = op[i];
				if (dst->item.folder != NULL)
				{
					(void)df_index_folder_retain(dst->item.folder);
				}
			}
			else
			{
				dst->key = op[i].key;
				dst->item = op[i];
				if (dst->item.folder != NULL)
				{
					(void)df_index_folder_retain(dst->item.folder);
				}
			}
		}

		free_selector_items(&state.items);
		df_array_free(&state.items);
		state.items = rebuilt;
		df_hash_free(&old_map);
	}

	df_array_free(&ordered);
}

static void layout_strip(ld_size extent)
{
	if (state.filter_fn != NULL)
	{
		const selector_item* p = (const selector_item*)state.items.p;
		for (size_t i = 0; i < state.items.count; ++i)
		{
			if (!state.filter_fn(state.filter_ctx, &p[i].item))
			{
				rebuild_items();
				break;
			}
		}
	}

	bool anchored = state.has_focus_anchor;
	int32_t anchor_left = state.focus_anchor;
	if (!anchored && (extent.width != state.extent.width || extent.height != state.extent.height))
	{
		anchored = focus_screen_left(&anchor_left);
	}
	state.has_focus_anchor = false;

	state.extent = extent;
	state.gap = 6;
	const int32_t outer_pad = 8;
	const int32_t text_h = 18;
	state.scrollbar_height = 0;

	for (int pass = 0; pass < 2; ++pass)
	{
		const int32_t tile_h = extent.height - outer_pad * 2 - state.scrollbar_height > 1
		                           ? extent.height - outer_pad * 2 - state.scrollbar_height
		                           : 1;
		const int32_t tile_w = tile_h - text_h / 2 > 72 ? tile_h - text_h / 2 : 72;
		const int32_t img_h = tile_h - text_h - 4 > 1 ? tile_h - text_h - 4 : 1;
		const int32_t img_w = img_h * 4 / 3 < tile_w ? img_h * 4 / 3 : tile_w;
		const int32_t item_w = tile_w > img_w ? tile_w : img_w;

		int32_t x = outer_pad;
		selector_item* p = (selector_item*)state.items.p;
		for (size_t i = 0; i < state.items.count; ++i)
		{
			p[i].bounds = rect_xywh(x, outer_pad, item_w, tile_h);
			x += item_w + state.gap;
		}
		state.content_width = x - state.gap + outer_pad > 0 ? x - state.gap + outer_pad : 0;

		const int32_t req_h = state.content_width > extent.width ? 10 : 0;
		if (req_h == state.scrollbar_height)
		{
			break;
		}
		state.scrollbar_height = req_h;
	}

	const selector_item* focus = find_entry_by_key(selector_vs()->focus_key, NULL);
	if (focus != NULL && extent.width > 0)
	{
		if (anchored)
		{
			state.scroll_x = focus->bounds.left - anchor_left;
		}
		if (anchored || state.scroll_to_focus)
		{
			scroll_to_show_entry(focus);
		}
	}
	if (extent.width > 0)
	{
		state.scroll_to_focus = false;
	}
	clamp_scroll();
	update_visible_items();
}

/* ---- Canvas painting & input --------------------------------------------------------------------------------- */

static void paint_strip(const ui_paint_event* p)
{
	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	state.scale = s;
	const ld_size dip_ext = {(int32_t)((float)rect_w(p->pixels) / s), (int32_t)((float)rect_h(p->pixels) / s)};
	if (dip_ext.width != state.extent.width || dip_ext.height != state.extent.height)
	{
		layout_strip(dip_ext);
	}

	const uint64_t focus_key = selector_vs()->focus_key;
	const float alpha = state.enabled ? 1.0f : 0.5f;
	const uint8_t a8 = (uint8_t)(alpha * 255.0f);
	const draw_color fg = draw_color_rgba8(235, 235, 235, a8);
	const draw_color sel_bg = draw_color_rgba8(0, 120, 215, (uint32_t)(alpha * 140.0f));
	const draw_color hover_bg = draw_color_rgba8(255, 255, 255, (uint32_t)(alpha * 30.0f));
	const draw_color focus_border = draw_color_rgba8(0, 120, 215, a8);

	const int32_t ox = p->pixels.left;
	const int32_t oy = p->pixels.top;
	const int32_t text_h_px = (int32_t)(18.0f * s);
	const int32_t pad_px = (int32_t)(4.0f * s);

	draw_font font = 0;
	(void)draw_font_make(p->text, &(draw_font_desc){.family = df_cs("Segoe UI"), .size = 12.0f * s}, &font);

	selector_item* items = (selector_item*)state.items.p;
	for (size_t i = 0; i < state.items.count; ++i)
	{
		selector_item* entry = &items[i];
		const int32_t bx = entry->bounds.left - state.scroll_x;
		const int32_t bw_dip = rect_w(entry->bounds);
		const int32_t bh_dip = rect_h(entry->bounds);
		if (bx + bw_dip <= 0 || bx >= state.extent.width)
		{
			continue;
		}

		const ld_rect px_b = rect_xywh(ox + (int32_t)((float)bx * s), oy + (int32_t)((float)entry->bounds.top * s),
		                               (int32_t)((float)bw_dip * s), (int32_t)((float)bh_dip * s));

		const bool is_focus = entry->key == focus_key;
		const bool is_selected = df_item_is_selected(&entry->item);
		const bool is_hover = entry->key == state.hot_key;

		if (is_selected)
		{
			draw_list_fill_rounded_rect(p->rec, px_b, pad_px, sel_bg);
		}
		else if (is_hover || is_focus)
		{
			draw_list_fill_rounded_rect(p->rec, px_b, pad_px, hover_bg);
		}

		const ld_rect img_b = rect_xywh(px_b.left + pad_px, px_b.top + pad_px, rect_w(px_b) - pad_px * 2,
		                                rect_h(px_b) - pad_px * 3 - text_h_px);

		/* The tile's shared surface - its cover art's, else its thumbnail's - put once for each version of it, marked
		   upright as a renderer may refuse one that is not, and turned by the quad it is drawn through. */
		df_item* li = df_listing_find(&selector_vs()->listing, entry->key);
		const df_tile_surface tile = li != NULL ? df_item_request_tile_surface(li) : (df_tile_surface){0};
		draw_textures* textures = selector_vs()->textures;
		if (tile.surface != NULL && textures != NULL &&
		    (entry->texture.generation == 0 || entry->texture_version != tile.version ||
		     draw_textures_get(textures, entry->texture) == NULL))
		{
			retire_entry_resources(entry);
			dd_image_view v = df_image_view(tile.surface);
			v.orientation = DD_ORIENTATION_TOP_LEFT;
			if (draw_textures_put(textures, v, &entry->texture) == DD_OK)
			{
				entry->texture_version = tile.version;
			}
		}

		if (entry->texture.generation != 0 && tile.surface != NULL)
		{
			const dd_orientation o = df_setting()->show_rotated ? tile.surface->orientation : DD_ORIENTATION_TOP_LEFT;
			const ld_rect dst = df_view_selector_thumbnail_destination((ld_size){tile.surface->pixels.width,
			                                                                     tile.surface->pixels.height},
			                                                           img_b, o, df_setting()->show_rotated);
			const draw_quad quad = df_oriented_quad(dst, o);
			draw_list_image_quad(p->rec, entry->texture, &quad, (ld_rect){0, 0, 0, 0}, alpha, DRAW_SAMPLER_BILINEAR);
		}

		if (font != 0 && entry->item.name.len > 0)
		{
			const ld_rect text_b = rect_xywh(px_b.left + pad_px, px_b.bottom - text_h_px - pad_px,
			                                 rect_w(px_b) - pad_px * 2, text_h_px);
			const draw_text_layout* layout = NULL;
			if (draw_text_layout_build(p->text, p->scratch, font, DRAW_TEXT_SINGLE_LINE_CENTRE, entry->item.name,
			                           rect_w(text_b), rect_h(text_b), &layout) == DD_OK &&
			    layout != NULL)
			{
				draw_list_text(p->rec, layout, (ld_point){text_b.left, text_b.top}, fg, (draw_highlight_view){0, 0});
			}
		}

		if (is_focus)
		{
			const int32_t bw = (int32_t)(2.0f * s);
			const ld_rect inner = rect_xywh(px_b.left + bw, px_b.top + bw, rect_w(px_b) - bw * 2,
			                                rect_h(px_b) - bw * 2);
			draw_list_fill_border(p->rec, inner, px_b, focus_border, focus_border);
		}
	}

	if (can_scroll())
	{
		const ld_rect track = scrollbar_bounds();
		const ld_rect thumb = scrollbar_thumb_bounds();
		const ld_rect px_track = rect_xywh(ox + (int32_t)((float)track.left * s), oy + (int32_t)((float)track.top * s),
		                                   (int32_t)((float)rect_w(track) * s), (int32_t)((float)rect_h(track) * s));
		const bool hot = state.scroll_hot || state.tracking_scroll;
		const int32_t width_px = (int32_t)((float)rect_w(thumb) * s);
		const int32_t track_height = rect_h(px_track);
		const int32_t grip_height = (int32_t)((hot ? 7.0f : 3.0f) * s + 0.5f);
		const int32_t height_px = clamp_i32(grip_height, 1, track_height > 0 ? track_height : 1);
		const ld_rect px_thumb = rect_xywh(ox + (int32_t)((float)thumb.left * s),
		                                   px_track.top + (track_height - height_px) / 2, width_px, height_px);
		draw_list_fill_rounded_rect(p->rec, px_track, rect_h(px_track) / 2,
		                            draw_color_rgba8(255, 255, 255, (uint32_t)(alpha * 38.0f)));
		draw_list_fill_rounded_rect(p->rec, px_thumb, rect_h(px_thumb) / 2,
		                            draw_color_rgba8(255, 255, 255, (uint32_t)(alpha * (hot ? 190.0f : 140.0f))));

		/* Blue selection/focus marks along the track. */
		const int32_t max_scroll = state.content_width - state.extent.width;
		const int32_t travel = rect_w(track) - rect_w(thumb);
		if (max_scroll > 0 && travel > 0)
		{
			const int32_t mark_w = (int32_t)(2.0f * s) > 1 ? (int32_t)(2.0f * s) : 1;
			for (size_t i = 0; i < state.items.count; ++i)
			{
				const selector_item* entry = &items[i];
				if (entry->key == focus_key || df_item_is_selected(&entry->item))
				{
					const int32_t cx = entry->bounds.left + rect_w(entry->bounds) / 2;
					const int32_t target_scroll = clamp_i32(cx - state.extent.width / 2, 0, max_scroll);
					const int32_t mx = track.left + rect_w(thumb) / 2 +
					                   (int32_t)(((int64_t)target_scroll * travel) / max_scroll);
					const ld_rect mark = rect_xywh(ox + (int32_t)((float)mx * s), px_track.top, mark_w,
					                               rect_h(px_track));
					draw_list_fill_rect(p->rec, mark, focus_border);
				}
			}
		}
	}
}

static void scroll_by(int32_t delta_x)
{
	if (delta_x == 0)
	{
		return;
	}
	state.scroll_x += delta_x;
	clamp_scroll();
	update_visible_items();
	if (ui_view_shown(&state.view))
	{
		ui_update(&state.view, SEL_ID_CANVAS);
	}
}

static void scrollbar_to(int32_t x)
{
	const ld_rect track = scrollbar_bounds();
	const ld_rect thumb = scrollbar_thumb_bounds();
	const int32_t travel = rect_w(track) - rect_w(thumb) > 1 ? rect_w(track) - rect_w(thumb) : 1;
	const int32_t clamped = clamp_i32(x - track.left, 0, travel);
	state.scroll_x = (int32_t)(((int64_t)clamped * (state.content_width - state.extent.width)) / travel);
	clamp_scroll();
	update_visible_items();
	if (ui_view_shown(&state.view))
	{
		ui_update(&state.view, SEL_ID_CANVAS);
	}
}

static const selector_item* item_from_loc(ld_pointf loc)
{
	const int32_t lx = (int32_t)loc.x + state.scroll_x;
	const int32_t ly = (int32_t)loc.y;
	const selector_item* p = (const selector_item*)state.items.p;
	for (size_t i = 0; i < state.items.count; ++i)
	{
		if (rect_contains_pt(p[i].bounds, lx, ly))
		{
			return &p[i];
		}
	}
	return NULL;
}

static const selector_item* key_entry(void)
{
	const uint64_t focus = selector_vs()->focus_key;
	if (state.key_from == focus && state.key_item != 0)
	{
		const selector_item* ke = find_entry_by_key(state.key_item, NULL);
		if (ke != NULL)
		{
			return ke;
		}
	}
	const selector_item* fe = find_entry_by_key(focus, NULL);
	if (fe != NULL)
	{
		return fe;
	}
	return state.items.count > 0 ? (const selector_item*)state.items.p : NULL;
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

ui_view* df_view_selector_view(void)
{
	ensure_init();
	return &state.view;
}

void df_view_selector_set_filter(df_selector_filter_fn* fn, void* ctx)
{
	ensure_init();
	state.filter_fn = fn;
	state.filter_ctx = ctx;
}

void df_view_selector_activate(ld_size extent)
{
	ensure_init();
	state.active = true;
	state.extent = extent;
	rebuild_items();
	if (state.extent.width > 0 && state.extent.height > 0)
	{
		layout_strip(state.extent);
	}
	state.scroll_to_focus = true;
	df_view_selector_make_visible(selector_vs()->focus_key);
	if (ui_view_shown(&state.view))
	{
		ui_update(&state.view, SEL_ID_CANVAS);
	}
}

void df_view_selector_deactivate(void)
{
	ensure_init();
	state.active = false;
	df_view_state* vs = selector_vs();
	if (vs != NULL && vs->item_index != NULL)
	{
		df_index_state_clear_visible_thumbnails(vs->item_index, &state);
	}
	df_array_clear(&state.visible_keys);
	clear_visible_marks();
	free_selector_items(&state.items);
	state.selection_anchor = 0;
	state.key_item = 0;
	state.key_from = 0;
	state.scroll_x = 0;
	state.content_width = 0;
	state.scroll_to_focus = false;
	state.has_focus_anchor = false;
}

void df_view_selector_refresh(void)
{
	ensure_init();
	rebuild_items();
	if (state.extent.width > 0 && state.extent.height > 0)
	{
		layout_strip(state.extent);
	}
	if (ui_view_shown(&state.view))
	{
		ui_update(&state.view, SEL_ID_CANVAS);
	}
}

void df_view_selector_items_changed(bool path_changed)
{
	ensure_init();
	rebuild_items();
	if (path_changed)
	{
		state.scroll_x = 0;
		state.has_focus_anchor = false;
	}
	/* Laid out again, so the entries the listing brought have places, and the band they fill is asked for. */
	if (state.active && state.extent.width > 0 && state.extent.height > 0)
	{
		layout_strip(state.extent);
	}
	if (ui_view_shown(&state.view))
	{
		ui_update(&state.view, SEL_ID_CANVAS);
	}
}

void df_view_selector_display_changed(void)
{
	ensure_init();
	if (ui_view_shown(&state.view))
	{
		ui_update(&state.view, SEL_ID_CANVAS);
	}
}

void df_view_selector_enable(bool enabled)
{
	ensure_init();
	if (state.enabled == enabled)
	{
		return;
	}
	state.enabled = enabled;
	ui_enable(&state.view, SEL_ID_CANVAS, enabled);
}

bool df_view_selector_is_enabled(void)
{
	return state.enabled;
}

bool df_view_selector_has_items(void)
{
	return state.items.count > 0;
}

void df_view_selector_make_visible(uint64_t item_key)
{
	if (item_key == 0 || state.extent.width <= 0)
	{
		return;
	}
	const selector_item* entry = find_entry_by_key(item_key, NULL);
	if (entry == NULL)
	{
		return;
	}
	const int32_t prev = state.scroll_x;
	scroll_to_show_entry(entry);
	update_visible_items();
	if (state.scroll_x != prev && ui_view_shown(&state.view))
	{
		ui_update(&state.view, SEL_ID_CANVAS);
	}
}

void df_view_selector_reset_selection_anchor(void)
{
	state.selection_anchor = 0;
}

void df_view_selector_set_selection_anchor(uint64_t item_key)
{
	state.selection_anchor = item_key;
}

dd_status df_view_selector_selection_range(uint64_t item_key, df_item_set* out)
{
	size_t item_pos = 0;
	const selector_item* item_entry = find_entry_by_key(item_key, &item_pos);
	if (item_entry == NULL || out == NULL)
	{
		return DD_NOT_FOUND;
	}

	size_t anchor_pos = item_pos;
	if (find_entry_by_key(state.selection_anchor, &anchor_pos) == NULL)
	{
		(void)find_entry_by_key(selector_vs()->focus_key, &anchor_pos);
	}

	const size_t first = anchor_pos < item_pos ? anchor_pos : item_pos;
	const size_t last = anchor_pos > item_pos ? anchor_pos : item_pos;
	const selector_item* p = (const selector_item*)state.items.p;

	dd_status st = df_item_set_add(out, &p[item_pos].item);
	if (st != DD_OK)
	{
		return st;
	}
	for (size_t i = first; i <= last; ++i)
	{
		if (i != item_pos)
		{
			st = df_item_set_add(out, &p[i].item);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}
	return DD_OK;
}

ld_rect df_view_selector_thumbnail_destination(ld_size texture_dimensions, ld_rect image_bounds,
                                               dd_orientation orientation, bool show_rotated)
{
	int32_t tw = texture_dimensions.width;
	int32_t th = texture_dimensions.height;
	const int32_t bw = rect_w(image_bounds);
	const int32_t bh = rect_h(image_bounds);
	if (tw <= 0 || th <= 0 || bw <= 0 || bh <= 0)
	{
		return image_bounds;
	}
	if (show_rotated && dd_orientation_swaps_axes(orientation))
	{
		const int32_t tmp = tw;
		tw = th;
		th = tmp;
	}
	const double sx = (double)bw / (double)tw;
	const double sy = (double)bh / (double)th;
	const double sc = sx < sy ? sx : sy;
	const int32_t dw = (int32_t)((double)tw * sc + 0.5);
	const int32_t dh = (int32_t)((double)th * sc + 0.5);
	return rect_xywh(image_bounds.left + (bw - dw) / 2, image_bounds.top + (bh - dh) / 2, dw, dh);
}

/* ---- View callback ------------------------------------------------------------------------------------------- */

uint32_t df_view_selector_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)view;
	ensure_init();

	if (e->type == UI_EV_PAINT && e->id == SEL_ID_CANVAS)
	{
		paint_strip(&e->in.paint);
		return UI_DONE;
	}

	if (e->type == UI_EV_POINTER && e->id == SEL_ID_CANVAS)
	{
		const ui_input* in = &e->in.input;
		if (in->kind == UI_IN_WHEEL)
		{
			const int32_t d = (int32_t)(in->delta.y != 0.0f ? -in->delta.y : in->delta.x);
			scroll_by(d);
			return UI_DONE;
		}
		if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
		{
			if (can_scroll() && (int32_t)in->at.y >= state.extent.height - state.scrollbar_height)
			{
				state.tracking_scroll = true;
				const ld_rect thumb = scrollbar_thumb_bounds();
				state.scroll_grab = rect_contains_pt(thumb, (int32_t)in->at.x, (int32_t)in->at.y)
				                        ? (int32_t)in->at.x - thumb.left
				                        : rect_w(thumb) / 2;
				scrollbar_to((int32_t)in->at.x - state.scroll_grab);
				return UI_DONE;
			}
			const selector_item* hit = item_from_loc(in->at);
			if (hit != NULL && state.enabled)
			{
				state.tracking_item = true;
				state.dragging_item = false;
				state.pressed_key = hit->key;
				state.press_start = in->at;
				state.last_loc = in->at;
				return UI_DONE;
			}
		}
		else if (in->kind == UI_IN_POINTER_MOVE)
		{
			if (state.tracking_scroll)
			{
				scrollbar_to((int32_t)in->at.x - state.scroll_grab);
				return UI_DONE;
			}
			if (state.tracking_item)
			{
				const float dx = in->at.x - state.press_start.x;
				if (state.dragging_item || dx > 4.0f || dx < -4.0f)
				{
					state.dragging_item = true;
					scroll_by((int32_t)(state.last_loc.x - in->at.x));
					state.last_loc = in->at;
				}
				return UI_DONE;
			}
			const selector_item* hit = item_from_loc(in->at);
			const uint64_t hk = hit != NULL ? hit->key : 0;
			const bool hot = can_scroll() && (int32_t)in->at.y >= state.extent.height - state.scrollbar_height;
			if (hk != state.hot_key || hot != state.scroll_hot)
			{
				state.hot_key = hk;
				state.scroll_hot = hot;
				ui_update(&state.view, SEL_ID_CANVAS);
			}
		}
		else if (in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT)
		{
			if (state.tracking_scroll)
			{
				state.tracking_scroll = false;
				scrollbar_to((int32_t)in->at.x - state.scroll_grab);
				return UI_DONE;
			}
			if (state.tracking_item)
			{
				if (state.dragging_item)
				{
					scroll_by((int32_t)(state.last_loc.x - in->at.x));
				}
				else
				{
					const selector_item* hit = item_from_loc(in->at);
					if (hit != NULL && hit->key == state.pressed_key)
					{
						df_frame_select_from_selector(hit->key, in->mods);
					}
				}
				state.tracking_item = false;
				state.dragging_item = false;
				state.pressed_key = 0;
				return UI_DONE;
			}
		}
		else if (in->kind == UI_IN_POINTER_LEAVE || in->kind == UI_IN_CAPTURE_LOST)
		{
			const bool was_hot = state.hot_key != 0 || state.scroll_hot || state.tracking_scroll;
			if (in->kind == UI_IN_CAPTURE_LOST)
			{
				state.tracking_scroll = false;
				state.tracking_item = false;
				state.dragging_item = false;
				state.pressed_key = 0;
			}
			state.hot_key = 0;
			state.scroll_hot = false;
			if (was_hot)
			{
				ui_update(&state.view, SEL_ID_CANVAS);
			}
		}
	}
	else if (e->type == UI_EV_KEY && e->id == SEL_ID_CANVAS && e->in.input.key != UI_KEY_ESCAPE)
	{
		const ui_input* in = &e->in.input;
		const selector_item* entry = key_entry();
		if (in->kind != UI_IN_KEY_DOWN || !state.enabled || entry == NULL || (in->mods & UI_MOD_ALT) != 0)
		{
			return UI_DEFAULT;
		}
		if (in->key == UI_KEY_ENTER || in->key == UI_KEY_SPACE)
		{
			df_frame_select_from_selector(entry->key, in->mods);
			return UI_DONE;
		}

		size_t at = 0;
		(void)find_entry_by_key(entry->key, &at);
		size_t to = at;
		if (in->key == UI_KEY_LEFT || in->key == UI_KEY_UP)
		{
			to = at > 0 ? at - 1 : 0;
		}
		else if (in->key == UI_KEY_RIGHT || in->key == UI_KEY_DOWN)
		{
			to = at + 1 < state.items.count ? at + 1 : state.items.count - 1;
		}
		else if (in->key == UI_KEY_HOME)
		{
			to = 0;
		}
		else if (in->key == UI_KEY_END)
		{
			to = state.items.count > 0 ? state.items.count - 1 : 0;
		}
		else
		{
			return UI_DEFAULT;
		}

		const selector_item* next = (const selector_item*)df_array_at(&state.items, to);
		state.key_item = next->key;
		state.key_from = selector_vs()->focus_key;
		df_view_selector_make_visible(state.key_item);
		ui_update(&state.view, SEL_ID_CANVAS);
		return UI_DONE;
	}
	else if (e->type == UI_Q_SNAPSHOT && e->id == SEL_ID_CANVAS)
	{
		const selector_item* p = (const selector_item*)state.items.p;
		for (size_t i = 0; i < state.items.count; ++i)
		{
			const int32_t bx = p[i].bounds.left - state.scroll_x;
			const int32_t bw_dip = rect_w(p[i].bounds);
			if (bx + bw_dip <= 0 || bx >= state.extent.width)
			{
				continue;
			}
			ui_access_node node;
			memset(&node, 0, sizeof node);
			node.key = p[i].key;
			node.name = p[i].item.name;
			node.bounds = (ld_rectf){(float)bx, (float)p[i].bounds.top, (float)bw_dip, (float)rect_h(p[i].bounds)};
			node.role = UI_ROLE_LIST_ITEM;
			node.parent = UINT32_MAX;
			(void)ui_reply_node(reply, &node);
		}
		return UI_ANSWERED;
	}
	else if (e->type == UI_EV_THEME)
	{
		selector_item* p = (selector_item*)state.items.p;
		for (size_t i = 0; i < state.items.count; ++i)
		{
			retire_entry_resources(&p[i]);
		}
		return UI_DONE;
	}

	return df_frame_common_event(view, e, reply);
}

df_selector_rebuild_stats df_view_selector_test_rebuild_reuse(size_t retained_count)
{
	df_selector_rebuild_stats stats;
	memset(&stats, 0, sizeof stats);

	df_array existing;
	df_array ordered;
	df_array_init(&existing, sizeof(selector_item));
	df_array_init(&ordered, sizeof(df_item));
	(void)df_array_reserve(&existing, retained_count);
	(void)df_array_reserve(&ordered, retained_count + 1);

	for (size_t i = 0; i < retained_count; ++i)
	{
		char name[64];
		char path[64];
		snprintf(name, sizeof name, "item%zu.jpg", i);
		snprintf(path, sizeof path, "c:\\item%zu.jpg", i);
		const dd_string iname = df_intern(df_cs(name));
		const dd_string ipath = df_intern(df_cs(path));
		const uint64_t key = df_item_key(ipath);

		selector_item* se = (selector_item*)df_array_push(&existing);
		if (se != NULL)
		{
			se->key = key;
			se->item.key = key;
			se->item.name = iname;
			se->item.ft = df_files_file_type_from_name(iname);
			se->bounds = rect_xywh((int32_t)i, 0, 1, 1);
		}
	}

	for (size_t i = retained_count; i > 0; --i)
	{
		const selector_item* se = (const selector_item*)df_array_at(&existing, i - 1);
		df_item* ord = (df_item*)df_array_push(&ordered);
		if (ord != NULL)
		{
			*ord = se->item;
		}
	}

	df_item* app = (df_item*)df_array_push(&ordered);
	if (app != NULL)
	{
		const dd_string aname = df_intern(df_cs("appended.jpg"));
		const dd_string apath = df_intern(df_cs("c:\\appended.jpg"));
		app->key = df_item_key(apath);
		app->name = aname;
		app->ft = df_files_file_type_from_name(aname);
	}

	df_hash old_map;
	df_hash_init(&old_map);
	selector_item* old_p = (selector_item*)existing.p;
	for (size_t i = 0; i < existing.count; ++i)
	{
		(void)df_hash_put(&old_map, old_p[i].key, (uint64_t)(i + 1));
	}
	stats.lookup_entries = existing.count;

	df_array rebuilt;
	df_array_init(&rebuilt, sizeof(selector_item));
	(void)df_array_reserve(&rebuilt, ordered.count);
	const df_item* op = (const df_item*)ordered.p;

	for (size_t i = 0; i < ordered.count; ++i)
	{
		++stats.probes;
		selector_item* dst = (selector_item*)df_array_push(&rebuilt);
		if (dst == NULL)
		{
			break;
		}
		uint64_t idx_p1 = 0;
		if (df_hash_get(&old_map, op[i].key, &idx_p1) && idx_p1 > 0)
		{
			const size_t oi = (size_t)(idx_p1 - 1);
			*dst = old_p[oi];
			memset(&old_p[oi], 0, sizeof(selector_item));
			++stats.reused;
		}
		else
		{
			dst->key = op[i].key;
			dst->item = op[i];
		}
	}

	const selector_item* rp = (const selector_item*)rebuilt.p;
	for (size_t i = 0; i < retained_count && i < rebuilt.count; ++i)
	{
		if (rp[i].bounds.left == (int32_t)(retained_count - i - 1))
		{
			++stats.preserved_markers;
		}
	}

	df_hash_free(&old_map);
	free_selector_items(&existing);
	df_array_free(&existing);
	df_array_free(&ordered);
	free_selector_items(&rebuilt);
	df_array_free(&rebuilt);
	return stats;
}

static size_t count_retained_selector_resources(const df_array* items)
{
	size_t n = 0;
	const selector_item* p = (const selector_item*)items->p;
	for (size_t i = 0; i < items->count; ++i)
	{
		if (p[i].texture.generation != 0)
		{
			++n;
		}
	}
	return n;
}

static void retire_off_band_in(df_array* items, ld_rect logical)
{
	selector_item* p = (selector_item*)items->p;
	for (size_t i = 0; i < items->count; ++i)
	{
		if (!ld_rect_intersects(p[i].bounds, logical) && p[i].texture.generation != 0)
		{
			release_entry_texture(&p[i], NULL);
		}
	}
}

/* Entries holding refs into no table, scrolled away from and back: what each step keeps. A texture is made only for
   an entry in the band, as the paint makes one only for a tile it draws. */
df_selector_resource_stats df_view_selector_test_resource_retirement(size_t item_count, ld_size extent,
                                                                     int32_t item_width, int32_t scroll_x)
{
	df_selector_resource_stats stats;
	memset(&stats, 0, sizeof stats);

	df_array items;
	df_array_init(&items, sizeof(selector_item));
	(void)df_array_reserve(&items, item_count);

	for (size_t i = 0; i < item_count; ++i)
	{
		char name[64];
		char path[64];
		snprintf(name, sizeof name, "resource%zu.jpg", i);
		snprintf(path, sizeof path, "c:\\resource%zu.jpg", i);
		const dd_string iname = df_intern(df_cs(name));
		const dd_string ipath = df_intern(df_cs(path));

		selector_item* se = (selector_item*)df_array_push(&items);
		if (se != NULL)
		{
			memset(se, 0, sizeof *se);
			se->key = df_item_key(ipath);
			se->item.key = se->key;
			se->item.name = iname;
			se->item.ft = df_files_file_type_from_name(iname);
			se->bounds = (ld_rect){(int32_t)i * item_width, 0, (int32_t)(i + 1) * item_width, extent.height};
			se->texture = (draw_texture_ref){(uint32_t)i, (uint32_t)(i + 1)};
			se->texture_version = (uint64_t)(i + 1);
		}
	}

	stats.before = count_retained_selector_resources(&items);

	selector_item* first = (selector_item*)df_array_at(&items, 0);
	const ld_rect scrolled_bounds = {scroll_x - extent.width / 2, 0, scroll_x + extent.width + extent.width / 2,
	                                 extent.height};
	retire_off_band_in(&items, scrolled_bounds);
	stats.after_retire = count_retained_selector_resources(&items);

	/* A paint of the scrolled strip draws no tile out of its band, so an entry retired there is not given one. */
	if (first != NULL && first->texture.generation == 0 && ld_rect_intersects(first->bounds, scrolled_bounds))
	{
		first->texture = (draw_texture_ref){0, 1};
	}
	stats.after_stale_publish = count_retained_selector_resources(&items);

	const ld_rect reentered_bounds = {-extent.width / 2, 0, extent.width + extent.width / 2, extent.height};
	retire_off_band_in(&items, reentered_bounds);
	if (first != NULL && first->texture.generation == 0 && ld_rect_intersects(first->bounds, reentered_bounds))
	{
		first->texture = (draw_texture_ref){0, 1};
		first->texture_version = 1;
	}
	stats.after_reentry_publish = count_retained_selector_resources(&items);

	/* The refs name no table, so none is asked to remove them. */
	selector_item* all = (selector_item*)items.p;
	for (size_t i = 0; i < items.count; ++i)
	{
		release_entry_texture(&all[i], NULL);
	}
	free_selector_items(&items);
	df_array_free(&items);
	return stats;
}

bool df_view_selector_can_scroll_for_tests(void)
{
	ensure_init();
	return can_scroll();
}

ld_rect df_view_selector_scrollbar_bounds_for_tests(void)
{
	ensure_init();
	return scrollbar_bounds();
}

ld_rect df_view_selector_scrollbar_thumb_bounds_for_tests(void)
{
	ensure_init();
	return scrollbar_thumb_bounds();
}

void df_view_selector_scrollbar_to_for_tests(int32_t x)
{
	ensure_init();
	scrollbar_to(x);
}

size_t df_view_selector_scrollbar_marks_for_tests(ld_rect* out_marks, size_t cap)
{
	ensure_init();
	if (!can_scroll())
	{
		return 0;
	}
	const df_view_state* vs = selector_vs();
	const uint64_t focus_key = vs != NULL ? vs->focus_key : 0;
	const ld_rect track = scrollbar_bounds();
	const ld_rect thumb = scrollbar_thumb_bounds();
	const int32_t max_scroll = state.content_width - state.extent.width;
	const int32_t travel = rect_w(track) - rect_w(thumb);
	if (max_scroll <= 0 || travel <= 0)
	{
		return 0;
	}
	const selector_item* items = (const selector_item*)state.items.p;
	size_t count = 0;
	for (size_t i = 0; i < state.items.count; ++i)
	{
		const selector_item* entry = &items[i];
		if (entry->key == focus_key || df_item_is_selected(&entry->item))
		{
			if (out_marks != NULL && count < cap)
			{
				const int32_t cx = entry->bounds.left + rect_w(entry->bounds) / 2;
				const int32_t target_scroll = clamp_i32(cx - state.extent.width / 2, 0, max_scroll);
				const int32_t mx = track.left + rect_w(thumb) / 2 +
				                   (int32_t)(((int64_t)target_scroll * travel) / max_scroll);
				out_marks[count] = rect_xywh(mx, track.top, 2, rect_h(track));
			}
			++count;
		}
	}
	return count;
}
