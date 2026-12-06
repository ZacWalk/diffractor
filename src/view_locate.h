// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Location assignment view. Provides a map-based interface for setting
// GPS coordinates on selected items, with search and reverse geocoding.
// The map fills the main view area (left panel) and search/properties are in
// the right panel (view_controls). Places from nearby photos reviews, in the same
// panel and map, the selected items without a place in groups taken near in time
// to a photo with one, and writes the ticked groups' places as one bulk change
// that Undo puts back: docs/locations.md#places-from-nearby-photos.

#pragma once

#include "view_map.h"

class view_controls_host;
using view_controls_host_ptr = std::unique_ptr<view_controls_host>;
class locate_auto_complete_strategy;
class locate_controls_host;
struct locate_nearby_group;
struct location_suggestion;
struct bulk_change;

namespace ui
{
	class complete_strategy_t;
	class check_control;
}

// What Locate places and so what its selector strip offers and Add location and next steps to: an item whose
// metadata can be written, less those that already carry a location while the strip is set to hide them, so a long
// list can be walked down to nothing left to place.
bool locate_offers(const df::item_element_ptr& item);

// docs/locations.md#places-from-nearby-photos: the bulk change placing the items of the groups given, each given the
// coordinate of its group's photo with a place - written only where, read again just before, the item still has none -
// and put back by taking that coordinate out again.
bulk_change nearby_places_change(const std::vector<location_suggestion>& groups);

class locate_view final : public map_view
{
	std::string _title;
	std::string _status;
	std::shared_ptr<selected_location_t> _location;
	std::function<void()> _populate_controls;
	// Monotonic request id used to discard stale reverse-geocode results when the
	// user pans the map quickly and multiple background requests are in flight.
	uint64_t _geocode_request_id = 0;
	// The place search behind the panel's search box, owned here before _panel so _panel goes first.
	// An explicit choice on the map supersedes whatever it still has in flight.
	std::unique_ptr<locate_auto_complete_strategy> _place_search;
	// Composed by the location worker: the qualified place name already carrying its Near or
	// Remote form, and the bearing descriptor (docs/locations.md#item-locations) for anything not `at` a place.
	std::string _place_label;
	std::string _bearing;

	struct marker_item
	{
		core::file_path path;
		df::item_element_ptr item;
	};

	// Geotagged collection/current-list items shown as aggregated markers. Collection-only
	// entries stay lightweight until hovered; current-list entries reuse their item element.
	std::vector<marker_item> _marker_items;
	std::vector<marker_item> _pending_marker_items;
	uint32_t _pending_marker_generation = 0;
	// Collection-wide markers are built off the UI thread, so a result that lands after the
	// user has zoomed again describes a map that no longer exists.
	uint32_t _marker_generation = 0;
	df::unique_paths _thumbnail_requests;
	bool run(detach_file_handles& detach);

	// docs/locations.md#places-from-nearby-photos: the review shown in place of the selection's placement, from the
	// panel's link until Back or the view is left.
	enum class nearby_review
	{
		closed,
		// The groups are being found: when it opens, and again after a run or an undo.
		finding,
		shown,
	};

	nearby_review _nearby = nearby_review::closed;
	// The items the review was opened on, fixed then, each with whether a place can be written to it.
	std::vector<std::pair<core::file_path, bool>> _nearby_scope;
	std::vector<std::shared_ptr<locate_nearby_group>> _nearby_groups;
	// The items the review has placed. Their places are its own suggestions taken, so they lend none on.
	df::unique_paths _nearby_placed;
	// The collection was still being read when the groups were found, so more could come.
	bool _nearby_reading = false;
	// The groups found past the most the panel lists, which it says are not shown.
	size_t _nearby_more = 0;
	// Whether every group is ticked, as the panel's Select all shows it.
	bool _nearby_all = false;
	// The group whose place the map is centred on.
	size_t _nearby_shown = 0;
	// Each finding supersedes the one before.
	uint64_t _nearby_generation = 0;
	// The bulk change the review wrote, or was opened on, while Undo can put it back.
	uint64_t _nearby_made = 0;
	// The panel beside the map - the placement's, or the review's - which the view makes again as it needs
	// (controls()); and, while it is the review's, its Select all and each group's row and check box, by id.
	std::unique_ptr<view_controls_host> _panel;
	ui::element_id _nearby_all_check = 0;
	std::vector<ui::element_id> _nearby_rows;
	std::vector<ui::element_id> _nearby_checks;
	// What the workers and the gazetteer hand back reaches the view only while it lives.
	platform::ui_scope _scope;

public:
	locate_view(view_state& state, ui::element_host& host);

	~locate_view() override;

	// False when nothing was written, so the caller can keep the user on the item that failed.
	bool run();
	void run_and_next(bool forward);
	void refresh() override;

	// Whether Add location can run now: on the ticked groups while Places from nearby photos is shown, otherwise on the
	// selection, at the crosshair.
	bool can_run() const;
	// Whether Add location and open next, or previous, can: on the selection alone, so never during the review.
	bool can_run_and_step() const { return !reviews_nearby() && can_run(); }

	// docs/locations.md#places-from-nearby-photos: the review of the selection, opened from the panel's link.
	void review_nearby();
	// The review opened on the last bulk change, Locate's, with Undo ready: from Recent changes.
	void review_nearby_undo();
	// Back to placing the selection.
	void close_nearby_review();
	bool reviews_nearby() const { return _nearby != nearby_review::closed; }
	// Whether Undo can put back the bulk change the review wrote, or was opened on.
	bool can_undo_nearby() const;
	void undo_nearby();

	std::string_view status() override { return _status; }

	void activate(sizei extent) override;
	void deactivate() override;
	void display_changed() override;

	void on_map_panned(const gps_coordinate& new_center) override;
	void on_map_zoomed(int zoom) override;
	void on_marker_hover(view_hover_element& hover, int marker_index, int count, pointi anchor) override;
	void on_marker_clicked(const gps_coordinate& coordinate, int count) override;

	view_controls_host& controls(ui::frame& owner);
	view_controls_host* panel() override;

	void exit() override { _state.view_mode(view_type::items); }

	std::string_view title() override
	{
		_title = std::format("{}: {}", core::app_name(), tt.location_title);
		return _title;
	}

	view_bars bars() const override;

	const std::shared_ptr<selected_location_t>& location() const { return _location; }
	void update_location(const location_t& loc);

	// The place search behind the panel, while the panel exists.
	ui::complete_strategy_t* place_search_for_tests() const;

private:
	void rebuild_markers();
	void select_default_location();
	// Forget the resolved place so a stale name is never shown against a new coordinate, and
	// never written by a Run that happens between the move and the lookup that follows it.
	void clear_resolved_place();
	// An answer the place search still owes would select its first match over this choice.
	void supersede_place_search() const;
	// Queue an async reverse-geocode lookup for the given GPS position. Tags the
	// request with a monotonic id so stale results from earlier requests are
	// discarded when the user pans rapidly or makes an explicit selection.
	void request_reverse_geocode(const gps_coordinate& gps);

	void open_nearby_review();
	// Finds the groups off the UI thread, superseding any finding still running.
	void find_nearby();
	void show_nearby(std::vector<location_suggestion> groups, std::vector<std::string> places, bool reading);
	// Centres the map on a group's place and marks the group, scrolling the panel to it where asked.
	void show_nearby_group(size_t index, bool scroll);
	// Where a group is in the review now; past the end once a finding has replaced it.
	size_t nearby_index(const locate_nearby_group* group) const;
	void nearby_ticked(const locate_nearby_group* group);
	void tick_all_nearby(bool ticked);
	bool run_nearby();
	// The items the run placed lend no place, and the groups are found again without them.
	void nearby_written(uint64_t made);
	std::string nearby_status() const;
	view_controls_host& nearby_controls(ui::frame& owner);
	// Asks for the panel again, once the input that changed what it shows has been handled.
	void rebuild_panel() const;
};
