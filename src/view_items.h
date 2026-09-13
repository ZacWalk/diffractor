// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Main thumbnail grid and list view. Displays file collections
// with thumbnail rendering, selection, and navigation, its scroll bar a minimap of the list. Layout calculates one set of
// disjoint regions (sidebar, chrome, splitters, scroll bars, media, items) that render,
// hit testing and wheel routing all share. The media column's arrangement is a free function so
// its stability contract can be tested without a window, as is the stack of panels a selection is
// presented as, which fullscreen shares, and the line that says how a search was answered. The commands that decide
// what the list contains - the filter box, thumbnail size, type filters, totals and grouping - are declared for the
// frame's status bar, which keeps them on screen however far the list scrolls.

#pragma once

#include "libdesktop/ui/property_tree.h"
#include "libdesktop/ui/scroll_map.h"

#include "ui_view.h"
#include "ui_controls.h"

class display_state_t;
class index_state;
class sidebar_host;
class items_view;
struct metadata_block;

// The items preview media column: the media and its primary properties, then the detail that the
// file's own metadata blocks fill in later. Free of the view so its arrangement is testable without a
// window.
struct media_column_inputs
{
	std::span<view_element* const> priority;
	std::span<view_element* const> detail;
	std::span<view_element* const> all;
	recti bounds;
	// The picture in the block, if there is one. The column budgets how far it may be reduced, so
	// naming it is what lets the arrangement bound the information instead of the media.
	view_element* media = nullptr;
};

// Returns the scrollable content height.
int layout_media_column(const media_column_inputs& in, render::measure_context& mc);

// Lays elements out one under another in the slots calc_flex_layout gave them from origin, closing up behind any
// that took less height than its slot - a monitor that gave up a part to fit - so it leaves no gap under it.
// Returns the height they took from origin, gaps included.
int layout_stacked(std::span<const view_element_ptr> elements, const std::vector<recti>& slots,
                   render::measure_context& mc, pointi origin);
int layout_stacked(std::span<view_element* const> elements, const std::vector<recti>& slots,
                   render::measure_context& mc, pointi origin);

// What one selection is shown as, built once for the items view's media column and for fullscreen, so the two
// present it alike: the picture, or the panels a monitor, the visualizer, the collage, a cartridge or a listing
// is made of, above the selection panel; and the content the items view stacks below it.
struct media_presentation
{
	// What play, zoom, comparison and the column's half-pane floor address: the id of the element of `above` it is, or
	// none when what stands above the panel is a listing, or nothing does.
	ui::element_id media = 0;
	// Above the selection panel, in order.
	std::vector<view_element_ptr> above;
	// Below the selection panel and the description: a tracker's sample bank, a program's dump, a document,
	// an archive's listing. Fullscreen does not show it.
	std::vector<view_element_ptr> below;
	// A photo, a video, a running Commodore 64 or a comparison: fullscreen gives it the screen and floats the
	// panel over it. Everything else is a stack of panels in fullscreen as in the items view.
	bool picture = false;
	// Content that can run on for screens: nothing is held above the fold, and the column scrolls as one.
	bool scrolls = false;

	// The element of `above` that media names, found for this use alone; null where there is none.
	view_element* media_element() const
	{
		for (const auto& e : above)
			if (media && e->id() == media) return e.get();
		return nullptr;
	}
};

// other_screen builds what the window shows on another screen: its pictures laid out at that screen's size, leaving the
// window's layout of them as it is.
media_presentation make_media_presentation(view_state& state, const display_state_ptr& display, ui::element_host& host,
                                           bool fullscreen, bool other_screen = false);

// docs/design.md#navigation-and-search: what a background pass finds out for the line that says how a search was
// answered. Each count is left out where only walking folders could give it, or while the collection is read.
struct search_notice_facts
{
	// Each of the two words that must both match, alone, and the two joined by or.
	std::array<std::optional<uint64_t>, 2> term_counts;
	std::optional<uint64_t> either_count;
	// The folder the search named, as the index holds it: its own files, its subfolders, and what including them
	// would list.
	bool folder_known = false;
	bool folder_has_files = false;
	bool folder_has_subfolders = false;
	std::optional<uint64_t> subfolders_count;
	// What the search lists now, and with the occasion a word in it names.
	std::optional<uint64_t> listed_count;
	std::optional<uint64_t> occasion_count;
};

// The line above Items' results, or in its empty state, and the button that is its way out: a label and the search
// it opens, or neither.
struct search_notice
{
	std::string text;
	std::string action;
	df::search_t action_search;
};

// Whether the line for this search waits on a background pass, and so whether one is worth asking for.
bool search_notice_needs_facts(const df::search_t& search, bool listed_nothing);
// The background pass: never on the UI thread, since it counts searches and reads the index's folders. The language is
// the interface's, read on the UI thread.
search_notice_facts find_search_notice_facts(index_state& index, const df::search_t& search, bool listed_nothing,
                                             bool reading, std::string_view language, const core::cancel_token& token);
// The line for a search that listed what it listed, from what the pass found - null while it has not answered.
// None when the search was answered as it was asked.
std::optional<search_notice> make_search_notice(const df::search_t& search, bool listed_nothing,
                                                const search_notice_facts* facts);

struct item_and_group
{
	df::item_group_ptr g;
	df::item_element_ptr i;

	friend auto operator<=>(const item_and_group&, const item_and_group&) = default;
};

class items_view final : public view_base
{
public:
	using this_type = items_view;

	view_state& _state;
	ui::element_host& _host;

	// The listing can be hidden while the model replaces its groups. Keep the groups it actually laid out.
	df::item_groups _listed_groups;

	// One part of the listing, in the order it is laid out: an element the view made for it, the line that says the
	// collection is read, which the view keeps apart, a group of items, or the group's title, which the group holds.
	struct listing_part
	{
		view_element_ptr made;
		df::item_group_ptr group;
		bool title = false;
		bool reading_line = false;
	};

	std::vector<listing_part> _listing;

	// The element a part of the listing is, found for this use alone: null for a line or a title since let go.
	view_element* listed(const listing_part& part) const;
	// The listing's elements in order, for this use alone.
	std::vector<view_element*> item_elements() const;
	// The media column, in order: the first _media_priority_count are held above the fold with the media, and the rest
	// are the detail below them.
	std::vector<view_element_ptr> _media_elements;
	size_t _media_priority_count = 0;

	// Which metadata rows the user has opened or closed. Keyed by block and stable row id so the
	// posture survives the element rebuild that every selection change performs.
	ui::property_tree_state_ptr _metadata_tree = std::make_shared<ui::property_tree_state>();

	// What play, zoom and comparison address among _media_elements, by id: none where the selection has no media.
	ui::element_id _media = 0;
	df::item_element_ptr _layout_center_item;
	df::zoom_view_state _touch_pan_start_zoom;
	bool _touch_pan_zoom_active = false;

	view_scroller _items_scroller;
	// The items' scroll bar is a minimap of the list: a grey block for each item where it lies, painted as the list is
	// laid out.
	ui::scroll_map _items_map;
	view_scroller _media_scroller;
	view_scroll_anchor _pending_items_anchor;
	view_scroll_anchor _pending_media_anchor;
	bool _reset_media_scroll = false;
	// The selection as its scroll bar marks it, worked out again when the selection or the layout changes.
	uint32_t _marked_selection = 0;
	bool _selection_marks_stale = true;

	sizei _client_extent;
	display_state_ptr _display;
	int _splitter_active = 0;
	int _sidebar_splitter_active = 0;
	int _scroll_width = 20;
	int _top_chrome_height = 0;
	int _sidebar_width = 0;
	int _sidebar_splitter_width = 0;
	double _scale_factor = 1.0;

	// docs/locations.md#the-places-row: the optional row of places in the listing, by id, which can shrink to a one-line
	// header when the control area would otherwise bury the items the user came to see.
	ui::element_id _breakdown_row = 0;

	// The element _media names, found for this use alone; null where the selection has no media.
	view_element* media_element() const
	{
		if (!_media) return nullptr;
		for (const auto& e : _media_elements)
			if (e->id() == _media) return e.get();
		return nullptr;
	}

	std::span<const view_element_ptr> media_priority_elements() const
	{
		return std::span(_media_elements).first(std::min(_media_priority_count, _media_elements.size()));
	}

	std::span<const view_element_ptr> media_detail_elements() const
	{
		return std::span(_media_elements).subspan(std::min(_media_priority_count, _media_elements.size()));
	}

	// Lays the media column out in bounds, as layout_media_column arranges it; returns the height of its content.
	int layout_media(render::measure_context& mc, recti bounds);

	// An explicit expansion outranks the budget's guess and lasts the session.
	bool _breakdown_expanded = false;

	// docs/locations.md#visits and docs/locations.md#the-places-row: the two derived control-bar rows. Both are
	// rebuilt from published worker results, so neither ever reads the index or the gazetteer while building.

	view_element_ptr build_location_breakdown_row();
	view_element_ptr build_related_header_row() const;
	void apply_control_row_budget(render::measure_context& mc, int width, int budget);

	// docs/design.md#navigation-and-search: the line that says how a search was answered. What its background pass
	// was last asked, and its answer, which stands while the question does.
	struct notice_question
	{
		df::search_t search;
		bool listed_nothing = false;
		bool reading = false;

		friend bool operator==(const notice_question&, const notice_question&) = default;
	};

	std::optional<notice_question> _notice_asked;
	std::optional<search_notice_facts> _notice_facts;
	uint64_t _notice_request = 0;
	// While a new collection is read the first time, the line above the listing that says so, and when the frame's
	// tick next looks at whether it should come or go, or count on.
	std::unique_ptr<text_element> _reading_line;
	double _next_first_read_check = 0.0;

	void ask_search_notice(const notice_question& question);
	view_element_ptr build_notice_row(const search_notice& notice) const;
	bool update_reading_line();
	void follow_first_read(double time_now);

	// Every interactive area of the view is a rectangle in this set. update_regions() is the only
	// writer and runs during layout; render, hit testing, wheel routing and context menus all read
	// it, so what is drawn, what is clicked and what is scrolled can never disagree. Regions are
	// hit tested in the fixed priority order listed here.
	struct view_regions
	{
		recti sidebar_splitter;
		recti sidebar;
		recti splitter;
		recti items_scroll;
		recti media_scroll;
		recti media;
		recti items;
	};

	// The answer region_at gives, in the same priority order. Named so the wheel and the context menu
	// consume the walk rather than each writing their own and drifting from it.
	enum class view_region
	{
		none,
		sidebar_splitter,
		sidebar,
		splitter,
		items_scroll,
		media_scroll,
		media,
		items
	};

	view_region region_at(pointi loc) const;

	view_regions _regions;

	// The sidebar beside the listing, drawn in the view's host and the view's own.
	std::unique_ptr<sidebar_host> _sidebar;

	friend class media_splitter_controller;
	friend class sidebar_splitter_controller;

	std::vector<item_and_group> _visible_items;
	// Reused by render so a frame over a large collection performs no allocation.
	std::vector<item_and_group> _draw_items;
	bool _visible_items_valid = false;
	double _next_thumbnail_retry = 0.0;
	// Which way the listing last scrolled, so the band past that edge is read before the band behind.
	// Down until the user says otherwise, since that is the way a listing is read.
	int _visible_items_top = 0;
	int _thumbnail_scroll_direction = 1;
	// What the view's background passes answer comes back to it only while it lives.
	platform::ui_scope _scope;

	items_view(view_state& s, ui::element_host& host);
	~items_view() override;
	sidebar_host& sidebar() const { return *_sidebar; }

	void activate(sizei extent) override;
	void deactivate() override;
	void refresh() override;

	void render(render::draw_context& dc, view_controller* controller) override;

	view_menu context_menu(pointi loc) override;
	// The sidebar before the listing, and the links among the listing and the media pane after it.
	std::vector<keyboard_region> keyboard_regions() override;
	recti keyboard_bounds() const override;
	// The panel's text that holds the selection, where the media pane shows it: empty where it shows none of it.
	recti selected_text_bounds() const;
	// Whether one of the panel's texts is drawn at loc.
	bool text_at(pointi loc) const;
	// A press anywhere but on the panel's document gives Copy and Select all back to the items.
	void mouse_down(pointi loc) override;
	void release_document() const;

	void update_visible_items_list();
	void stage_visible_thumbnails();
	void retry_visible_thumbnails(double time_now);
	void layout(render::measure_context& mc, sizei extent) override;
	bool mouse_wheel(pointi loc, platform::wheel_notch notch) override;
	bool media_wheel(pointi loc, platform::wheel_notch notch);
	bool step_zoom(pointi loc, int steps);
	bool pinch(pointi loc, int steps) override;

	bool is_caption_area(pointi loc) const override;
	view_bars bars() const override;

	void items_scroll_popup(view_hover_element& hover, pointi loc) const;
	group_and_item scroll_loc_to_item(pointi loc) const;

	// core::recti::contains is inclusive, so an empty (all-zero) region would otherwise claim the origin.
	static bool region_hit(const recti r, const pointi loc) { return !r.is_empty() && r.contains(loc); }

	// Deliberately the loose test rather than region_at: the scroll bar is drawn inside the grid's
	// rectangle, and a file dropped on it is meant for the folder the grid is showing. The strict
	// answer belongs to hit testing and the context menu, which have to tell the scroll bar apart from
	// the items under it.
	bool is_over_items(const pointi loc) const override { return region_hit(_regions.items, loc); }

	int splitter_pos() const
	{
		const auto left = content_left();
		// The stored value is a ratio, so a splitter dragged to its right-hand limit on a wide
		// window reappears past the grid's own floor once the window narrows. Clamped here rather
		// than in the drag handler, because that clamp is against the width at the time of the
		// drag: without this the media region overlapped the strip the item grid reserves, and
		// being hit tested first it painted over the grid and swallowed its clicks.
		const auto x_max = std::max(left, _client_extent.cx - _scroll_width * 3);
		return std::clamp(left + core::mul_div(setting.item_splitter_pos, std::max(0, _client_extent.cx - left),
		                                       settings_t::item_splitter_max),
		                  left, x_max);
	}

	void splitter_pos(const int x, bool /*tracking*/) const
	{
		if (_state.view_mode() == view_type::items)
		{
			const auto left = content_left();
			const auto width = std::max(0, _client_extent.cx - left);
			const auto min_size = std::min(_scroll_width * 5, width / 2);
			const auto s = core::mul_div(std::clamp(x - left, min_size, width - min_size),
			                             settings_t::item_splitter_max, std::max(1, width));

			if (s != setting.item_splitter_pos)
			{
				setting.item_splitter_pos = s;
				_state.invalidate_view(view_invalid::view_layout);
			}
		}
	}

	bool sidebar_visible() const;
	int content_left() const;
	recti sidebar_bounds() const;
	recti sidebar_splitter_bounds() const;
	void sidebar_width(int x);

	void pan_start(const pointi start_loc) override
	{
		_touch_pan_zoom_active = false;
		if (!_display) return;

		const auto region = region_at(start_loc);
		if (region != view_region::media && region != view_region::media_scroll) return;
		if (!_display->zoom()) return;

		_display->active_zoom_pane_at(pointd(start_loc));
		_touch_pan_start_zoom = _display->zoom_state();
		_touch_pan_zoom_active = true;
	}

	void pan(const pointi start_loc, const pointi current_loc) override
	{
		if (_touch_pan_zoom_active && _display && _display->zoom())
			_display->pan_zoom(pointd(current_loc - start_loc), _touch_pan_start_zoom);
	}

	void pan_end(const pointi start_loc, const pointi final_loc) override
	{
		pan(start_loc, final_loc);
		_touch_pan_zoom_active = false;
	}

	recti calc_items_bounds() const { return _regions.items; }

	recti calc_logical_items_bounds() const { return _regions.items.offset(_items_scroller.scroll_offset()); }

	recti calc_media_bounds() const { return _regions.media; }

	recti calc_spliter_bounds() const { return _regions.splitter; }
	void update_regions();
	recti region_bounds(view_region region) const;
	view_controller_ptr media_controller_from_location(ui::element_host& host, pointi loc, hit_test_context& ctx);
	view_controller_ptr items_controller_from_location(ui::element_host& host, pointi loc, hit_test_context& ctx);
	view_controller_ptr controller_from_location(ui::element_host& host, pointi loc, hit_test_context& ctx) override;
	void visit_elements(core::function_ref<void(view_element&, pointi)> visit) override;

	void broadcast_event(const view_element_event& event) const override;

	void make_visible(const df::item_element_ptr& i);
	bool is_visible(const df::item_element_ptr& i) const;
	void update_item_scroller_sections();
	void paint_items_map();
	void update_selection_marks();
	void items_changed(bool path_changed) override;
	void display_changed() override;
	// The media column starts again from its top, as it does for a new item.
	void reset_media_scroll();
	void update_media_elements() override;
	bool escape() override;
	void add_metadata_elements(std::vector<view_element_ptr>& elements, const metadata_block& block);
	void add_stream_elements(std::vector<view_element_ptr>& elements, const display_state_ptr& display,
	                         const df::item_element_ptr& item);
	// The item's prose fields, and each of Windows' values that differs from the item's own.
	void add_description_elements(std::vector<view_element_ptr>& elements, const df::item_element_ptr& item,
	                              const prop::item_metadata_const_ptr& md, const prop::windows_text& windows);

	void draw_splitter(render::draw_context& dc, recti bounds, bool active, bool tracking) const;

	// Up and Down reach the item above or below the focus, as the other keys reach the next.
	void line_up(bool control, bool shift) const;
	void line_down(bool control, bool shift) const;
	void key_to(const df::item_element_ptr& i, bool control, bool shift) const;
};
