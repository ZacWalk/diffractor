// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Location assignment view. Provides a map-based interface for setting
// GPS coordinates on selected items, with search and reverse geocoding.
// The map is rendered directly in the main view area (left panel). Places from
// nearby photos reviews the selection's items without a place in groups, each
// beside the photo with one taken nearest in time, and writes the ticked groups
// as one bulk change that Undo puts back: docs/locations.md#places-from-nearby-photos.

#include "pch.h"
#include "model.h"
#include "model_bulk_change.h"
#include "model_db.h"
#include "model_index.h"
#include "model_locations.h"
#include "files.h"
#include "ui_dialog.h"
#include "ui_elements.h"
#include "view_locate.h"
#include "view_list.h"
#include "app_command_status.h"
#include "app_commands.h"

// -------------------------------------------------------------------
// Location autocomplete match for search results
// -------------------------------------------------------------------

class locate_auto_complete_match final : public ui::auto_complete_match
{
public:
	location_match match;
	ui::complete_strategy_t& _parent;

	locate_auto_complete_match(ui::complete_strategy_t& parent, location_match m, const int w) :
		auto_complete_match(view_element_style::can_invoke), match(std::move(m)), _parent(parent)
	{
		weight = w;
	}

	std::string edit_text() const override { return match.location.str(); }

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto logical_bounds = bounds.offset(element_offset);
		const auto bg = calc_background_color(dc);

		if (bg.a > 0.0f)
		{
			dc.draw_rect(logical_bounds, bg);
		}

		auto rr = logical_bounds.inflate(-dc.padding1, 0);

		const auto clr = core::color(dc.colors.foreground, dc.colors.alpha);

		const auto city_text = match.city.text.sv();
		const auto state_text = match.state.text.sv();
		const auto country_text = match.country.text.sv();

		if (!city_text.empty())
		{
			const auto city_extent = dc.measure_text(city_text, render::font_face::dialog,
			                                         render::text_style::single_line, rr.width());
			dc.draw_text(city_text, rr, render::font_face::dialog, render::text_style::single_line, clr, {});
			rr.left += city_extent.cx + dc.padding2;
		}

		std::string sub;
		if (!state_text.empty()) sub += state_text;
		if (!country_text.empty())
		{
			if (!sub.empty()) sub += ", ";
			sub += country_text;
		}

		if (!sub.empty())
		{
			dc.draw_text(sub, rr, render::font_face::dialog, render::text_style::single_line,
			             core::color(dc.colors.foreground, dc.colors.alpha * 0.6f), {});
		}
	}

	sizei measure(render::measure_context& mc, const int cx) const override
	{
		const auto line_height = mc.text_line_height(render::font_face::dialog);
		return {cx, line_height + mc.padding1};
	}

	// Enable mouse hover/click on the result row: without this override the base
	// element returns no controller, so the dropdown only responds to the keyboard.
	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& ctx) override
	{
		return default_controller_from_location(*this, host, loc, element_offset, ctx);
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::click)
		{
			_parent.selected(this, ui::complete_strategy_t::select_type::click);
		}
		else if (event.type == view_element_event_type::double_click)
		{
			_parent.selected(this, ui::complete_strategy_t::select_type::double_click);
		}
	}
};

// -------------------------------------------------------------------
// Location autocomplete strategy using local location database
// -------------------------------------------------------------------

class locate_auto_complete_strategy final : public ui::complete_strategy_t
{
public:
	view_state& _state;
	platform::borrowed<ui::auto_complete_match> _selected;

	// Each keystroke supersedes the last. The gazetteer answers on its own queue, so an older query
	// can return after a newer one and put its matches back in the list - where the first is
	// selected, retargeting the operation to a place the user had already typed past.
	uint64_t _search_generation = 0;

	std::function<void(const location_t&)> _changed;
	platform::ui_scope _scope;

	locate_auto_complete_strategy(view_state& s, std::function<void(const location_t&)> changed) :
		_state(s), _changed(std::move(changed))
	{
		resize_to_show_results = false;
		max_predictions = 15u;
	}

	// A coordinate chosen on the map, or a new item to locate, supersedes any search still on the
	// location queue the same way a keystroke does. Its answer would otherwise select its first match
	// and move the coordinate back to a place the user had moved away from.
	void supersede_pending_search() { ++_search_generation; }

	std::string no_results_message() override { return std::string(tt.type_to_search); }

	void initialise(std::function<void(ui::auto_complete_results)> complete) override
	{
		search({}, std::move(complete));
	}

	void search(const std::string& query, std::function<void(ui::auto_complete_results)> complete) override
	{
		const auto generation = ++_search_generation;

		if (core::is_empty(query))
		{
			_state.queue_ui(_scope.guard([this, generation, complete = std::move(complete)]
			{
				if (_search_generation != generation) return;
				complete({});
			}));
			return;
		}

		const auto limit = max_predictions;
		const auto default_location = setting.default_location;
		auto deliver = _scope.guard(
			[this, generation, limit, complete = std::move(complete)](std::vector<location_match> locally_found)
		{
			if (_search_generation != generation) return;

			ui::auto_complete_results found;
			found.reserve(std::min(locally_found.size(), static_cast<size_t>(limit)));

			// docs/locations.md#location-search: the gazetteer already ranks matches (exact spelling, then
			// population, then distance). Re-sorting on distance alone put a nearby hamlet
			// above the city the user was obviously typing.
			for (auto& local : locally_found)
			{
				if (found.size() >= limit) break;
				found.emplace_back(std::make_unique<locate_auto_complete_match>(*this, std::move(local),
				                                                                static_cast<int>(found.size())));
			}

			complete(std::move(found));
		});

		_state.queue_location([&state = _state, query, limit, default_location,
		                       deliver = std::move(deliver)](const location_cache& locations) mutable
		{
			auto locally_found = locations.auto_complete(query, limit, default_location);
			state.queue_ui([deliver = std::move(deliver), locally_found = std::move(locally_found)]() mutable
			{ deliver(std::move(locally_found)); });
		});
	}

	void selected(ui::auto_complete_match* const i, const select_type /*st*/) override
	{
		if (i)
		{
			if (const auto* const ii = dynamic_cast<const locate_auto_complete_match*>(i); ii && _changed)
			{
				_changed(ii->match.location);
			}

			if (auto* const current = _selected.get())
			{
				current->set_style_bit(view_element_style::selected, false);
			}

			_selected = i;

			if (auto* const current = _selected.get())
			{
				current->set_style_bit(view_element_style::selected, true);
			}
		}
	}

	ui::auto_complete_match* selected() const override { return _selected.get(); }
};

// -------------------------------------------------------------------
// Places from nearby photos: docs/locations.md#places-from-nearby-photos
// -------------------------------------------------------------------

// One group of the review: the items taken without a place near in time to a photo with one, that photo and its
// place, and whether the group is ticked to take that place.
struct locate_nearby_group
{
	location_suggestion suggestion;
	// The place, as the gazetteer names it, else its coordinate.
	std::string place;
	df::item_element_ptr located;
	df::item_elements items;
	bool ticked = false;
};

bulk_change nearby_places_change(const std::vector<location_suggestion>& groups)
{
	bulk_change change;
	change.icon = icon_index::location;
	change.what = std::string(tt.locate_nearby.sv());
	change.view = view_type::locate;

	// Every item is put back the same way, and the items of a group are given the same place, so they share edits.
	metadata_edits taken_out;
	taken_out.remove_location_coordinate = true;
	const auto undo = std::make_shared<const metadata_edits>(std::move(taken_out));

	for (const auto& group : groups)
	{
		metadata_edits placed;
		placed.location_coordinate = group.located.coordinate;
		const auto written = std::make_shared<const metadata_edits>(std::move(placed));
		for (const auto& item : group.items) change.items.push_back({item.path, written, undo});
	}

	return change;
}

namespace
{
	// A group's place as the review names it: the place it is at or near, or how far it lies from the nearest, else its
	// coordinate. Composed beside the gazetteer, so the UI thread receives finished words.
	std::string nearby_place_name(const location_cache& locations, const gps_coordinate coordinate)
	{
		const auto attributed = locations.find_attributed(coordinate);
		auto name = qualified_name(attributed.place);

		if (!name.empty())
		{
			if (attributed.attribution == location_attribution::at) return name;
			if (attributed.attribution == location_attribution::near)
				return str_format(tt.location_near_fmt.sv(), name);
		}

		if (attributed.attribution == location_attribution::remote)
		{
			if (auto bearing = bearing_descriptor(attributed); !bearing.empty()) return bearing;
		}

		return std::format("{} {}", core::to_string(coordinate.latitude(), 5),
		                   core::to_string(coordinate.longitude(), 5));
	}

	// What a group's row says under its photos: how many it holds, and the furthest of them from its photo with a place
	// in time, in whole minutes up.
	std::string nearby_caption(const locate_nearby_group& group)
	{
		int64_t widest = 0;
		for (const auto& item : group.suggestion.items) widest = std::max(widest, std::abs(item.gap_s));
		const auto minutes = std::max<int64_t>(1, (widest + 59) / 60);
		return str_format(tt.locate_nearby_group_fmt.sv(),
		                  format_plural_text(tt.title_item_count_fmt, static_cast<int64_t>(group.items.size())),
		                  format_plural_text(tt.faces_minutes_fmt, minutes));
	}

	// A photo of a group's row: the item, where it is drawn, and its thumbnail as last uploaded.
	struct nearby_thumbnail
	{
		df::item_element_ptr item;
		recti bounds;
		mutable render::texture_ptr texture;
		mutable core::const_surface_ptr uploaded;
		mutable bool requested = false;
	};

	// One group's photos as the review shows them: the photo with a place, marked with one, an arrow, then the photos
	// that would take its place - as many as fit, the last room going to a count of the rest. Lit while the map is
	// centred on the group's place; a press centres it there. Its bubble, and so its name, is the group's place.
	class nearby_photos_element final : public view_element
	{
		view_state& _state;
		std::vector<nearby_thumbnail> _thumbnails;
		std::string _place;
		std::string _caption;
		std::function<void()> _show;
		std::function<bool()> _shown;
		recti _arrow;
		recti _more;
		size_t _more_count = 0;

		// A thumbnail cropped to fill its square, turned as the user's settings show pictures, once it has arrived; until
		// then a placeholder, the thumbnail being asked for the first time it is drawn, as a review can hold more photos
		// than are ever scrolled to.
		void draw_thumbnail(render::draw_context& dc, const nearby_thumbnail& t, const recti at) const
		{
			const auto radius = static_cast<float>(dc.padding1);
			const auto placeholder = core::color(ui::style::colors.dialog_text, 0.08f * dc.colors.alpha);
			const auto surface = t.item->thumbnail_surface();

			if (!is_valid(surface))
			{
				if (is_valid(t.item->thumbnail()))
				{
					t.item->stage_thumbnail_surface(_state._async, true);
				}
				else if (!t.requested)
				{
					t.requested = true;
					_state.item_index.queue_load_thumbnail(t.item, view_invalid::view_redraw);
				}

				dc.draw_rounded_rect(at, placeholder, core::round(radius));
				return;
			}

			if (!t.texture) t.texture = dc.create_texture();
			if (!t.texture) return;

			if (t.uploaded != surface)
			{
				if (t.texture->update(surface) == render::texture_update_result::failed) return;
				t.uploaded = surface;
			}

			// Cropped in the picture's own axes, then turned.
			const auto orientation = t.item->layout_orientation();
			const auto turned = setting.show_rotated && orientation != core::orientation::top_left;
			const auto flips = turned && flips_xy(orientation);
			const auto dims = surface->dimensions();
			const auto want_cx = flips ? at.height() : at.width();
			const auto want_cy = flips ? at.width() : at.height();
			recti source;

			if (static_cast<int64_t>(dims.cx) * want_cy > static_cast<int64_t>(dims.cy) * want_cx)
			{
				const auto cx = core::mul_div(dims.cy, want_cx, std::max(1, want_cy));
				source = recti((dims.cx - cx) / 2, 0, (dims.cx + cx) / 2, dims.cy);
			}
			else
			{
				const auto cy = core::mul_div(dims.cx, want_cy, std::max(1, want_cx));
				source = recti(0, (dims.cy - cy) / 2, dims.cx, (dims.cy + cy) / 2);
			}

			if (turned)
			{
				dc.draw_texture(t.texture, quadd(at).transform(to_simple_transform(orientation)), source,
				                dc.colors.alpha, render::texture_sampler::bilinear);
			}
			else
			{
				dc.draw_texture(t.texture, at, source, dc.colors.alpha, render::texture_sampler::bilinear, radius);
			}
		}

	public:
		nearby_photos_element(view_state& state, const locate_nearby_group& group, std::function<void()> show,
		                      std::function<bool()> shown) :
			view_element(view_element_style::can_invoke | view_element_style::has_tooltip), _state(state),
			_place(group.place), _caption(nearby_caption(group)), _show(std::move(show)), _shown(std::move(shown))
		{
			_thumbnails.reserve(group.items.size() + 1);
			_thumbnails.push_back({group.located});
			for (const auto& item : group.items) _thumbnails.push_back({item});
		}

		void tooltip(view_hover_element& hover, const pointi /*loc*/, const pointi element_offset) const override
		{
			hover.elements->add(std::make_unique<text_element>(_place, render::font_face::dialog,
			                                                   render::text_style::multiline, flex_item::line_break));
			hover.elements->add(std::make_unique<text_element>(_caption, render::font_face::dialog,
			                                                   render::text_style::multiline, flex_item::line_break));
			hover.active_bounds = hover.window_bounds = bounds.offset(element_offset);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			return {cx, core::round(56 * mc.scale_factor)};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;
			const auto side = bounds.height();
			const auto gap = mc.padding1;
			auto x = bounds.left;

			const auto place = [&](nearby_thumbnail& t)
			{
				t.bounds = recti(x, bounds.top, x + side, bounds.bottom);
				x += side + gap;
			};

			place(_thumbnails.front());
			_arrow = recti(x, bounds.top, x + side / 2, bounds.bottom);
			x = _arrow.right + gap;

			const auto photos = _thumbnails.size() - 1;
			const auto room = static_cast<size_t>(std::max(0, (bounds.right - x + gap) / std::max(1, side + gap)));
			const auto shown = photos <= room ? photos : (room > 0 ? room - 1 : 0);

			for (size_t i = 1; i < _thumbnails.size(); ++i)
			{
				if (i <= shown) place(_thumbnails[i]);
				else _thumbnails[i].bounds = {};
			}

			_more_count = photos - shown;
			_more = _more_count > 0 && room > 0 ? recti(x, bounds.top, x + side, bounds.bottom) : recti{};
		}

		void render(render::draw_context& dc, const pointi offset) const override
		{
			const auto r = bounds.offset(offset);
			const auto lit = r.inflate(dc.padding1);
			if (!dc.clip_bounds().intersects(lit)) return;

			if (_shown())
			{
				dc.draw_rounded_rect(lit, core::color(ui::style::colors.dialog_selected_background, dc.colors.alpha),
				                     dc.padding1);
			}

			for (const auto& t : _thumbnails)
			{
				if (!t.bounds.is_empty()) draw_thumbnail(dc, t, t.bounds.offset(offset));
			}

			const auto text = core::color(ui::style::colors.dialog_text, dc.colors.alpha);
			const auto located = _thumbnails.front().bounds.offset(offset);
			const auto badge = recti(located.left, located.bottom - dc.icon_cxy - dc.padding1,
			                         located.left + dc.icon_cxy + dc.padding1 * 2, located.bottom);
			dc.draw_rounded_rect(badge, core::color(ui::style::colors.dialog_background, 0.8f * dc.colors.alpha),
			                     dc.padding1);
			xdraw_icon(dc, icon_index::location, badge, text, {});
			xdraw_icon(dc, icon_index::next, _arrow.offset(offset), text, {});

			if (_more_count > 0 && !_more.is_empty())
			{
				const auto more = _more.offset(offset);
				dc.draw_rounded_rect(more, core::color(ui::style::colors.group_background, dc.colors.alpha),
				                     dc.padding1);
				dc.draw_text(std::format("+{}", _more_count), more, render::font_face::dialog,
				             render::text_style::single_line_center, text, {});
			}
		}

		view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc,
		                                             const pointi element_offset, hit_test_context& ctx) override
		{
			return default_controller_from_location(*this, host, loc, element_offset, ctx);
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::click) _show();

			// The textures belong to the lost device; the thumbnails are uploaded again when next drawn.
			if (event.type == view_element_event_type::free_graphics_resources)
			{
				for (auto& t : _thumbnails)
				{
					t.texture.reset();
					t.uploaded.reset();
				}
			}
		}
	};
}

// -------------------------------------------------------------------
// locate_view implementation
// -------------------------------------------------------------------

class locate_controls_host final : public view_controls_host
{
	// The review's groups are a list to scroll through. The placement's search and its results fill the panel instead.
	bool _scrolls = false;

public:
	locate_controls_host(view_state& state, ui::element_host& holder, const bool scrolls = false) :
		view_controls_host(state, holder), _scrolls(scrolls)
	{
	}

	// The search and its results fill the panel, which does not scroll.
	void layout_controls(render::measure_context& mc) override
	{
		if (_scrolls)
		{
			view_controls_host::layout_controls(mc);
			return;
		}

		if (_controls.empty()) return;

		const auto layout_padding = core::round(mc.padding1 / mc.scale_factor);
		const auto avail_bounds = _bounds.inflate(-layout_padding);
		mc.col_widths = {};
		flex_container_layout column;
		column.direction = flex_direction::column;
		column.wrap = flex_wrap::no_wrap;
		column.align_items = flex_align::start;
		column.padding = {layout_padding, layout_padding};
		_layout_height = layout_flex_elements(_controls, mc, avail_bounds, column).cy;
		_layout_width = avail_bounds.width();
		_label_width = mc.col_widths;
		_scroller.layout({_layout_width, _bounds.height()}, _bounds, {});
	}
};

locate_view::locate_view(view_state& state, ui::element_host& host) : map_view(state, host)
{
	_location = std::make_shared<selected_location_t>();
}

locate_view::~locate_view() = default;

view_controls_host* locate_view::panel()
{
	return _panel.get();
}

void locate_view::clear_resolved_place()
{
	_location->id = 0;
	_place_label.clear();
	_bearing.clear();
}

void locate_view::supersede_place_search() const
{
	if (_place_search) _place_search->supersede_pending_search();
}

ui::complete_strategy_t* locate_view::place_search_for_tests() const
{
	return _place_search.get();
}

void locate_view::update_location(const location_t& loc)
{
	if (!loc.position.is_valid())
	{
		return;
	}

	_location->id = loc.id;
	_location->latitude = loc.position.latitude();
	_location->longitude = loc.position.longitude();

	// The user named this place themselves, so it is `at` by construction rather than by radius.
	_place_label = qualified_name(loc);
	_bearing.clear();

	// Invalidate any in-flight reverse-geocode requests so they don't overwrite
	// the place/state/country we just set from the user's explicit selection.
	++_geocode_request_id;

	set_map_location(loc.position);
	refresh();
}

void locate_view::activate(const sizei extent)
{
	map_view::activate(extent);
	// The crosshair marks the coordinate a placement writes. The review writes each group's own, which its markers show.
	_engine.show_crosshair(!reviews_nearby());
	rebuild_markers();

	if (!reviews_nearby()) select_default_location();
	else if (_nearby_shown < _nearby_groups.size()) show_nearby_group(_nearby_shown, false);
}

void locate_view::rebuild_markers()
{
	core::assert_true(platform::is_ui_thread());

	if (reviews_nearby())
	{
		// Each group's photo with a place, where the group would be placed. A review's groups are few enough to gather
		// here, and the collection's markers still being gathered belong to the placement.
		std::vector<map_engine::marker> markers;
		std::vector<marker_item> marker_items;
		markers.reserve(_nearby_groups.size());
		marker_items.reserve(_nearby_groups.size());

		for (const auto& group : _nearby_groups)
		{
			markers.push_back({group->suggestion.located.coordinate, 1});
			marker_items.push_back({group->suggestion.located.path, group->located});
		}

		++_marker_generation;
		_pending_marker_generation = 0;
		_pending_marker_items.clear();
		_thumbnail_requests.clear();
		_marker_items = std::move(marker_items);
		_engine.set_markers(markers);
		return;
	}

	std::vector<map_engine::marker> markers;
	std::vector<marker_item> marker_items;
	_thumbnail_requests.clear();
	auto excluded = std::make_shared<df::unique_paths>();

	for (const auto& item : _state.selected_items().items())
	{
		excluded->insert(item->path());
	}

	_state.search_items().for_all([&](const df::item_element_ptr& item)
	{
		if (!excluded->contains(item->path()) && item->has_gps())
		{
			const auto metadata = item->metadata();

			if (metadata && metadata->coordinate.is_valid() && excluded->emplace(item->path()).second)
			{
				marker_items.push_back({item->path(), item});
				markers.push_back({metadata->coordinate, 1});
			}
		}
	});

	const auto generation = ++_marker_generation;
	const auto zoom = _engine.zoom_level();
	_pending_marker_generation = generation;
	_pending_marker_items = std::move(marker_items);
	auto gathered = _scope.guard(
		[this, generation](map_engine::marker_snapshot marker_snapshot, const std::vector<core::file_path>& paths)
	{
		if (_marker_generation != generation || _pending_marker_generation != generation) return;

		for (const auto& path : paths)
		{
			_pending_marker_items.push_back({path, {}});
		}

		_marker_items = std::move(_pending_marker_items);
		_pending_marker_generation = 0;
		_engine.set_marker_snapshot(std::move(marker_snapshot));
		_state.invalidate_view(view_invalid::view_redraw);
	});

	_state.queue_async(async_queue::query, [&state = _state, gathered = std::move(gathered), zoom, excluded,
	                                        markers = std::move(markers)]() mutable
	{
		location_matrix_params params;
		params.zoom = zoom;
		auto matrix = state.item_index.build_location_matrix(params, *excluded);

		std::vector<core::file_path> paths;
		paths.reserve(matrix.cells.size());

		for (auto& cell : matrix.cells)
		{
			paths.emplace_back(cell.representative_path);
			markers.push_back({cell.centroid, cell.count});
		}

		auto marker_snapshot = map_engine::prepare_marker_snapshot(markers, zoom);

		state._async.queue_ui([gathered, marker_snapshot = std::move(marker_snapshot),
		                       paths = std::move(paths)]() mutable { gathered(std::move(marker_snapshot), paths); });
	});
}

void locate_view::deactivate()
{
	_populate_controls = nullptr;
	_status.clear();
	// A search still answering belongs to the session being left.
	supersede_place_search();
	// Reset selected location so the next activation re-evaluates from the
	// newly selected items rather than reusing stale data.
	*_location = selected_location_t{};
	clear_resolved_place();
	// Invalidate any in-flight reverse-geocode results from this session.
	++_geocode_request_id;
	// Release the marker set and its item references.
	_engine.set_markers({});
	_marker_items.clear();
	_pending_marker_items.clear();
	_pending_marker_generation = 0;
	// Any collection scan still running belongs to a map that is no longer on screen.
	++_marker_generation;
	_thumbnail_requests.clear();
	// The review belongs to the visit it was opened in, and a finding still running to the review.
	_nearby = nearby_review::closed;
	_nearby_scope.clear();
	_nearby_groups.clear();
	_nearby_placed.clear();
	_nearby_more = 0;
	_nearby_made = 0;
	++_nearby_generation;
	_nearby_rows.clear();
	_nearby_checks.clear();
	_engine.show_crosshair(true);
	map_view::deactivate();
}

void locate_view::display_changed()
{
	// The review keeps the items it was opened on, which the strip it hides would otherwise change.
	if (reviews_nearby()) return;
	select_default_location();
}

void locate_view::on_map_zoomed(const int /*zoom*/)
{
	rebuild_markers();
}

void locate_view::select_default_location()
{
	const auto target = _state.focus_item() ? _state.focus_item() : _state.first_selected().item;
	gps_coordinate initial_loc;

	if (target && target->has_gps())
	{
		if (const auto md = target->metadata(); md && md->coordinate.is_valid()) initial_loc = md->coordinate;
	}

	if (!initial_loc.is_valid() && target)
	{
		const auto target_date = target->calc_media_created();
		auto closest_delta = INT64_MAX;

		if (target_date.is_valid())
		{
			_state.search_items().for_all([&](const df::item_element_ptr& item)
			{
				if (item != target && item->has_gps())
				{
					const auto item_date = item->calc_media_created();
					const auto md = item->metadata();
					if (item_date.is_valid() && md && md->coordinate.is_valid())
					{
						const auto delta = std::abs(item_date - target_date);
						if (delta < closest_delta)
						{
							closest_delta = delta;
							initial_loc = md->coordinate;
						}
					}
				}
			});
		}
	}

	if (!initial_loc.is_valid()) initial_loc = setting.default_location;
	if (!initial_loc.is_valid()) initial_loc = gps_coordinate(48.8566, 2.3522);

	supersede_place_search();
	clear_resolved_place();
	_location->latitude = initial_loc.latitude();
	_location->longitude = initial_loc.longitude();
	set_map_location(initial_loc);
	request_reverse_geocode(initial_loc);
	refresh();
}

void locate_view::on_map_panned(const gps_coordinate& new_center)
{
	// The review writes each group's own place, so moving its map only looks around.
	if (!new_center.is_valid() || reviews_nearby())
	{
		return;
	}

	// Skip work if the centre has not actually moved (zero-distance click).
	if (core::equiv(_location->latitude, new_center.latitude()) &&
	    core::equiv(_location->longitude, new_center.longitude()))
	{
		return;
	}

	// Update coordinates immediately so the UI reflects the new position
	supersede_place_search();
	clear_resolved_place();
	_location->latitude = new_center.latitude();
	_location->longitude = new_center.longitude();
	refresh();

	request_reverse_geocode(new_center);
}

void locate_view::on_marker_hover(view_hover_element& hover, const int marker_index, const int count,
                                  const pointi anchor)
{
	if (marker_index < 0 || marker_index >= static_cast<int>(_marker_items.size()))
	{
		return;
	}

	auto& marker = _marker_items[marker_index];
	if (!marker.item)
	{
		const auto indexed = _state.item_index.find_item(marker.path);
		if (indexed.ft)
		{
			marker.item = std::make_shared<df::item_element>(marker.path, indexed);
		}
	}

	const auto& item = marker.item;
	auto elements = std::make_unique<view_elements>();

	// Thumbnail of the representative photo (mirrors the items-view scrollbar preview).
	// The caption can show even when the representative or its thumbnail is not available yet.
	if (item)
	{
		const auto surface = item->thumbnail_surface();

		if (is_valid(surface)) elements->add(std::make_unique<surface_element>(surface, 160, flex_item::center));
		else if (is_valid(item->thumbnail())) item->stage_thumbnail_surface(_state._async, false, true);
		else if (_thumbnail_requests.emplace(item->path()).second) _state.item_index.queue_load_thumbnail(item);
	}

	// Caption: item count for a cluster, otherwise the representative file name.
	const auto name = item ? item->name().sv() : marker.path.name().sv();
	const auto caption = count > 1 || name.empty() ? format_plural_text(tt.map_items_here_fmt, count)
	                                               : std::string(name);

	elements->add(std::make_unique<text_element>(caption, flex_item::center | flex_item::new_line));

	// Anchor the bubble on the marker; the tooltip system offsets it into screen space.
	hover.elements = std::move(elements);
	hover.window_bounds = recti(anchor.x - 8, anchor.y - 8, anchor.x + 8, anchor.y + 8);
	hover.active_bounds = recti(anchor.x - 12, anchor.y - 12, anchor.x + 12, anchor.y + 12);
	hover.preferred_size = 180;
	hover.horizontal = false;
}

// Here the centre is the answer, so a picked bubble is moved under the crosshair rather than
// marked in place. Contrast Explore's globe, where clicking a cluster searches without moving.
// In the review a bubble is a group's photo with a place, so picking it shows that group.
void locate_view::on_marker_clicked(const gps_coordinate& coordinate, const int /*count*/)
{
	if (!coordinate.is_valid()) return;

	if (reviews_nearby())
	{
		// A bubble can stand for several groups, so the group taken nearest its centre.
		auto nearest = _nearby_groups.size();
		auto nearest_km = 0.0;

		for (size_t i = 0; i < _nearby_groups.size(); ++i)
		{
			const auto km = _nearby_groups[i]->suggestion.located.coordinate.distance_in_kilometers(coordinate);
			if (nearest == _nearby_groups.size() || km < nearest_km)
			{
				nearest = i;
				nearest_km = km;
			}
		}

		show_nearby_group(nearest, true);
		_host.invalidate(ui::host_invalid::tooltip | ui::host_invalid::redraw);
		return;
	}

	supersede_place_search();
	clear_resolved_place();
	_location->latitude = coordinate.latitude();
	_location->longitude = coordinate.longitude();
	set_map_location(coordinate);
	request_reverse_geocode(coordinate);
	refresh();

	// The bubble was anchored to the old view; leaving it up would point at nothing.
	_host.invalidate(ui::host_invalid::tooltip | ui::host_invalid::redraw);
}

void locate_view::request_reverse_geocode(const gps_coordinate& gps)
{
	const auto request_id = ++_geocode_request_id;
	auto named = _scope.guard(
		[this, gps, request_id](const located_place& attributed, const std::string& label, const std::string& bearing)
	{
		// Discard stale results from earlier requests.
		if (request_id != _geocode_request_id) return;

		_place_label = label;
		_bearing = bearing;

		// Only an `at` answer names a place the item is actually in, so only that answer
		// is worth remembering as a recent location.
		_location->id = attributed.attribution == location_attribution::at ? attributed.place.id : 0;
		_location->latitude = gps.latitude();
		_location->longitude = gps.longitude();
		refresh();
	});
	_state._async.queue_location(
		[&async = _state._async, gps, named = std::move(named)](const location_cache& locations)
	{
		// docs/locations.md#item-locations: bounded attribution. find_closest would name a city hundreds of
		// kilometres away with the same confidence as a correct answer.
		const auto attributed = locations.find_attributed(gps);

		// Composed here because the record and its qualification level are only meaningful
		// beside the gazetteer; the UI thread receives a finished answer.
		auto label = qualified_name(attributed.place);

		if (attributed.attribution == location_attribution::near)
		{
			label = str_format(tt.location_near_fmt.sv(), label);
		}
		else if (attributed.attribution == location_attribution::remote && label.empty())
		{
			label = std::string(tt.location_remote.sv());
		}

		async.queue_ui([named, attributed, label, bearing = bearing_descriptor(attributed)]() mutable
		{ named(attributed, label, bearing); });
	});
}

void locate_view::refresh()
{
	const auto has_location = gps_coordinate(_location->latitude, _location->longitude).is_valid();

	if (reviews_nearby())
	{
		_status = nearby_status();
	}
	else if (has_location)
	{
		// The coordinate is always true; the place name is appended only when the gazetteer
		// had one to give, so an empty answer reads as a coordinate rather than as blanks.
		_status = std::format("{} {}", core::to_string(_location->latitude, 5),
		                      core::to_string(_location->longitude, 5));

		if (!_place_label.empty()) _status += std::format(" | {}", _place_label);
		if (!_bearing.empty()) _status += std::format(" | {}", _bearing);
	}
	else
	{
		_status = std::string(tt.location_not_selected);
	}

	_state.invalidate_view(view_invalid::view_layout | view_invalid::status | view_invalid::command_state);
	if (_populate_controls) _populate_controls();
}

bool locate_view::run(detach_file_handles& /*detach*/)
{
	if (!can_run()) return false;

	const auto title = tt.command_locate;
	constexpr auto icon = icon_index::location;

	auto dlg = make_dlg(_host.owner());

	metadata_edits edits;
	edits.location_coordinate = gps_coordinate(_location->latitude, _location->longitude);

	// docs/locations.md#item-locations: only the coordinate is written. Place, state and country are derived from
	// it at read time, so writing them would freeze one gazetteer's answer into the user's file.

	// Only record locations that map to a known place id; "0" is meaningless
	// as a recent-location entry.
	if (_location->id != 0)
	{
		_state.recent_locations.add(core::to_string(_location->id));
	}

	command_status status(_state._async, *dlg, icon, title, _state.selected_count());
	_state.modify_items(status.results(), icon, title, _state.selected_items().items(), edits, &_host);
	status.wait_for_complete();

	return !status.is_canceled() && !status.has_failures();
}

bool locate_view::run()
{
	// The review writes through the bulk change, which detaches what it writes to itself.
	if (reviews_nearby()) return run_nearby();

	detach_file_handles detach(_state);
	return run(detach);
}

bool locate_offers(const df::item_element_ptr& item)
{
	return can_edit_metadata_of(item) && !(setting.locate_only_without_location && item->has_gps());
}

void locate_view::run_and_next(const bool forward)
{
	// The review has no next item to step to.
	if (reviews_nearby()) return;

	// Advancing past a failed or canceled write would report success by moving on.
	detach_file_handles detach(_state);
	if (!run(detach)) return;

	// The strip's own set, so the item moved to is one the strip shows rather than a folder, a file Locate cannot
	// write or one it hides for already having a place.
	if (const auto item = _state.next_item_where(forward, true, locate_offers); item && item != _state.focus_item())
	{
		detach.keep_display_closed();
		_state.select(&_host, item, false, false, false);
	}
}

// Back and next run the same placement as Run and then step, so a list can be walked from the bar. The review places
// its ticked groups, and once it has, offers Undo before running again.
view_bars locate_view::bars() const
{
	if (reviews_nearby())
	{
		if (can_undo_nearby()) return task_view_bars({commands::locate_undo, commands::locate_run});
		return task_view_bars({commands::locate_run});
	}

	return task_view_bars({commands::edit_item_save_and_prev, commands::edit_item_save_and_next, commands::locate_run});
}

view_controls_host& locate_view::controls(ui::frame& owner)
{
	if (reviews_nearby()) return nearby_controls(owner);

	_panel.reset();
	_place_search.reset();
	_panel = std::make_unique<locate_controls_host>(_state, _host);
	auto* const result = _panel.get();
	auto& frame = owner;
	// The review's parts went with its panel.
	_nearby_all_check = 0;
	_nearby_rows.clear();
	_nearby_checks.clear();

	auto sel_changed = [this](const location_t& loc)
	{
		update_location(loc);
	};

	_place_search = std::make_unique<locate_auto_complete_strategy>(_state, sel_changed);
	auto search = std::make_unique<ui::search_control>(frame, _location->search_text, *_place_search);
	search->flex.align_self = flex_align::stretch;

	auto selection_thumbnails = std::make_unique<ui::selection_thumbnails_control>(frame);
	auto target_summary = std::make_unique<text_element>(std::string{});
	auto overwrite_summary = std::make_unique<text_element>(std::string{}, view_element_style::important);
	overwrite_summary->margin = {10, 10};
	overwrite_summary->padding = {10, 10};
	overwrite_summary->update_background_color();

	auto* const thumbs_raw = selection_thumbnails.get();
	auto* const target_raw = target_summary.get();
	auto* const overwrite_raw = overwrite_summary.get();

	std::vector<view_element_ptr> controls;
	controls.emplace_back(
		std::make_unique<view_info_element>(icon_index::location, tt.command_locate, tt.map_instructions));
	controls.emplace_back(std::move(selection_thumbnails));
	controls.emplace_back(std::move(target_summary));
	controls.emplace_back(std::move(overwrite_summary));
	controls.emplace_back(std::make_unique<ui::check_control>(frame, tt.show_without_location,
	                                                          setting.locate_only_without_location, false, false,
	                                                          [this](const bool)
	{ _state.invalidate_view(view_invalid::selector_filter | view_invalid::options_save); }));
	// docs/locations.md#places-from-nearby-photos: the same selection, placed group by group from nearby photos.
	controls.emplace_back(std::make_unique<link_element>(tt.locate_nearby, [this] { review_nearby(); }));

	// The panel's own parts, which it holds while the view holds this.
	_populate_controls = [this, thumbs_raw, target_raw, overwrite_raw, result]
	{
		const auto& items = _state.selected_items();
		df::item_elements gps_items;
		for (const auto& item : items.items())
		{
			if (item->has_gps()) gps_items.emplace_back(item);
		}

		thumbs_raw->selection_async(items.thumbs(), items.size(), _state._async);
		target_raw->text(format_plural_text(tt.be_updated_fmt, items));
		overwrite_raw->text(gps_items.empty()
		                        ? std::string{}
		                        : format_plural_text(tt.gps_overwrite_count_fmt, df::item_set(gps_items)));
		overwrite_raw->is_visible(!gps_items.empty());
		result->scroll_controls();
	};

	controls.emplace_back(std::make_unique<divider_element>());
	controls.emplace_back(std::make_unique<text_element>(tt.type_to_search));
	controls.emplace_back(std::move(search));

	for (const auto& c : controls)
	{
		c->margin.cx = 8;
		c->margin.cy = 4;
	}

	result->_controls = std::move(controls);
	_populate_controls();

	return *result;
}

// -------------------------------------------------------------------
// Places from nearby photos: docs/locations.md#places-from-nearby-photos
// -------------------------------------------------------------------

bool locate_view::can_run() const
{
	if (reviews_nearby())
	{
		return _nearby == nearby_review::shown &&
		       std::ranges::any_of(_nearby_groups, [](const std::shared_ptr<locate_nearby_group>& group)
		{ return group->ticked && !group->items.empty(); });
	}

	return gps_coordinate(_location->latitude, _location->longitude).is_valid() && !_state.selected_items().empty();
}

bool locate_view::can_undo_nearby() const
{
	const auto& change = _state.last_bulk_change();
	return reviews_nearby() && _nearby_made != 0 && change && change->view == view_type::locate &&
	       change->id == _nearby_made;
}

void locate_view::review_nearby()
{
	_nearby_scope.clear();

	for (const auto& item : _state.selected_items().items())
	{
		if (item->is_folder()) continue;
		// One that cannot take a place can still lend its own.
		const auto can_place = can_edit_metadata_of(item);
		if (can_place || item->has_gps()) _nearby_scope.emplace_back(item->path(), can_place);
	}

	_nearby_placed.clear();
	_nearby_made = 0;
	open_nearby_review();
	rebuild_panel();
}

void locate_view::review_nearby_undo()
{
	const auto& change = _state.last_bulk_change();
	if (!change || change->view != view_type::locate) return;

	_nearby_scope.clear();
	_nearby_placed.clear();

	for (const auto& item : change->items)
	{
		_nearby_scope.emplace_back(item.path, true);
		// Placed by a review, so their places are suggestions taken, and lend none on.
		_nearby_placed.emplace(item.path);
	}

	_nearby_made = change->id;
	open_nearby_review();
}

void locate_view::open_nearby_review()
{
	// The placement's panel goes, and with it what its search or the map still owes it.
	_populate_controls = nullptr;
	supersede_place_search();
	++_geocode_request_id;

	_nearby = nearby_review::finding;
	_nearby_groups.clear();
	_nearby_reading = false;
	_nearby_more = 0;
	_nearby_all = false;
	_nearby_shown = 0;
	_engine.show_crosshair(false);
	rebuild_markers();
	find_nearby();
	refresh();
}

void locate_view::close_nearby_review()
{
	if (!reviews_nearby()) return;

	_populate_controls = nullptr;
	_nearby = nearby_review::closed;
	_nearby_scope.clear();
	_nearby_groups.clear();
	_nearby_placed.clear();
	_nearby_more = 0;
	_nearby_made = 0;
	++_nearby_generation;
	_engine.show_crosshair(true);
	rebuild_markers();
	select_default_location();
	rebuild_panel();
}

void locate_view::rebuild_panel() const
{
	// Once the press that asked is handled: it is being handled in the panel this replaces.
	_state.queue_ui(_scope.guard([this]
	{
		if (_state.view_mode() == view_type::locate) _state._events.view_changed(view_type::locate);
	}));
}

void locate_view::find_nearby()
{
	_nearby = nearby_review::finding;
	const auto generation = ++_nearby_generation;
	auto placed = std::make_shared<const df::unique_paths>(_nearby_placed);
	auto found = _scope.guard(
		[this, generation](std::vector<location_suggestion> groups, std::vector<std::string> places, const bool reading)
	{
		if (_nearby_generation != generation || !reviews_nearby()) return;
		show_nearby(std::move(groups), std::move(places), reading);
	});

	_state.queue_async(async_queue::query, [&index = _state.item_index, &async = _state._async,
	                                        found = std::move(found), scope = _nearby_scope, placed = std::move(placed)]
	{
		std::vector<nearby_item> given;
		given.reserve(scope.size());

		// As the index holds them now, which a write's own read-back has brought up to date.
		for (const auto& [path, can_place] : scope)
		{
			const auto file = index.find_item(path);
			if (const auto md = file.metadata.load()) given.push_back({path, md->created(), md->coordinate, can_place});
		}

		// While the collection is being read, the photos with a place found so far are not all there are.
		const auto reading = !index.is_init_complete() || index.scanning_items != 0 || index.indexing != 0;
		auto groups = suggest_nearby_places(given, index.dated_locations(), *placed, nearby_place_gap_s);

		async.queue_location(
			[&async, found, reading, groups = std::move(groups)](const location_cache& locations) mutable
		{
			std::vector<std::string> places;
			places.reserve(groups.size());
			for (const auto& group : groups)
				places.emplace_back(nearby_place_name(locations, group.located.coordinate));

			async.queue_ui([found, reading, groups = std::move(groups), places = std::move(places)]() mutable
			{ found(std::move(groups), std::move(places), reading); });
		});
	});
}

void locate_view::show_nearby(std::vector<location_suggestion> groups, std::vector<std::string> places,
                              const bool reading)
{
	// The panel lists each group in full, so a review of a vast selection lists the first it finds and says how many
	// more there are, rather than a panel too long to lay out.
	constexpr size_t most_listed = 250;
	_nearby_more = groups.size() > most_listed ? groups.size() - most_listed : 0;
	if (_nearby_more > 0) groups.resize(most_listed);

	// As the listing holds them, else as the index does, as a bulk change finds its items.
	const auto listed = _state.existing_items();
	const auto item_of = [this, &listed](const core::file_path& path) -> df::item_element_ptr
	{
		if (auto found = listed.find(path)) return found;
		auto indexed = _state.item_index.find_item(path);
		if (!indexed.ft) indexed.ft = files::file_type_from_name(path);
		return std::make_shared<df::item_element>(path, indexed);
	};

	_nearby_groups.clear();
	_nearby_groups.reserve(groups.size());

	for (size_t i = 0; i < groups.size(); ++i)
	{
		auto group = std::make_shared<locate_nearby_group>();
		group->suggestion = std::move(groups[i]);
		if (i < places.size()) group->place = std::move(places[i]);
		group->located = item_of(group->suggestion.located.path);
		group->items.reserve(group->suggestion.items.size());
		for (const auto& item : group->suggestion.items) group->items.emplace_back(item_of(item.path));
		_nearby_groups.emplace_back(std::move(group));
	}

	_nearby = nearby_review::shown;
	_nearby_reading = reading;
	_nearby_all = false;
	_nearby_shown = 0;
	rebuild_markers();
	if (!_nearby_groups.empty()) set_map_location(_nearby_groups.front()->suggestion.located.coordinate);
	refresh();
	rebuild_panel();
}

void locate_view::show_nearby_group(const size_t index, const bool scroll)
{
	if (index >= _nearby_groups.size()) return;

	_nearby_shown = index;
	set_map_location(_nearby_groups[index]->suggestion.located.coordinate);

	// The rows are the review's panel's, listed while it is the panel shown.
	if (auto* const row = scroll && index < _nearby_rows.size()
	                          ? find_panel_part<view_element>(_panel, _nearby_rows[index])
	                          : nullptr)
	{
		_panel->scroll_into_view(row->bounds);
	}

	_state.invalidate_view(view_invalid::view_redraw);
}

size_t locate_view::nearby_index(const locate_nearby_group* const group) const
{
	const auto found = std::ranges::find_if(_nearby_groups, [group](const std::shared_ptr<locate_nearby_group>& g)
	{ return g.get() == group; });
	return static_cast<size_t>(found - _nearby_groups.begin());
}

void locate_view::nearby_ticked(const locate_nearby_group* const group)
{
	show_nearby_group(nearby_index(group), false);

	const auto all = !_nearby_groups.empty() &&
	                 std::ranges::all_of(_nearby_groups,
	                                     [](const std::shared_ptr<locate_nearby_group>& g) { return g->ticked; });

	if (all != _nearby_all)
	{
		_nearby_all = all;
		if (auto* const check = find_panel_part<ui::check_control>(_panel, _nearby_all_check))
			check->show_bound_value();
	}

	refresh();
}

void locate_view::tick_all_nearby(const bool ticked)
{
	for (const auto& group : _nearby_groups) group->ticked = ticked;

	for (const auto id : _nearby_checks)
	{
		if (auto* const check = find_panel_part<ui::check_control>(_panel, id)) check->show_bound_value();
	}

	refresh();
}

bool locate_view::run_nearby()
{
	if (!can_run()) return false;

	std::vector<location_suggestion> ticked;

	for (const auto& group : _nearby_groups)
	{
		if (group->ticked) ticked.emplace_back(group->suggestion);
	}

	auto change = nearby_places_change(ticked);
	const auto items = _state.bulk_change_items(change);
	const auto dlg = make_dlg(_host.owner());
	command_status status(_state._async, *dlg, icon_index::location, tt.locate_nearby, items.size());
	const auto made = _state.run_bulk_change(status.results(), std::move(change), items, &_host);
	status.wait_for_complete();

	// Found again once the write's own work on the UI thread, which keeps the change for Undo, is done.
	_nearby = nearby_review::finding;
	_state.queue_ui(_scope.guard([this, made]
	{
		if (reviews_nearby()) nearby_written(made);
	}));
	refresh();

	return !status.is_canceled() && !status.has_failures();
}

void locate_view::nearby_written(const uint64_t made)
{
	// A run that wrote nothing leaves the change before it to be undone, as it leaves the last bulk change.
	if (const auto& change = _state.last_bulk_change(); change && change->id == made)
	{
		_nearby_made = made;
		for (const auto& item : change->items) _nearby_placed.emplace(item.path);
	}

	find_nearby();
	refresh();
}

void locate_view::undo_nearby()
{
	if (!can_undo_nearby()) return;

	const auto& change = _state.last_bulk_change();
	const auto title = std::format("{}: {}", tt.platform_text.menu_undo, change->what);
	const auto dlg = make_dlg(_host.owner());
	command_status status(_state._async, *dlg, icon_index::undo, title, change->items.size());
	_state.undo_bulk_change(status.results(), &_host);
	status.wait_for_complete();

	// The items put back are without a place again, so they are found again, once the undo's own work is done.
	_nearby = nearby_review::finding;
	_state.queue_ui(_scope.guard([this]
	{
		if (reviews_nearby())
		{
			find_nearby();
			refresh();
		}
	}));
	refresh();
}

std::string locate_view::nearby_status() const
{
	if (_nearby == nearby_review::finding) return std::string(tt.searching_text.sv());

	int64_t ticked = 0;
	std::string_view first;

	for (const auto& group : _nearby_groups)
	{
		if (!group->ticked) continue;

		for (const auto& item : group->items)
		{
			if (ticked++ == 0) first = item->name().sv();
		}
	}

	if (ticked > 0) return format_plural_text(tt.be_updated_fmt, first, ticked, {});
	if (_nearby_groups.empty() && _nearby_reading) return std::string(tt.explore_reading.sv());
	return format_plural_text(tt.locate_nearby_groups_fmt, static_cast<int64_t>(_nearby_groups.size()));
}

view_controls_host& locate_view::nearby_controls(ui::frame& owner)
{
	_panel.reset();
	_place_search.reset();
	_panel = std::make_unique<locate_controls_host>(_state, _host, true);
	auto* const result = _panel.get();
	_nearby_rows.clear();
	_nearby_checks.clear();
	_nearby_all_check = 0;

	std::vector<view_element_ptr> controls;
	controls.emplace_back(
		std::make_unique<view_info_element>(icon_index::location, tt.locate_nearby, tt.locate_nearby_info));
	controls.emplace_back(std::make_unique<link_element>(tt.command_browse_back, [this] { close_nearby_review(); }));

	// Why there are no groups, or none yet, or more to come.
	auto note = std::make_unique<text_element>(std::string{});
	auto* const note_raw = note.get();
	controls.emplace_back(std::move(note));
	auto undo_note = std::make_unique<text_element>(tt.bulk_undo_info);
	auto* const undo_note_raw = undo_note.get();
	controls.emplace_back(std::move(undo_note));

	if (!_nearby_groups.empty())
	{
		auto all = std::make_unique<ui::check_control>(owner, tt.command_select_all, _nearby_all, false, false,
		                                               [this](const bool ticked) { tick_all_nearby(ticked); });
		_nearby_all_check = all->id();
		controls.emplace_back(std::move(all));
		controls.emplace_back(std::make_unique<divider_element>());
	}

	for (const auto& group : _nearby_groups)
	{
		// Named by its place and when its photo with one was taken, which tells groups at one place apart.
		const auto label = ui::escape_mnemonic(
			std::format("{} \u00B7 {}", group->place, platform::format_date_time(group->suggestion.located.created)));
		// The check box is bound to the group, which its callback keeps while the panel holds it.
		auto check = std::make_unique<ui::check_control>(owner, label, group->ticked, false, false,
		                                                 [this, group](const bool) { nearby_ticked(group.get()); });
		const auto check_id = check->id();
		const auto shown = [this, g = group.get()]
		{
			return _nearby_shown < _nearby_groups.size() && _nearby_groups[_nearby_shown].get() == g;
		};
		const auto show = [this, g = group.get()]
		{
			show_nearby_group(nearby_index(g), false);
		};

		auto row = std::make_unique<ui::group_control>();
		const auto row_id = row->id();
		row->add(std::move(check));
		row->add(std::make_unique<nearby_photos_element>(_state, *group, show, shown));
		row->add(std::make_unique<text_element>(nearby_caption(*group)));
		controls.emplace_back(std::move(row));
		_nearby_rows.emplace_back(row_id);
		_nearby_checks.emplace_back(check_id);
	}

	for (const auto& c : controls)
	{
		c->margin.cx = 8;
		c->margin.cy = 4;
	}

	result->_controls = std::move(controls);

	// The panel's own parts, which it holds while the view holds this.
	_populate_controls = [this, note_raw, undo_note_raw, result]
	{
		// While the collection is being read, the review never says there are no groups.
		std::string said;

		if (_nearby == nearby_review::finding)
		{
			said = tt.searching_text.sv();
		}
		else
		{
			if (_nearby_more > 0)
				said = format_plural_text(tt.locate_nearby_more_fmt, static_cast<int64_t>(_nearby_more));
			if (_nearby_reading) said += std::format("{}{}", said.empty() ? "" : "\n", tt.explore_reading.sv());
			else if (_nearby_groups.empty() && !can_undo_nearby()) said = tt.locate_nearby_none.sv();
		}

		note_raw->text(said);
		note_raw->is_visible(!said.empty());
		undo_note_raw->is_visible(can_undo_nearby());
		result->scroll_controls();
	};
	_populate_controls();

	return *result;
}
