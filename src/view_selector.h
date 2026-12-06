// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Compact horizontal item selector used by edit and locate workflows, picked from by the pointer or, once
// Tab has brought the keyboard to it, by the arrows and Enter; its scroll bar maps the items and marks the selection.

#pragma once

#include "files.h"
#include "ui_view.h"
#include "libdesktop/ui/scroll_map.h"

class selector_view final : public view_base
{
public:
	using select_item_fn = std::function<void(const df::item_element_ptr&, platform::key_state)>;
	using item_filter_fn = std::function<bool(const df::item_element_ptr&)>;

private:
	struct selector_item
	{
		df::item_element_ptr item;
		recti bounds;
		df::const_image_ptr image;
		render::texture_ptr texture;
		// Decoded on a worker and published here; the texture is created on the next paint because a
		// device resource may only be made on the UI thread.
		core::surface_ptr surface;
		bool decode_pending = false;
		// Terminal: a decode that returned nothing will return nothing again for the same image, and
		// paint is what asks. Without this the strip re-requests on every frame it repaints.
		bool decode_failed = false;
		uint64_t decode_request = 0;

		bool has_retained_resource() const { return texture || surface || decode_pending; }

		void retire_resources()
		{
			image.reset();
			texture.reset();
			surface.reset();
			decode_pending = false;
			decode_failed = false;
			++decode_request;
		}
	};

	struct rebuild_stats
	{
		size_t lookup_entries = 0;
		size_t probes = 0;
		size_t reused = 0;
		size_t preserved_markers = 0;
	};

	struct resource_stats
	{
		size_t before = 0;
		size_t after_retire = 0;
		size_t after_stale_publish = 0;
		size_t after_reentry_publish = 0;
	};

	view_state& _state;
	ui::element_host& _host;
	select_item_fn _select_item;
	item_filter_fn _item_filter;
	std::vector<selector_item> _items;
	df::item_element_ptr _selection_anchor;
	// The item the keyboard is on while the strip has it: the focused item until the keyboard moves it, and again
	// once the view moves on from the item it was on then.
	df::item_element_ptr _key_item;
	df::item_element_ptr _key_from;
	sizei _extent;
	int _scroll_x = 0;
	int _content_width = 0;
	int _gap = 0;
	int _scrollbar_height = 0;
	ui::scroll_map _scroll_map;
	bool _active = false;
	bool _enabled = true;
	// Item bounds only exist once layout has run, so activation defers the scroll that reveals focus.
	bool _scroll_to_focus = false;
	// Where the focus was on screen when the strip's set last changed, so the next layout keeps it there however
	// many items before it came or went: a strip that drops what a task has done with does not lose the item on.
	std::optional<int> _focus_anchor;
	// What a worker decodes for the strip reaches it only while it lives.
	platform::ui_scope _scope;

	void rebuild_items();
	std::optional<int> focus_screen_left() const;
	void scroll_to_show(const selector_item& entry);
	static rebuild_stats rebuild_selector_items(std::vector<selector_item>& existing,
	                                            const std::vector<df::item_element_ptr>& ordered,
	                                            std::vector<selector_item>& items);
	static size_t retire_off_band_resources(std::vector<selector_item>& items, recti logical_bounds);
	static bool publish_decoded_surface(std::vector<selector_item>& items, recti logical_bounds,
	                                    const df::item_element_ptr& item, const df::const_image_ptr& image,
	                                    uint64_t request, core::surface_ptr surface);
	void clamp_scroll();
	void update_visible_items();
	recti resource_logical_bounds() const;
	void retire_off_band_resources();
	bool publish_decoded_surface(const df::item_element_ptr& item, const df::const_image_ptr& image, uint64_t request,
	                             core::surface_ptr surface);
	selector_item* item_from_location(pointi loc);
	const selector_item* item_from_location(pointi loc) const;
	const selector_item* key_entry() const;

public:
	selector_view(view_state& state, ui::element_host& host, select_item_fn select_item);
	void filter(item_filter_fn item_filter);
	void reset_selection_anchor() { _selection_anchor.reset(); }
	void selection_anchor(df::item_element_ptr item) { _selection_anchor = std::move(item); }
	df::item_elements selection_range(const df::item_element_ptr& item) const;
	static quadd thumbnail_destination(sizei texture_dimensions, recti image_bounds, core::orientation orientation,
	                                   bool show_rotated);

	void activate(sizei extent) override;
	void deactivate() override;
	void refresh() override;
	void items_changed(bool path_changed) override;
	void display_changed() override;
	void layout(render::measure_context& mc, sizei extent) override;
	void render(render::draw_context& dc, view_controller* controller) override;
	bool mouse_wheel(pointi loc, platform::wheel_notch notch) override;
	view_controller_ptr controller_from_location(ui::element_host& host, pointi loc, hit_test_context& ctx) override;
	void broadcast_event(const view_element_event& event) const override;

	void make_visible(const df::item_element_ptr& item);
	bool can_scroll() const;
	recti scrollbar_bounds() const;
	recti scrollbar_thumb_bounds() const;
	// A blue line on the track for each selected or focused item, adjacent ones run together, so one scrolled out of
	// sight can be found. Each sits where the thumb's centre does while its item is in the middle of the strip: a
	// mark is inside the thumb exactly when its item is on screen, and pressing the track at one brings it there.
	std::vector<recti> scrollbar_marks() const;
	void scrollbar_to(int x);
	void scroll_by(int delta_x);
	// A strip whose task is running takes no clicks on its items and draws them dimmed, as the task's panel
	// does: what the run works on stays what the strip showed when it began.
	void enable(bool enabled);
	bool is_enabled() const { return _enabled; }
	bool has_items() const { return !_items.empty(); }
	// The keys of the strip while it has the keyboard: the arrows, Home and End move the item the keyboard is on,
	// and Enter or Space picks it as a click does - with Ctrl to add it to or take it from the selection, with
	// Shift to select up to it.
	bool key_down(platform::key key, platform::key_state keys) override;

	static rebuild_stats test_rebuild_reuse(size_t count);
	static resource_stats test_resource_retirement(size_t count, sizei extent, int item_width, int scroll_x);
	void test_add_pending_decode_for_resource_event();
	bool test_resource_event_cleared_pending_decode() const;
};
