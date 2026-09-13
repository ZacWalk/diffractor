// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Items grid/list view. Displays thumbnails in grid layout, handles
// selection, keyboard navigation, context menus, and item interactions. Also
// builds the selection detail pane, including the verbose metadata block tree, and the stack of
// panels a selection is presented as, which fullscreen shares; and the line above the results that says how a
// search was answered, or that the collection is being read the first time, with what it counts in the background.

#include "pch.h"
#include "model.h"
#include "model_index.h"
#include "model_db.h"
#include "ui_view.h"
#include "ui_dialog.h"
#include "ui_controls.h"
#include "ui_c64.h"
#include "ui_document.h"
#include "ui_sid.h"
#include "ui_tracker.h"
#include "view_items.h"
#include "app_sidebar.h"
#include "app_command_line.h"
#include "libdesktop/ui/list_selection.h"

static view_element* find_center_scroll_element(const std::vector<view_element_ptr>& elements,
                                                const view_scroller& scroller)
{
	const auto logical_bounds = scroller.client_bounds().offset(0, scroller.scroll_offset().y);
	const auto center_y = logical_bounds.center().y;
	auto closest_distance = INT_MAX;
	view_element* result = nullptr;

	for (const auto& element : elements)
	{
		if (!element->is_visible() || !element->bounds.intersects(logical_bounds)) continue;
		const auto distance = std::abs(element->bounds.center().y - center_y);
		if (distance < closest_distance)
		{
			closest_distance = distance;
			result = element.get();
		}
	}

	return result;
}

// Shared pointer behaviour for the item grid. Both grid gestures track the item under the pointer,
// scrub preview-video frames while hovering and open on double click; only what happens between
// button down and button up differs.
class item_pointer_controller : public view_controller
{
protected:
	items_view& _parent;
	view_scroller& _scroller;
	view_state& _state;
	bool _tracking = false;
	bool _cancel = false;
	pointi _last_logical_loc;
	pointi _start_logical_loc;
	df::item_element_ptr _hover_item;

	item_pointer_controller(ui::element_host& host, items_view& parent, view_state& s, view_scroller& scroller,
	                        df::item_element_ptr i, const pointi loc) :
		view_controller(host, {}), _parent(parent), _scroller(scroller), _state(s),
		_last_logical_loc(scroller.device_to_logical(loc)), _start_logical_loc(_last_logical_loc),
		_hover_item(std::move(i))
	{
		if (_hover_item)
		{
			_state.hover_item(&_host, _hover_item, true);

			// The item's own region, expanded caption and all. Keeping it inside the grid, and keeping
			// the pin badge reachable, are the hit test's business rather than this constructor's.
			_bounds = _scroller.logical_to_device(_hover_item->interactive_bounds());
		}
	}

	void released() noexcept override
	{
		if (_hover_item)
		{
			_state.hover_item(&_host, _hover_item, false);
		}
	}

	// Scrubs the preview frame of a hovered video from the pointer x position.
	void update_hover_preview(const pointi loc) const
	{
		if (_tracking || !_hover_item || !_hover_item->file_type()->has_trait(file_traits::preview_video)) return;

		const auto item_bounds = _hover_item->bounds;

		if (item_bounds.contains(_scroller.device_to_logical(loc)))
		{
			_state.load_hover_thumb(_hover_item, loc.x - item_bounds.left, item_bounds.width());
		}
	}

	void open_item(const df::item_element_ptr& i)
	{
		if (!i) return;

		_state.open(&_parent._host, i);

		if (i->file_type()->is_media() && !_state.is_full_screen)
		{
			_state.toggle_full_screen();
		}

		_state.stop_slideshow();
		_cancel = true;
	}

public:
	bool on_event(const ui::controller_event& event) override
	{
		return ui::dispatch(event, [this](const ui::escape_event&) -> bool
		{
			if (!_tracking) return false;
			_cancel = true;
			return true;
		});
	}
};

class item_select_controller final : public item_pointer_controller
{
	bool _selecting = false;
	ui::edge_scroll _edge_scroll;

public:
	item_select_controller(ui::element_host& host, items_view& parent, view_state& s, view_scroller& scroller,
	                       df::item_element_ptr i, const pointi loc) :
		item_pointer_controller(host, parent, s, scroller, std::move(i), loc)
	{
	}

private:
	void released() noexcept override
	{
		// Ending clears the highlight bit across every group the selection rectangle touched,
		// so there is no need to walk all items here.
		if (_tracking)
		{
			end_selecting();
		}
		item_pointer_controller::released();
	}

public:
	platform::cursor cursor() const override
	{
		return _selecting ? platform::cursor::select : platform::cursor::normal;
	}

	recti calc_logical_selection_bounds() const
	{
		return _selecting ? recti(_start_logical_loc, _last_logical_loc).normalise() : recti();
	}

	void draw(render::draw_context& rc) override
	{
		if (_selecting)
		{
			// Drawn from the logical rectangle rather than the device one, because auto-scroll moves
			// the content under a stationary pointer: a device-space marquee then sat still over items
			// that were not going to be selected. Clipped to the grid so it never paints over the
			// preview pane or the sidebar.
			const auto selection = _scroller.logical_to_device(calc_logical_selection_bounds())
			                           .intersection(_scroller.client_bounds());
			if (!selection.is_empty())
			{
				rc.draw_rect(selection, ui::marquee_fill(rc.colors.alpha));
			}
		}
	}

	// Once the pointer is out of the start area the press is a band until it is let go, as every list's band is:
	// back over the press, it is a band that small rather than a click again.
	void update_state()
	{
		const auto previous_sel_bounds = calc_logical_selection_bounds();

		_selecting = _tracking && !_cancel && (_selecting || ui::is_drag(_start_loc, _last_loc));
		_last_logical_loc = _scroller.device_to_logical(_last_loc);
		apply_highlight(previous_sel_bounds);
	}

	// The highlight bit is transient rubber-band paint that is drawn like selection but is not
	// selection, so the gesture that set it also clears it. Left behind it makes an unselected item
	// keep a selected background that the selection list contradicts and no click can clear.
	void end_selecting()
	{
		const auto previous_sel_bounds = calc_logical_selection_bounds();
		_selecting = false;
		_tracking = false;
		apply_highlight(previous_sel_bounds);
	}

	void apply_highlight(const recti previous_sel_bounds) const
	{
		const auto logical_selection_bounds = calc_logical_selection_bounds();
		const auto changed_bounds = logical_selection_bounds.make_union(previous_sel_bounds);

		for (const auto& group : _state.groups())
		{
			if (group->bounds.intersects(changed_bounds))
			{
				for (const auto& i : group->items())
				{
					i->set_style_bit(view_element_style::highlight, i->bounds.intersects(logical_selection_bounds),
					                 _host);
				}
			}
		}

		_host.frame().invalidate();
	}

	void invoke_select(const platform::key_state keys, const bool perform_open)
	{
		if (_cancel) return;

		if (_selecting)
		{
			_state.select(&_parent._host, calc_logical_selection_bounds(), keys.primary());
			_state.stop_slideshow();
			return;
		}

		const auto i = _state.item_from_location(_last_logical_loc);

		if (i)
		{
			_state.select(&_parent._host, i, keys.primary(), keys.shift, false);
			_state.stop_slideshow();

			if (perform_open)
			{
				open_item(i);
			}
		}
	}

	bool on_event(const ui::controller_event& event) override
	{
		return ui::dispatch_or(
			event, [this](const ui::controller_event& ev) { return item_pointer_controller::on_event(ev); },
			[this](const ui::pointer_down_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_tracking = true;
			_cancel = false;
			_selecting = false;
			_edge_scroll.reset();
			_last_logical_loc = _start_logical_loc = _scroller.device_to_logical(e.loc);
			update_state();
		},
			[this](const ui::pointer_move_event& e)
		{
			_last_loc = e.loc;
			update_state();
			carry();
			update_hover_preview(e.loc);
		},
			// A release selects only after a press here: the press of a click that closed a menu is the menu's, and its
			// release alone is no click on an item.
			[this](const ui::pointer_up_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			if (!_tracking) return;

			_last_loc = e.loc;
			update_state();

			invoke_select(e.keys, false);

			end_selecting();
		},
			[this](const ui::double_click_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_last_loc = e.loc;
			update_state();
			invoke_select(e.keys, true);
			end_selecting();
		}, [this](const ui::escape_event&) -> bool
		{
			if (!_tracking) return false;
			_cancel = true;
			update_state();
			return true;
		}, [this](const ui::tick_event&) { carry(); });
	}

	// A band held near the top or the bottom carries the items along, at the pace a drag carries every list.
	void carry()
	{
		if (!_selecting) return;

		const auto client_bounds = _scroller.client_bounds();
		const auto step = _edge_scroll.step(_last_loc.y, client_bounds.top, client_bounds.bottom,
		                                    _host.frame().scale_factor());
		if (step == 0) return;

		_scroller.offset(_host, 0, step);

		// The pointer is stationary while the content moves, so the logical end of the rectangle
		// only follows if it is recomputed here. Without this the highlight froze during the
		// scroll and the whole scrolled-past run appeared in the selection at the release.
		update_state();
	}
};

class item_drag_controller final : public item_pointer_controller
{
	bool _drag_started = false;

public:
	item_drag_controller(ui::element_host& host, items_view& parent, view_state& s, view_scroller& scroller,
	                     df::item_element_ptr i, const pointi loc) :
		item_pointer_controller(host, parent, s, scroller, std::move(i), loc)
	{
	}

	bool on_event(const ui::controller_event& event) override
	{
		return ui::dispatch_or(event,
		                       [this](const ui::controller_event& ev) { return item_pointer_controller::on_event(ev); },
		                       [this](const ui::pointer_down_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_tracking = true;
			_cancel = false;
			_last_logical_loc = _start_logical_loc = _scroller.device_to_logical(e.loc);
			_drag_started = false;
		},
		                       [this](const ui::pointer_move_event& e)
		{
			_last_loc = e.loc;

			// Leaving the tile is not enough on its own: the tiles abut, so a press near an edge turned a
			// one-pixel twitch into a drag of the whole selection. The distance every press goes before it is a
			// drag has to be covered as well, so one surface does not hold two thresholds.
			if (_tracking && !_cancel && !_bounds.contains(e.loc) && ui::is_drag(_start_loc, e.loc))
			{
				start_drag();
			}
			else
			{
				update_hover_preview(e.loc);
			}
		},
		                       [this](const ui::pointer_up_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_last_loc = e.loc;
			const auto pressed = std::exchange(_tracking, false);

			if (pressed && !_drag_started && !_cancel && _hover_item)
			{
				_state.select(&_parent._host, _hover_item, e.keys.primary(), e.keys.shift, false);
				_state.stop_slideshow();
			}
		}, [this](const ui::double_click_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_last_loc = e.loc;
			open_item(_hover_item);
		});
	}

	void start_drag()
	{
		// Letting go of the displayed media waits, handling input meanwhile, and a move handled there
		// came back in here. One press starts one drag.
		if (!_hover_item || _drag_started) return;
		_drag_started = true;

		core::scope_locked_inc l(df::dragging_items);
		detach_file_handles detach(_state);

		// The release or Escape that ends the gesture can be handled in that wait too, and a drag begun
		// without the button held drops wherever the next click lands. The system's drag follows the user's own
		// mouse, so an agent's drag is not handed to it: it would drop wherever that mouse is.
		if (_tracking && !_cancel && !platform::is_agent_session())
		{
			_host.perform_drag(_state.selected_items().file_paths(), _state.selected_items().folder_paths());
		}

		_tracking = false;
		_state.invalidate_view(view_invalid::controller);
	}
};

void items_view::activate(const sizei extent)
{
	_client_extent = extent;
	_visible_items_valid = false;
	// Explore's globe may have been turned meanwhile, and the sidebar's is the same globe smaller.
	_sidebar->follow_globe_turns();
	update_media_elements();
}

void items_view::deactivate()
{
	// A view that is not on screen claims no item visibility and queues no thumbnail work.
	// app_frame::tick drives retry_visible_thumbnails whichever view is current, so a retained
	// working set would keep scanning for a grid the user can no longer see.
	for (const auto& i : _visible_items) i.i->is_visible(false);
	_visible_items.clear();
	_draw_items.clear();
	_visible_items_valid = false;
	_state.item_index.clear_visible_thumbnails(this);

	// Nor does it keep the keyboard for a document no longer on screen: Copy in the view that
	// replaces it acts on what that view shows.
	release_document();
}

// The panel's document and texts give Copy, Cut and Select all back to the items; what is selected in them stays,
// dimmed.
void items_view::release_document() const
{
	if (!_display) return;

	auto released = _display->_texts && _display->_texts->release();

	if (_display->_document && _display->_document->focused)
	{
		_display->_document->focused = false;
		released = true;
	}

	if (released) _host.invalidate(ui::host_invalid::redraw);
}

void items_view::refresh()
{
	_state.open(&_host, _state.search(), {});
}

items_view::items_view(view_state& s, ui::element_host& host) :
	_state(s), _host(host), _sidebar(std::make_unique<sidebar_host>(s, &host))
{
	_items_scroller.minimap = true;
	_items_scroller.popup_func = [this](view_hover_element& hover, const pointi loc)
	{
		items_scroll_popup(hover, loc);
	};
	_items_scroller.changed_func = [this]
	{
		update_visible_items_list();
	};
	_media_scroller.changed_func = [this]
	{
		_state.invalidate_view(view_invalid::view_redraw);
	};

	_metadata_tree->invalidate = [this]
	{
		_state.invalidate_view(view_invalid::view_layout | view_invalid::view_redraw | view_invalid::controller);
	};
}

items_view::~items_view()
{
	// A listing held by a latched controller can outlive the view; without this its next toggle
	// would call back into a destroyed view.
	_metadata_tree->invalidate = nullptr;
	ui::stop_animation(this);
}

bool items_view::sidebar_visible() const
{
	return setting.show_sidebar && _sidebar_width > 0 && _display && !_display->is_zoom_mode() &&
	       !_display->comparing();
}

int items_view::content_left() const
{
	return sidebar_visible() ? _sidebar_width + _sidebar_splitter_width : 0;
}

recti items_view::sidebar_bounds() const
{
	return sidebar_visible() ? recti{0, 0, _sidebar_width + _sidebar_splitter_width, _client_extent.cy} : recti{};
}

recti items_view::sidebar_splitter_bounds() const
{
	return sidebar_visible() ? recti{_sidebar_width, 0, _sidebar_width + _sidebar_splitter_width,
	                                 _sidebar->can_scroll() ? _client_extent.cy / 2 : _client_extent.cy}
	                         : recti{};
}

void items_view::sidebar_width(const int x)
{
	const auto min_width = std::max(_scroll_width * 3, core::round(64 * _scale_factor));
	const auto max_width = std::max(min_width, _client_extent.cx / 3);
	const auto width = std::clamp(x, min_width, max_width);
	if (width == _sidebar_width) return;
	setting.sidebar.width = core::round(width / _scale_factor);
	_state.invalidate_view(view_invalid::view_layout);
}

class sidebar_splitter_controller final : public view_controller
{
	items_view& _view;
	int _start_width = 0;
	bool _tracking = false;

public:
	sidebar_splitter_controller(ui::element_host& host, items_view& view, const recti bounds) :
		view_controller(host, bounds), _view(view)
	{
		_view._sidebar_splitter_active++;
	}

private:
	void released() noexcept override { _view._sidebar_splitter_active--; }

public:
	void draw(render::draw_context& dc) override
	{
		_view.draw_splitter(dc, _view.sidebar_splitter_bounds(), true, _tracking);
	}

	platform::cursor cursor() const override { return platform::cursor::left_right; }

	bool on_event(const ui::controller_event& event) override
	{
		return ui::dispatch(event,
		                    [this](const ui::pointer_down_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_tracking = true;
			_start_width = _view._sidebar_width;
			_view.sidebar_width(e.loc.x);
		},
		                    [this](const ui::pointer_move_event& e)
		{
			if (_tracking) _view.sidebar_width(e.loc.x);
		},
		                    [this](const ui::pointer_up_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			if (_tracking) _view.sidebar_width(e.loc.x);
			_tracking = false;
			// The width is persisted once here rather than on every move, which would write the whole
			// settings store to the registry for each pointer message.
			_view._state.invalidate_view(view_invalid::options_save);
		}, [this](const ui::escape_event&) -> bool
		{
			if (!_tracking) return false;
			_tracking = false;
			_view.sidebar_width(_start_width);
			_view._state.invalidate_view(view_invalid::options_save);
			return true;
		});
	}
};

bool items_view::is_caption_area(const pointi /*loc*/) const
{
	return false;
}

// The list's own controls sit at the end of the status bar, where they stay on screen however far
// the list scrolls: size and filter first, then the type filters and subfolders, then the totals
// beside the grouping they are not part of. The bar starts under the sidebar with one toolbar: where there
// is another screen, the button that shows the selection on it; the Options cog, beside the overview of the
// collection Options opens on; Tools, Playback options and the session's Recent changes, as icons; then Open,
// labelled with what is selected, where a file browser's status bar says it.
view_bars items_view::bars() const
{
	return {
		.navigation = true,
		.bottom = {bar_control::item_size, bar_control::item_filter, commands::filter_photos, commands::filter_videos,
	               commands::filter_audio, commands::browse_recursive, bar_control::item_totals,
	               commands::menu_group_toolbar},
		.bottom_leading =
			{
				commands::view_other_screen,
				commands::options,
				commands::menu_tools,
				commands::playback_menu,
				commands::menu_recent_changes,
				commands::menu_open_status,
			},
	};
}

namespace
{
	std::unique_ptr<link_element> make_chip(const std::string& text, std::function<void()> invoke,
	                                        std::function<void(view_hover_element&)> tooltip, const bool latched)
	{
		auto chip = std::make_unique<link_element>(text, std::move(invoke), std::move(tooltip),
		                                           render::font_face::dialog, render::text_style::multiline_center,
		                                           flex_item::center);
		chip->full_background(true);
		chip->padding = {6, 4};
		chip->margin = {3, 0};
		chip->set_style_bit(view_element_style::selected, latched);
		return chip;
	}

	// docs/locations.md#the-places-row: a collapsed row still has to say what it is and how much it holds, or the
	// user cannot tell whether opening it is worth the height it will take.
	view_element_ptr make_row_header(const std::string_view title, const uint32_t count, std::function<void()> expand)
	{
		auto header = std::make_unique<link_element>(std::format("{}|{}", title, core::format_count(count)),
		                                             std::move(expand), render::font_face::dialog,
		                                             render::text_style::single_line, flex_item::center);
		header->padding = {6, 4};
		return header;
	}
}

namespace
{
	// docs/locations.md#the-places-row: the places as chips, then the one-line header the row shrinks to, which the
	// row holds; collapsed shows the header alone, or the chips alone.
	class places_row final : public view_elements
	{
	public:
		places_row() : view_elements(flex_item::stretch) {}

		void collapsed(const bool v) const
		{
			for (size_t i = 0; i < _children.size(); ++i) _children[i]->is_visible(i + 1 == _children.size() ? v : !v);
		}
	};
}

// docs/locations.md#the-places-row: the breakdown row is the only optional row, and it collapses to a one-line
// header when it would otherwise bury the items the user came to see. It never holds a captured
// control while it is asked to collapse.
void items_view::apply_control_row_budget(render::measure_context& mc, const int width, const int budget)
{
	places_row* row = nullptr;
	for (const auto& part : _listing)
		if (_breakdown_row && part.made && part.made->id() == _breakdown_row)
			row = dynamic_cast<places_row*>(part.made.get());
	if (!row) return;

	row->collapsed(false);
	const auto natural_height = row->measure(mc, width).cy;
	row->collapsed(natural_height > budget && !_breakdown_expanded);
}

// docs/locations.md#the-places-row: the top places inside the current results. Hidden when the grouping is
// already by location, because the group headers already say this.
// A related search answers about one item, so the view says which item and how that item stands
// against the collection. That explanation used to be reachable only by hovering a badge, where it
// could not be read alongside the answer it belongs to (docs/collections.md section 7).
view_element_ptr items_view::build_related_header_row() const
{
	const auto& search = _state.search();

	if (!search.has_related()) return {};

	const auto& related = search.related();
	const auto name = related.path.name();

	if (name.is_empty()) return {};

	auto row = std::make_unique<view_elements>(flex_item::center);

	auto title = std::make_unique<text_element>(std::format("{} | {}", tt.command_related.sv(), name.sv()),
	                                            render::font_face::dialog, render::text_style::single_line_center,
	                                            flex_item::center);
	title->padding = {6, 4};
	row->add(std::move(title));

	// The anchor is part of its own answer, so its presence is read from the results rather than
	// recomputed here. It stays absent while presence is still resolving.
	for (const auto& item : _state.search_items().items())
	{
		if (item->path() != related.path) continue;
		if (item->presence() == item_presence::unknown) break;

		auto presence = std::make_unique<text_element>(item_presence_text(item->presence(), false),
		                                               render::font_face::dialog,
		                                               render::text_style::single_line_center, flex_item::center);
		presence->padding = {6, 4};
		row->add(std::move(presence));
		break;
	}

	return row;
}

view_element_ptr items_view::build_location_breakdown_row()
{
	_breakdown_row = 0;

	const auto& timeline = _state.visits();
	const auto current = _state.search();

	const auto has_location_context = current.has_term_type(df::search_term_type::location) ||
	                                  current.has_term_type(df::search_term_type::area);
	const auto want_places = has_location_context && _state.group_order() != group_by::location &&
	                         timeline.places.size() > 1;

	if (!want_places) return {};

	auto row = std::make_unique<places_row>();
	auto total_count = 0u;

	if (want_places)
	{
		for (const auto& place : timeline.places)
		{
			total_count += place.count;
			auto text = std::format("{}|{}", place.name, core::format_count(place.count));

			// The bubble names the place in full, because the chip is only as specific as it can
			// be in the width it has.
			const auto action = df::visit_place_detail(place);

			auto chip = make_chip(text, [this, place]
			{ _state.open(&_host, df::visit_place_search(_state.search(), place), {}); },
			                      [action](const view_hover_element& hover)
			{ hover.elements->add(std::make_unique<action_element>(action)); }, false);
			row->add(std::move(chip));
		}
	}

	if (row->is_empty()) return {};

	auto header = make_row_header(tt.places_title.sv(), total_count, [this]
	{
		_breakdown_expanded = true;
		_state.invalidate_view(view_invalid::group_layout_complete);
	});
	row->add(std::move(header));
	_breakdown_row = row->id();
	row->collapsed(false);
	return row;
}

namespace
{
	// docs/collections.md#6-the-collections-edge: while the collection is read - its first walk, or the metadata the
	// read has not reached - a search of it may not say there is none, nor count it.
	bool is_reading_collection(const index_state& index)
	{
		return !index.is_init_complete() || index.indexing.load() > 0;
	}

	// docs/design.md#navigation-and-search: the profile is reading its collection for the first time - it has folders
	// to read, indexing is on, and no read of them has run to the end - from its start until its last item is read.
	bool is_first_read(const index_state& index)
	{
		return !setting.collection_read && !command_line.no_indexing && index.has_index_roots() &&
		       !index.is_fully_loaded();
	}

	std::string with_count(const std::string_view label, const std::optional<uint64_t> count)
	{
		return count ? std::format("{} ({})", label, platform::format_number(core::to_string(*count)))
		             : std::string(label);
	}

	// Issue #107: two words that must both match, joined by or instead. Only a search of the collection, which the
	// index counts without walking a folder.
	std::optional<df::search_t> either_search(const df::search_t& search)
	{
		const auto& terms = search.terms();
		if (search.has_selector() || search.has_related() || terms.size() != 2) return std::nullopt;

		for (const auto& t : terms)
		{
			const auto& m = t.modifiers;
			if (!m.positive || m.logical_op == df::search_term_modifier_bool::m_or || m.begin_group != 0 ||
			    m.end_group != 0)
				return std::nullopt;
		}

		auto second = terms[1];
		second.modifiers.logical_op = df::search_term_modifier_bool::m_or;
		return df::search_t().with(terms[0]).with(second);
	}

	// Issue #154: one folder searched without its subfolders, and the same search with them.
	std::optional<df::search_t> subfolders_search(const df::search_t& search)
	{
		const auto& selectors = search.selectors();
		if (!search.has_terms() || search.has_related() || selectors.size() != 1 || selectors.front().is_recursive())
			return std::nullopt;

		auto result = search;
		result.set_recursive(true);
		return result;
	}

	// A plain word that names an occasion, and the search for what the word finds or the occasion does: nothing the
	// word finds is lost.
	struct occasion_offer
	{
		std::string name;
		df::search_t search;
	};

	// The language is the interface's, read on the UI thread and handed to a worker.
	std::optional<occasion_offer> find_occasion_offer(const df::search_t& search, const std::string_view language)
	{
		if (search.has_related()) return std::nullopt;

		const auto& terms = search.terms();

		for (size_t i = 0; i < terms.size(); ++i)
		{
			const auto& word = terms[i];
			if (word.type != df::search_term_type::text || !word.modifiers.positive) continue;

			const auto occasion = df::occasion_search_for_word(word.text, language);
			if (!occasion || occasion->terms().empty()) continue;

			// Asked for already, in whatever words.
			const auto& added = occasion->terms();
			const auto asked = std::ranges::all_of(added, [&terms](const df::search_term& a)
			{
				return std::ranges::any_of(terms, [&a](const df::search_term& t)
				{ return t.type == a.type && t.date_val == a.date_val && t.modifiers.positive; });
			});
			if (asked) continue;

			df::search_t result;
			for (const auto& s : search.selectors()) result.add_selector(s);

			// The word alone needs no brackets: `christmas or original:christmas`.
			const auto alone = terms.size() == 1;

			for (size_t j = 0; j < terms.size(); ++j)
			{
				if (j != i)
				{
					result.with(terms[j]);
					continue;
				}

				auto widened = word;
				const auto closes = widened.modifiers.end_group;
				widened.modifiers.end_group = 0;
				if (!alone) widened.modifiers.begin_group += 1;
				result.with(widened);

				for (size_t k = 0; k < added.size(); ++k)
				{
					auto term = added[k];
					if (k == 0)
					{
						term.modifiers.logical_op = df::search_term_modifier_bool::m_or;
						if (added.size() > 1) term.modifiers.begin_group += 1;
					}
					if (k + 1 == added.size())
					{
						term.modifiers.end_group += (added.size() > 1 ? 1 : 0) + (alone ? 0 : 1) + closes;
					}
					result.with(term);
				}
			}

			const auto& first = added.front();
			const auto named = first.type == df::search_term_type::date &&
			                           first.date_val.occasion != df::occasion_type::none
			                       ? df::occasion_display_name(first.date_val.occasion, language)
			                       : std::string_view{};
			return occasion_offer{std::string(named.empty() ? std::string_view(word.text) : named), std::move(result)};
		}

		return std::nullopt;
	}
}

bool search_notice_needs_facts(const df::search_t& search, const bool listed_nothing)
{
	return (listed_nothing && (either_search(search) || subfolders_search(search))) ||
	       find_occasion_offer(search, setting.language).has_value();
}

search_notice_facts find_search_notice_facts(index_state& index, const df::search_t& search, const bool listed_nothing,
                                             const bool reading, const std::string_view language,
                                             const core::cancel_token& token)
{
	search_notice_facts result;
	search_counter counter(index);

	const auto count = [&counter, &token](const df::search_t& s) -> std::optional<uint64_t>
	{
		const auto summary = counter.count(s, token);
		if (token.is_cancelled()) return std::nullopt;
		return summary.total_items().count;
	};

	if (listed_nothing && !reading)
	{
		if (const auto either = either_search(search))
		{
			const auto& terms = search.terms();
			result.term_counts[0] = count(df::search_t().with(terms[0]));
			result.term_counts[1] = count(df::search_t().with(terms[1]));
			result.either_count = count(*either);
		}
	}

	if (listed_nothing)
	{
		if (const auto with_subfolders = subfolders_search(search))
		{
			// What the search itself read of the folder: one it left no node for is not read again to draw a line.
			const auto folder = search.selectors().front().folder();

			if (index.knows_folder(folder))
			{
				if (const auto node = index.validate_folder(folder, false, core::utc_now()).folder)
				{
					result.folder_known = true;
					result.folder_has_files = std::ranges::any_of(node->files, [](const df::index_file_item& f)
					{ return !(f.flags && df::index_item_flags::is_sidecar); });
					const auto subfolders = node->folders_snapshot();
					result.folder_has_subfolders = std::ranges::any_of(*subfolders,
					                                                   [](const df::index_folder_item_ptr& f)
					{ return !f->is_excluded; });
				}
			}

			// Counted from what the index holds of the collection's folders. A folder outside it would have to be
			// walked, so its count is left out.
			if (result.folder_has_subfolders && !reading && index.is_collection_search(*with_subfolders))
			{
				const auto summary = index.count_matches(*with_subfolders, token);
				if (!token.is_cancelled()) result.subfolders_count = summary.total_items().count;
			}
		}
	}

	if (!reading && !search.has_selector())
	{
		if (const auto offer = find_occasion_offer(search, language))
		{
			result.listed_count = count(search);
			result.occasion_count = count(offer->search);
		}
	}

	return result;
}

std::optional<search_notice> make_search_notice(const df::search_t& search, const bool listed_nothing,
                                                const search_notice_facts* const facts)
{
	// Issue #178: a scope the search did not know, said while the search still reads as it was typed.
	const auto& typed = search.raw_text();

	for (const auto& unknown : search.unknown_scopes())
	{
		if (typed.empty() || core::ifind(typed, unknown.scope + ':') == std::string_view::npos) continue;
		return search_notice{str_format(tt.search_notice_unknown_scope_fmt.sv(), unknown.scope, unknown.term)};
	}

	if (!facts) return std::nullopt;

	if (listed_nothing)
	{
		if (const auto either = either_search(search);
		    either && facts->term_counts[0] && facts->term_counts[1] && facts->either_count.value_or(0) > 0)
		{
			const auto& terms = search.terms();
			return search_notice{str_format(tt.search_notice_both_fmt.sv(),
			                                with_count(df::format_term(terms[0]), facts->term_counts[0]),
			                                with_count(df::format_term(terms[1]), facts->term_counts[1])),
			                     with_count(tt.search_notice_show_either.sv(), facts->either_count), *either};
		}

		// A count of none says the subfolders hold nothing either, and the line would offer nothing.
		if (const auto with_subfolders = subfolders_search(search); with_subfolders && facts->folder_known &&
		                                                            facts->folder_has_subfolders &&
		                                                            facts->subfolders_count.value_or(1) > 0)
		{
			const auto& fmt = facts->folder_has_files ? tt.search_notice_not_subfolders_fmt
			                                          : tt.search_notice_only_folders_fmt;
			return search_notice{str_format(fmt.sv(), search.selectors().front().folder().text().sv()),
			                     with_count(tt.search_notice_include_subfolders.sv(), facts->subfolders_count),
			                     *with_subfolders};
		}
	}

	// Offered when the occasion would add to what the word lists, or when that could not be counted.
	if (const auto offer = find_occasion_offer(search, setting.language);
	    offer && (!facts->occasion_count || *facts->occasion_count > facts->listed_count.value_or(0)))
	{
		return search_notice{{},
		                     with_count(str_format(tt.search_notice_also_occasion_fmt.sv(), offer->name),
		                                facts->occasion_count),
		                     offer->search};
	}

	return std::nullopt;
}

// Only the latest question's pass is worth finishing: asking another stops the one before.
static std::atomic_int search_notice_version;

void items_view::ask_search_notice(const notice_question& question)
{
	const core::cancel_token token(search_notice_version);
	if (!search_notice_needs_facts(question.search, question.listed_nothing)) return;

	auto answered = _scope.guard([this, request = _notice_request](const search_notice_facts& facts)
	{
		// The answer to a question since replaced says nothing of the one standing now.
		if (request != _notice_request) return;
		_notice_facts = facts;
		_state.invalidate_view(view_invalid::group_layout_complete);
	});

	_state.queue_async(async_queue::query,
	                   [&index = _state.item_index, &async = _state._async, answered = std::move(answered), question,
	                    language = setting.language, token]
	{
		if (token.is_cancelled()) return;
		const auto facts = find_search_notice_facts(index, question.search, question.listed_nothing, question.reading,
		                                            language, token);
		if (token.is_cancelled()) return;

		async.queue_ui([answered, facts]() mutable { answered(facts); });
	});
}

// Above the results: what the line says, then its way out.
view_element_ptr items_view::build_notice_row(const search_notice& notice) const
{
	auto row = std::make_unique<view_elements>(flex_item::stretch);
	row->flex_container.justify = flex_justify::center;
	row->flex_container.align_items = flex_align::center;
	row->flex_container.gap = {8, 4};
	row->flex_container.padding = {8, 4};

	if (!notice.text.empty())
	{
		auto text = std::make_unique<text_element>(notice.text, render::font_face::dialog,
		                                           render::text_style::multiline_center, flex_item::center);
		text->padding = {6, 4};
		row->add(std::move(text));
	}

	if (!notice.action.empty())
	{
		std::function<void()> open = [this, search = notice.action_search]
		{
			_state.open(&_host, search, {});
		};
		auto button = std::make_unique<link_element>(notice.action, std::move(open), render::font_face::dialog,
		                                             render::text_style::single_line_center, flex_item::center, true);
		button->padding = {8, 6};
		row->add(std::move(button));
	}

	return row;
}

// Brings the first read's line up to date: the items read so far, as the sidebar's progress counts them, none while
// the read is still finding them. Answers whether it changed.
bool items_view::update_reading_line()
{
	if (!_reading_line) return false;

	const auto progress = _state.item_index.indexing_progress();
	auto text = format_plural_text(tt.reading_collection_fmt,
	                               std::max(0, progress.index_item_count - progress.index_item_remaining));
	if (text == _reading_line->text()) return false;

	_reading_line->text(text);
	return true;
}

// docs/design.md#navigation-and-search: the first read's line comes with the read and goes when it ends, counting as
// it goes. Nothing else rebuilds the listing while the collection's folders are walked, so the frame's tick asks, at
// most once a second, while Items is shown.
void items_view::follow_first_read(const double time_now)
{
	if (time_now < _next_first_read_check || _state.view_mode() != view_type::items) return;
	_next_first_read_check = time_now + 1.0;

	if (is_first_read(_state.item_index) != (_reading_line != nullptr))
	{
		_state.invalidate_view(view_invalid::group_layout_complete);
	}
	else if (update_reading_line())
	{
		_state.invalidate_view(view_invalid::view_layout);
	}
}

void items_view::items_changed(const bool path_changed)
{
	// Anchored to nothing, the listing keeps its place in proportion, which a sort within a group leaves as it was.
	const auto hold_scroll = _state.take_items_scroll_hold();

	if (!path_changed)
	{
		const auto focus = _state.focus_item();
		const auto anchor = hold_scroll                  ? df::item_element_ptr{}
		                    : focus && is_visible(focus) ? focus
		                                                 : _layout_center_item;
		_pending_items_anchor = _items_scroller.capture_anchor(anchor.get());
	}
	else
	{
		_pending_items_anchor = {};
	}

	if (path_changed)
	{
		_items_scroller.reset();
		_media_scroller.reset();
	}

	std::vector<listing_part> listing;
	auto groups = _state.groups();
	listing.reserve(groups.size() * 2 + 8);
	_host.reset_controller();
	const auto push_owned = [&listing](view_element_ptr e)
	{
		if (e) listing.push_back({std::move(e)});
	};

	const auto has_items = _state.has_display_items();
	const auto total_count = _state.search_items().size();
	const auto shown_count = _state.display_items().size();
	const auto& query = _state.search();

	// docs/design.md#navigation-and-search: a profile that has read its collection's folders to the end is not told
	// again that its collection is being read for the first time.
	if (!setting.collection_read && _state.item_index.is_fully_loaded() && _state.item_index.has_index_roots())
	{
		setting.collection_read = true;
	}

	const auto first_read = is_first_read(_state.item_index);
	const auto reading = first_read || is_reading_collection(_state.item_index);

	if (first_read)
	{
		if (!_reading_line)
		{
			_reading_line = std::make_unique<text_element>(std::string_view{}, render::font_face::dialog,
			                                               render::text_style::multiline_center, flex_item::stretch);
			_reading_line->padding = {8, 6};
		}

		update_reading_line();
		listing.push_back({.reading_line = true});
	}
	else
	{
		_reading_line.reset();
	}

	// The line that says how the search was answered goes here, above any other row, once it is known below.
	const auto notice_at = listing.size();

	if (auto related_row = build_related_header_row())
	{
		push_owned(std::move(related_row));
	}

	// docs/locations.md#the-places-row: the breakdown strip sits above the timeline, so the rows read from
	// "where within this" down to "when within this".
	if (auto breakdown_row = build_location_breakdown_row())
	{
		push_owned(std::move(breakdown_row));
	}

	for (const auto& g : groups)
	{
		build_group_title(_state, &_host, g);
		listing.push_back({.group = g, .title = true});
		listing.push_back({.group = g});
	}

	// The footer is one flex column: the status lines stack and centre, and every action sits in a
	// single wrapping row below them. Gaps do the spacing, so no growing spacer can push the lines
	// apart when the window is taller than the results.
	constexpr auto footer_message_width = 420; // logical units; keeps a message to a readable measure
	std::vector<view_element_ptr> status_elements;
	std::vector<view_element_ptr> action_elements;

	const auto is_searching = _state.item_index.searching > 0;
	const auto has_filtered_out = !is_searching && total_count > shown_count;

	const auto add_status = [&status_elements](const std::string_view text, const render::font_face font)
	{
		auto element = std::make_unique<text_element>(text, font, render::text_style::multiline_center,
		                                              flex_item::center);
		element->flex.max_size.cx = footer_message_width;
		element->padding = {8, 2};
		status_elements.emplace_back(std::move(element));
	};

	const auto add_action = [&action_elements]<typename action_t>(const std::string_view text, action_t action)
	{
		auto link = std::make_unique<link_element>(text, std::move(action), render::font_face::dialog,
		                                           render::text_style::single_line_center, flex_item::center, true);
		link->flex.max_size.cx = footer_message_width;
		link->padding = {8, 6};
		action_elements.emplace_back(std::move(link));
	};

	// docs/design.md#navigation-and-search: the line that says how the search was answered, from what a background
	// pass finds out. It is asked again only when the question changes, and not while the search still runs.
	std::optional<search_notice> notice;

	if (!is_searching)
	{
		const notice_question question{query, total_count == 0, reading};

		if (_notice_asked != question)
		{
			_notice_asked = question;
			_notice_facts.reset();
			++_notice_request;
			ask_search_notice(question);
		}

		notice = make_search_notice(query, question.listed_nothing, _notice_facts ? &*_notice_facts : nullptr);
	}

	if (notice && has_items)
	{
		listing.insert(listing.begin() + static_cast<std::ptrdiff_t>(notice_at),
		               listing_part{build_notice_row(*notice)});
	}

	if (is_searching)
	{
		add_status(tt.searching_text, render::font_face::title);
	}
	else if (!has_items && (query.has_selector() || query.has_terms()))
	{
		// Give feedback when a committed search / path resolves to no items, instead of silently
		// showing an empty view. A folder browse just shows "Empty Folder"; an actual search shows
		// "Nothing found" plus guidance on widening the index. A folder emptied by the type filters
		// is not empty, so it says "Nothing found" and leaves the recovery to the filter action.
		const auto browsing_folder = query.is_folder();
		// docs/collections.md#6-the-collections-edge: a search of the collection while it is read says so rather than
		// that there is none. A folder a search names is read whether or not the collection is.
		const auto still_reading = reading && !query.has_selector() && !has_filtered_out;
		// docs/collections.md#74-what-redundancy-reporting-will-not-do: nor does a search of its copies while they are
		// still being worked out - and the pass that ends that work asks it to look again.
		if (!still_reading && !has_filtered_out && query.is_duplicates()) _state.item_index.duplicates_listed_empty();
		const auto finding_copies = !still_reading && !has_filtered_out && query.is_duplicates() &&
		                            _state.item_index.has_index_roots() && _state.item_index.finding_duplicates();
		// A search of a collection folder's copies needs no folders adding to the collection.
		const auto copies_of_member = std::ranges::any_of(query.terms(), [this](const df::search_term& term)
		{
			return term.type == df::search_term_type::duplicate && !term.text.empty() &&
			       _state.item_index.is_in_collection(core::folder_path(term.text));
		});

		if (still_reading)
		{
			// The line above says it while the collection is read the first time.
			if (!first_read) add_status(tt.indexing_message, render::font_face::dialog);
		}
		else if (finding_copies)
		{
			add_status(tt.searching_text, render::font_face::title);
			add_status(tt.finding_copies, render::font_face::dialog);
		}
		else
		{
			add_status(browsing_folder && !has_filtered_out ? tt.empty_folder : tt.nothing_found1,
			           render::font_face::title);
		}

		if (!browsing_folder && !has_filtered_out && !still_reading && !finding_copies)
		{
			// docs/design.md#system-states-and-consistency: a location query that finds nothing must explain itself
			// and offer the next action. That moment is where trust in the search is won or lost.
			if (const auto* const place_term = _state.search().single_place_term())
			{
				const auto typed = place_term->text;
				const auto km = place_term->float_val;

				add_status(km > 0.0 ? str_format(tt.nothing_within_fmt.sv(), format_distance_km(km), typed)
				                    : str_format(tt.nothing_at_place_fmt.sv(), typed),
				           render::font_face::dialog);

				if (km > 0.0)
				{
					if (const auto wider = location_distance_at_detent(location_nearest_distance_detent(km) + 1);
					    wider > km)
					{
						add_action(str_format(tt.widen_to_fmt.sv(), format_distance_km(wider)),
						           std::function<void()>([this, wider]
						{
							auto search = _state.search();
							search.set_place_distance(wider);
							_state.open(&_host, search, {});
						}));
					}
				}

				// A qualified name that resolved to the wrong namesake -- offer all of them.
				if (const auto comma = typed.find(','); comma != std::string::npos)
				{
					auto bare = typed.substr(0, comma);
					while (!bare.empty() && bare.back() == ' ') bare.pop_back();

					add_action(str_format(tt.search_all_named_fmt.sv(), bare), std::function<void()>([this, bare]
					{
						auto search = _state.search();
						search.set_place_name(bare);
						_state.open(&_host, search, {});
					}));
				}

				// So a user never mistakes "not placed" for "not present".
				add_action(tt.show_without_location.sv(), std::function<void()>([this]
				{
					auto search = _state.search();
					search.clear_terms();
					search.without(df::search_term_type::has_location);
					_state.open(&_host, search, {});
				}));
			}
		}

		if (notice)
		{
			if (!notice->text.empty()) add_status(notice->text, render::font_face::dialog);
			if (!notice->action.empty())
			{
				add_action(notice->action, std::function<void()>([this, search = notice->action_search]
				{ _state.open(&_host, search, {}); }));
			}
		}

		// State the collection's edge, then offer the one move that widens it. A folder a search names is read wherever it
		// is, so only a search of the collection meets the edge - and not one of a collection folder's copies.
		if (!browsing_folder && !has_filtered_out && !still_reading && !finding_copies && !copies_of_member &&
		    !query.has_selector())
		{
			add_status(tt.nothing_found2, render::font_face::dialog);
			add_action(tt.nothing_found_add_folders.sv(),
			           std::function<void()>([this] { _state.invoke(commands::options); }));
		}
	}

	if (has_filtered_out)
	{
		add_action(str_format(tt.some_items_filtered_fmt.sv(), total_count - shown_count),
		           std::function<void()>([this] { _state.clear_filters(); }));
	}

	const auto shown_order = _state.effective_group_order();

	// A year is a date, so its groups follow the date direction as the date groups do.
	if (has_items && (is_date_group_order(shown_order) || shown_order == group_by::year))
	{
		add_action(setting.sort_dates_descending ? tt.command_sort_dates_ascending.sv()
		                                         : tt.command_sort_dates_descending.sv(),
		           _state.find_command(setting.sort_dates_descending ? commands::sort_dates_ascending
		                                                             : commands::sort_dates_descending));
	}

	// The sort by name or size chosen offers its other direction here, as the dates do, and size groups the size
	// direction they follow; a related search and a shuffle keep their own order.
	const auto sorts_by_choice = has_items && shown_order != group_by::related && shown_order != group_by::shuffle;

	if (sorts_by_choice && _state.sort_order() == sort_by::name)
	{
		add_action(setting.sort_names_descending ? tt.command_sort_names_ascending.sv()
		                                         : tt.command_sort_names_descending.sv(),
		           _state.find_command(setting.sort_names_descending ? commands::sort_names_ascending
		                                                             : commands::sort_names_descending));
	}

	if (sorts_by_choice && (_state.sort_order() == sort_by::size || shown_order == group_by::size))
	{
		add_action(setting.sort_sizes_ascending ? tt.command_sort_sizes_descending.sv()
		                                        : tt.command_sort_sizes_ascending.sv(),
		           _state.find_command(setting.sort_sizes_ascending ? commands::sort_sizes_descending
		                                                            : commands::sort_sizes_ascending));
	}

	// docs/design.md#application-structure: a collection folder some of whose items have copies in other folders says
	// how many, and opens those copy sets whole. Left out while the collection is read, when the sets are not all
	// known, rather than counted short.
	if (has_items && !is_searching && !reading && query.is_folder() && query.is_showing_folder() &&
	    !query.has_related() && !query.selectors().front().has_wildcard() && _state.search_is_in_collection())
	{
		if (const auto copies = df::count_copies_elsewhere(_state.search_items()); copies.here > 0)
		{
			const auto copies_search = df::copies_elsewhere_search(query.selectors().front().folder());
			auto row = std::make_unique<view_elements>(flex_item::center);
			row->flex_container.justify = flex_justify::center;
			row->flex_container.align_items = flex_align::center;
			row->flex_container.gap = {8, 8};
			row->add(std::make_unique<text_element>(format_plural_text(tt.copies_elsewhere_fmt, copies.here),
			                                        render::font_face::dialog, render::text_style::single_line_center,
			                                        flex_item::center));

			// The search takes in the folder's subfolders and the copies it holds of its own items too, so it can list more
			// than the line counts: the link names no number.
			auto show = std::make_unique<link_element>(tt.show_all_copies.sv(),
			                                           std::function<void()>([this, copies_search]
			{ _state.open(&_host, copies_search, {}); }),
			                                           std::function<void(view_hover_element&)>(
														   [copies_search](const view_hover_element& hover)
			{ hover.elements->add(std::make_unique<text_element>(copies_search.text())); }),
			                                           render::font_face::dialog,
			                                           render::text_style::single_line_center, flex_item::center);
			show->full_background(true);
			show->padding = {8, 6};
			row->add(std::move(show));
			status_elements.emplace_back(std::move(row));
		}
	}

	if (!status_elements.empty() || !action_elements.empty())
	{
		if (has_items)
		{
			auto divider = std::make_unique<divider_element>();
			divider->margin = {0, 8};
			push_owned(std::move(divider));
		}

		auto footer = std::make_unique<view_elements>(flex_item::stretch);
		footer->flex_container.direction = flex_direction::column;
		footer->flex_container.wrap = flex_wrap::no_wrap;
		footer->flex_container.align_items = flex_align::center;
		footer->flex_container.gap = {0, 8};
		footer->flex_container.padding = {8, has_items ? 8 : 32};
		footer->add(std::move(status_elements));

		if (!action_elements.empty())
		{
			auto actions = std::make_unique<view_elements>(flex_item::stretch);
			actions->flex_container.justify = flex_justify::center;
			actions->flex_container.gap = {8, 8};
			actions->add(std::move(action_elements));
			footer->add(std::move(actions));
		}

		push_owned(std::move(footer));
	}

	push_owned(std::make_unique<padding_element>(32));

	_listing = std::move(listing);
	_listed_groups = std::move(groups);

	_state.invalidate_view(view_invalid::view_layout);
}

view_element* items_view::listed(const listing_part& part) const
{
	if (part.made) return part.made.get();
	if (part.reading_line) return _reading_line.get();
	if (part.title) return part.group->_title.get();
	return part.group.get();
}

std::vector<view_element*> items_view::item_elements() const
{
	std::vector<view_element*> result;
	result.reserve(_listing.size());
	for (const auto& part : _listing)
		if (auto* const e = listed(part)) result.push_back(e);
	return result;
}

void items_view::draw_splitter(render::draw_context& dc, const recti bounds, const bool active,
                               const bool tracking) const
{
	draw_splitter_handle(dc, bounds, _sidebar_splitter_width, active, tracking);
}

class media_splitter_controller final : public view_controller
{
public:
	items_view& _view;
	int _start = 0;
	pointi _start_loc;
	bool _tracking = false;

	media_splitter_controller(ui::element_host& host, items_view& view, const recti bounds) :
		view_controller(host, bounds), _view(view)
	{
		_view._splitter_active++;
	}

private:
	bool cancel() noexcept
	{
		if (!_tracking) return false;
		_tracking = false;
		_view.splitter_pos(_start, false);
		return true;
	}

	void released() noexcept override
	{
		cancel();
		_view._splitter_active--;
	}

public:
	void draw(render::draw_context& rc) override
	{
		_view.draw_splitter(rc, _view.calc_spliter_bounds(), true, _tracking);
	}

	platform::cursor cursor() const override { return platform::cursor::left_right; }

	void update_pos(const pointi loc) const { _view.splitter_pos(loc.x, _tracking); }

	bool on_event(const ui::controller_event& event) override
	{
		return ui::dispatch(event,
		                    [this](const ui::pointer_down_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_tracking = true;
			_start = _view.splitter_pos();
			_start_loc = e.loc;
			update_pos(e.loc);
		},
		                    [this](const ui::pointer_move_event& e)
		{
			if (_tracking)
			{
				update_pos(e.loc);
			}
		}, [this](const ui::pointer_up_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			if (_tracking)
			{
				_tracking = false;
				update_pos(e.loc);
			}
		}, [this](const ui::escape_event&) -> bool { return cancel(); });
	}
};

// docs/design.md#selection-and-viewing: Escape peels one layer. With a rectangle on the picture it clears it, and
// with text selected in the panel's document or its other texts it clears that; without either it falls through to
// the unwind ladder view_state::escape owns, so there is one order rather than two.
bool items_view::escape()
{
	if (auto* const photo = dynamic_cast<photo_control*>(media_element()); photo && photo->has_region())
	{
		photo->clear_region();
		return true;
	}

	if (_display && _display->_document && _display->_document->focused && _display->_document->has_selection())
	{
		_display->_document->clear_selection();
		_host.invalidate(ui::host_invalid::redraw);
		return true;
	}

	if (_display && _display->_texts && _display->_texts->focused && _display->_texts->clear())
	{
		_host.invalidate(ui::host_invalid::redraw);
		return true;
	}

	return false;
}

// The view sees a press before any controller does, so a press on the document or a text clears its focus here
// and its own controller takes it back.
void items_view::mouse_down(const pointi /*loc*/)
{
	release_document();
}

void items_view::update_regions()
{
	// Single geometry pass. Regions are laid out back to front: the item grid is the background of
	// the view and every piece of chrome that overlaps it is carved out first, so hit testing can
	// simply walk them in priority order.
	_regions = {};
	_regions.sidebar_splitter = sidebar_splitter_bounds();
	_regions.sidebar = sidebar_bounds();

	const auto zoomed = _display && _display->is_zoom_mode();
	const auto comparing = _display && _display->comparing();
	const auto left = content_left();

	if (zoomed || comparing)
	{
		// The media element owns the whole client while zoomed or comparing. The item grid, the
		// splitter and both scroll bars are not drawn, so they must not be hit tested either.
		_regions.media = recti(_client_extent);
		return;
	}

	const auto padding = _scroll_width / 3;
	const auto control_padding = _scroll_width / 2;
	const auto x_max = _client_extent.cx - _scroll_width * 3;
	const auto split_x = splitter_pos();
	constexpr auto top = 0;
	// The item list and the media pane run to the bottom of the client: the list's controls are in
	// the frame's status bar below the view, so no height is reserved here.
	const auto bottom = std::max(top, _client_extent.cy);

	_regions.media = {left, top, std::max(left, split_x - padding), bottom};
	_regions.items = {std::min(x_max, split_x + padding), top, _client_extent.cx, bottom};
	_regions.splitter = {split_x - control_padding, top, split_x + control_padding,
	                     _media_scroller.can_scroll() ? bottom / 2 : bottom};

	if (_items_scroller.can_scroll()) _regions.items_scroll = _items_scroller.scroll_bounds();
	if (_media_scroller.can_scroll()) _regions.media_scroll = _media_scroller.scroll_bounds();
}

view_controller_ptr items_view::media_controller_from_location(ui::element_host& host, const pointi loc,
                                                               hit_test_context& ctx)
{
	const auto media_offset = -_media_scroller.scroll_offset();

	if (_display && (_display->is_zoom_mode() || _display->comparing()))
	{
		// Only the primary media element was laid out in this mode; the rest of the stack holds
		// bounds from the previous layout and must not answer hit tests.
		auto* const media = media_element();
		return media ? media->controller_from_location(host, loc, media_offset, ctx) : nullptr;
	}

	for (const auto& e : _media_elements)
	{
		if (auto controller = e->controller_from_location(host, loc, media_offset, ctx))
		{
			return controller;
		}
	}

	return nullptr;
}

view_controller_ptr items_view::items_controller_from_location(ui::element_host& host, const pointi loc,
                                                               hit_test_context& ctx)
{
	const auto items_offset = -_items_scroller.scroll_offset();

	for (const auto& part : _listing)
	{
		auto* const e = listed(part);
		if (auto controller = e ? e->controller_from_location(host, loc, items_offset, ctx) : nullptr)
		{
			return controller;
		}
	}

	const auto i = _state.item_from_location(_items_scroller.device_to_logical(loc));

	// The pin badge wins over selection: it is the only way to release the held item from the grid.
	if (i && _state._pin_item == i)
	{
		if (const auto badge = i->pin_badge_bounds().offset(items_offset); ctx.occluded(badge))
		{
			return std::make_unique<unpin_badge_controller>(host, _state, badge);
		}
	}

	if (i && i->is_selected() && _state.can_process_selection(&host, df::process_items_type::local_file_or_folder))
	{
		return std::make_unique<item_drag_controller>(host, *this, _state, _items_scroller, i, loc);
	}

	return std::make_unique<item_select_controller>(host, *this, _state, _items_scroller, i, loc);
}

// One ordered walk over the regions calculated by update_regions(). Chrome, scroll bars and
// splitters are all tested before the item grid. Hit testing, wheel routing and the context menu all
// consume this rather than each writing the order out again: they had drifted, and the wheel's copy
// had lost the splitters and both scroll bars entirely.
items_view::view_region items_view::region_at(const pointi loc) const
{
	if (region_hit(_regions.sidebar_splitter, loc)) return view_region::sidebar_splitter;
	if (region_hit(_regions.sidebar, loc)) return view_region::sidebar;
	if (region_hit(_regions.splitter, loc)) return view_region::splitter;
	if (region_hit(_regions.items_scroll, loc)) return view_region::items_scroll;
	if (region_hit(_regions.media_scroll, loc)) return view_region::media_scroll;
	if (region_hit(_regions.media, loc)) return view_region::media;
	if (region_hit(_regions.items, loc)) return view_region::items;
	return view_region::none;
}

recti items_view::region_bounds(const view_region region) const
{
	switch (region)
	{
	case view_region::sidebar_splitter: return _regions.sidebar_splitter;
	case view_region::sidebar: return _regions.sidebar;
	case view_region::splitter: return _regions.splitter;
	case view_region::items_scroll: return _regions.items_scroll;
	case view_region::media_scroll: return _regions.media_scroll;
	case view_region::media: return _regions.media;
	case view_region::items: return _regions.items;
	case view_region::none: break;
	}

	return {};
}

view_controller_ptr items_view::controller_from_location(ui::element_host& host, const pointi loc,
                                                         hit_test_context& ctx)
{
	const auto region = region_at(loc);

	// Each controller is confined to the region that produced it: view_host caches the active
	// controller and only re-tests once the pointer leaves it, so a controller that overhangs its
	// region - a hovered item's expanded caption does - would make the neighbouring region unclickable.
	ctx.confine(region_bounds(region));

	switch (region)
	{
	case view_region::sidebar_splitter:
		return std::make_unique<sidebar_splitter_controller>(host, *this, _regions.sidebar_splitter);
	case view_region::sidebar: return _sidebar->controller_from_location(loc, ctx);
	case view_region::splitter: return std::make_unique<media_splitter_controller>(host, *this, _regions.splitter);
	case view_region::items_scroll:
		return std::make_unique<scroll_controller>(host, _items_scroller, _regions.items_scroll);
	case view_region::media_scroll:
		return std::make_unique<scroll_controller>(host, _media_scroller, _regions.media_scroll);
	case view_region::media: return media_controller_from_location(host, loc, ctx);
	case view_region::items: return items_controller_from_location(host, loc, ctx);
	case view_region::none: break;
	}

	return nullptr;
}

// What the view draws, where the gestures over it act: the sidebar's rows, the listing's and the media pane's.
void items_view::visit_elements(core::function_ref<void(view_element&, pointi)> visit)
{
	if (sidebar_visible()) _sidebar->visit_elements(visit);

	const auto items_offset = -_items_scroller.scroll_offset();
	for (const auto& part : _listing)
		if (auto* const e = listed(part)) visit(*e, items_offset);

	const auto media_offset = -_media_scroller.scroll_offset();
	if (_display && (_display->is_zoom_mode() || _display->comparing()))
	{
		if (auto* const media = media_element()) visit(*media, media_offset);
		return;
	}

	for (const auto& e : _media_elements)
		if (e) visit(*e, media_offset);
}

// The listing's menu. Anything with a submenu of its own appears once, at the top level.
static const view_menu s_listing_menu = {
	.row = {commands::edit_cut, commands::edit_copy, commands::edit_paste, commands::tool_rename,
            commands::tool_delete},
	.list =
		{
			commands::menu_navigate,
			commands::menu_open,
			commands::menu_tools,
			commands::menu_rate_or_label,
			commands::menu_select,
			commands::menu_group,
			commands::menu_display_options,
			commands::none,
			commands::tool_copy_to_folder,
			commands::tool_move_to_folder,
			commands::edit_copy_item_path,
			commands::none,
			commands::refresh,
			commands::tool_new_folder,
		},
};

// The listing's menu away from every item - between them, on a group's title, on its scroll bar - is about the
// listing itself: what can go into its folder, where to go, what to select, and how it shows. A selection that may
// be scrolled out of sight is not what the pointer is on.
static const view_menu s_listing_space_menu = {
	.row = {commands::edit_paste, commands::tool_new_folder},
	.list =
		{
			commands::menu_navigate,
			commands::menu_select,
			commands::menu_group,
			commands::menu_display_options,
			commands::none,
			commands::refresh,
		},
};

// The sidebar's menu: a row's own commands come first, then what the sidebar shows and whether it shows, with the
// commands of the window the frame offers elsewhere.
static const view_menu s_sidebar_menu = {
	.list =
		{
			commands::refresh,
			commands::tool_eject,
			commands::none,
			commands::options_sidebar,
			commands::options,
			commands::favorite_tags,
			commands::none,
			commands::view_show_sidebar,
			commands::view_favorite_tags,
			commands::none,
			commands::large_font,
		},
};

// docs/selection-controls.md#text-to-read: what the element under a right-click offers above the pane's menu - a
// title's own, or on text to read, the link under the pointer opened or its address copied and the whole text selected
// for Copy.
static std::vector<ui::command_ptr> context_commands_at(view_state& s, view_element& e, const pointi loc,
                                                        const pointi offset)
{
	if (!e.is_visible() || !e.bounds.offset(offset).contains(loc)) return {};
	if (const auto* const source = dynamic_cast<const context_commands_source*>(&e))
		return source->context_commands(loc, offset);

	if (e.element_content() == ui::content_kind::selectable_text)
	{
		const auto& text = static_cast<const ui::selectable_text&>(e);
		std::vector<ui::command_ptr> result;

		if (const auto link = text.link_at(loc, offset); link >= 0)
			result = link_commands(text.links()[static_cast<size_t>(link)].url);

		auto select_all = std::make_shared<ui::command>();
		select_all->text = tt.command_select_all;
		select_all->invoke = [&s, texts = text.texts(), name = text.name(), shown = text.text()]
		{
			texts->select(name, shown, 0, shown.size());
			s.invalidate_view(view_invalid::view_redraw);
		};
		result.emplace_back(std::move(select_all));
		return result;
	}

	std::vector<ui::command_ptr> found;
	const auto children = offset + e.children_offset();

	e.visit_children([&](view_element& c)
	{
		if (found.empty()) found = context_commands_at(s, c, loc, children);
	});

	return found;
}

// Each part of Items offers a menu about what is under the pointer: an item of the listing, or the listing itself;
// a row of the sidebar, or the sidebar; the picture in the media pane, or the details beside it.
view_menu items_view::context_menu(const pointi loc)
{
	const auto region = region_at(loc);

	// The splitter between the panes is the window's chrome, so it offers the frame's menu.
	if (region == view_region::none || region == view_region::splitter) return {};

	// A menu opened on the media pane may copy the text selected in its document; one opened anywhere
	// else is about the items, so it takes the keyboard back for them first.
	if (region != view_region::media) release_document();

	if (region == view_region::sidebar || region == view_region::sidebar_splitter)
	{
		auto menu = s_sidebar_menu;
		if (region == view_region::sidebar && _sidebar) menu.own = _sidebar->row_commands(loc);
		return menu;
	}

	// The scroll bar is drawn inside the grid's rectangle and belongs to the listing, so a press on
	// it offers the listing's menu -- the same answer the wheel gives it.
	if (region == view_region::items || region == view_region::items_scroll)
	{
		// docs/design.md#application-structure: a details list's headings offer its columns, to show or hide.
		if (region == view_region::items)
		{
			for (const auto& group : _state.groups())
			{
				if (!group->_heading_drawn.contains(loc)) continue;
				view_menu menu;
				menu.own = group->column_commands();
				return menu;
			}
		}

		const auto i = region == view_region::items ? _state.item_from_location(_items_scroller.device_to_logical(loc))
		                                            : nullptr;

		// docs/faces.md#96-a-folders-faces: a folder's menu - a folder listed, or the listing of one folder away from
		// its items - opens Faces on its faces.
		if (!i)
		{
			auto menu = s_listing_space_menu;
			if (const auto& search = _state.search(); search.is_folder() && search.selectors().size() == 1)
				menu.own = {make_review_faces_command(_state, search.selectors().front().folder())};
			return menu;
		}
		if (!i->is_selected()) _state.select(&_host, i, false, false, false);
		if (!i->is_folder()) return s_listing_menu;
		auto menu = s_listing_menu;
		menu.own = {make_review_faces_command(_state, i->folder())};
		return menu;
	}

	// A picture zoomed or compared fills the pane.
	const auto* const media = media_element();
	const auto on_media = _display && (_display->is_zoom_mode() || _display->comparing() ||
	                                   (media && media->bounds.offset(-_media_scroller.scroll_offset()).contains(loc)));

	// A menu opened on one of the panel's texts may copy what is selected in it. One opened anywhere else in the pane
	// is about what is there - the picture's Copy copies the picture - so the texts give the keyboard back first.
	if (_display && _display->_texts && (on_media || !text_at(loc)) && _display->_texts->release())
		_host.invalidate(ui::host_invalid::redraw);

	if (on_media) return media_view_menu();

	auto menu = media_details_menu();

	for (const auto& e : _media_elements)
	{
		if (e && menu.own.empty()) menu.own = context_commands_at(_state, *e, loc, -_media_scroller.scroll_offset());
	}

	return menu;
}

// A picture zoomed or compared fills the view and has the keyboard alone: the arrows pan it.
std::vector<keyboard_region> items_view::keyboard_regions()
{
	if (_display && (_display->is_zoom_mode() || _display->comparing())) return {};

	std::vector<keyboard_region> regions;

	if (sidebar_visible())
	{
		auto& sidebar = *_sidebar;
		regions.push_back({keyboard_area::sidebar, sidebar._elements, -sidebar._scroller.scroll_offset(),
		                   _regions.sidebar,
		                   [&sidebar](const recti r) { scroll_into_view(sidebar._scroller, sidebar, r); }});
	}

	regions.push_back({keyboard_area::listing, item_elements(), -_items_scroller.scroll_offset(), _regions.items,
	                   [this](const recti r) { scroll_into_view(_items_scroller, _host, r); }});
	std::vector<view_element*> media_roots;
	media_roots.reserve(_media_elements.size());
	for (const auto& e : _media_elements)
		if (e) media_roots.push_back(e.get());
	regions.push_back({keyboard_area::media, std::move(media_roots), -_media_scroller.scroll_offset(), _regions.media,
	                   [this](const recti r) { scroll_into_view(_media_scroller, _host, r); }});

	return regions;
}

// The text holding the selection while the panel's texts have the keyboard - so the keyboard's menu opens on it, as a
// right-click there does - or the document while it has it; otherwise the focused item, where it is drawn.
recti items_view::keyboard_bounds() const
{
	if (_display && _display->_texts && _display->_texts->focused)
	{
		const auto text = selected_text_bounds();
		return text.is_empty() ? _regions.media : text;
	}

	if (_display && _display->_document && _display->_document->focused) return _regions.media;

	const auto focus = _state.focus_item();
	return focus && is_visible(focus) ? focus->bounds.offset(-_items_scroller.scroll_offset()) : recti{};
}

recti items_view::selected_text_bounds() const
{
	recti found;

	for (const auto& e : _media_elements)
	{
		if (!e || !found.is_empty()) continue;

		ui::walk_tree(*e, -_media_scroller.scroll_offset(), false,
		              [&found](ui::element& c, const pointi origin, bool, bool)
		{
			if (found.is_empty() && c.element_content() == ui::content_kind::selectable_text &&
			    static_cast<const ui::selectable_text&>(c).holds_selection())
				found = c.bounds.offset(origin);
		});
	}

	return found.intersection(_regions.media);
}

bool items_view::text_at(const pointi loc) const
{
	if (!_regions.media.contains(loc)) return false;

	const auto offset = -_media_scroller.scroll_offset();
	return std::ranges::any_of(_media_elements, [loc, offset](const view_element_ptr& e)
	{ return e && static_cast<bool>(ui::selectable_text_at(*e, loc, offset)); });
}

// docs/zoom.md#the-wheel: the pointer chooses the surface and the modifier chooses which of that surface's axes
// moves. The modifier never changes meaning with position -- only what it acts on -- which is what
// the old chain could not say: a bare Ctrl test sat between two region tests, so Ctrl resized
// thumbnails everywhere except over the preview pane, where it silently did nothing.
bool items_view::mouse_wheel(const pointi loc, const platform::wheel_notch notch)
{
	const core::scope_exit refresh_controller([this] { _state.invalidate_view(view_invalid::controller); });

	switch (region_at(loc))
	{
	case view_region::sidebar:
		if (_sidebar->element_wheel(loc, notch.is_horizontal() ? -notch.delta : notch.delta)) return true;
		if (!notch.is_vertical()) return false;
		_sidebar->_scroller.offset(*_sidebar, 0, -notch.delta);
		return true;

	case view_region::media:
	case view_region::media_scroll: return media_wheel(loc, notch);

	case view_region::items:
	case view_region::items_scroll:
		// Ctrl is scale, and for a grid of thumbnails scale is the size of a thumbnail.
		if (notch.keys.primary())
		{
			if (notch.steps == 0) return true;
			setting.step_item_scale(notch.steps > 0 ? 1 : -1);
			_state.invalidate_view(view_invalid::view_layout);
			return true;
		}

		if (!notch.is_vertical()) return false;
		_items_scroller.offset(_host, 0, -notch.delta);
		return true;

	case view_region::splitter:
	case view_region::sidebar_splitter:
	case view_region::none: break;
	}

	return false;
}

// The preview pane has two states and they answer the wheel differently, because what the notch can
// usefully move is different: fitted there is a column of information to read, magnified there is a
// picture to step through and a ladder to climb.
bool items_view::media_wheel(const pointi loc, const platform::wheel_notch notch)
{
	const auto magnified = _display && (_display->is_temporary_zoom() || _display->is_zoom_mode());
	if (!magnified && !notch.keys.primary())
	{
		const auto offset = -_media_scroller.scroll_offset();
		for (const auto& element : _media_elements)
			if (element->is_visible() && element->wheel(loc, offset, notch.delta)) return true;
	}

	if (magnified)
	{
		// Horizontal is the secondary axis in every magnified state, inspect zoom included: a tilt is
		// not a magnification gesture, and its steps come from the other accumulator anyway.
		if (notch.is_horizontal())
		{
			_display->pan_zoom_by({-notch.delta / 2.0, 0.0});
			return true;
		}

		// Inspect zoom is a gesture the user is already holding, so its wheel adjusts the temporary
		// magnification whatever the modifier says; in durable zoom mode Ctrl is the ladder.
		if (_display->is_temporary_zoom() || notch.keys.primary())
		{
			return step_zoom(loc, notch.steps);
		}

		if (notch.delta == 0) return true;
		_state.select_next(&_host, notch.delta <= 0, false, notch.keys.shift);
		return true;
	}

	// docs/zoom.md#the-wheel: Ctrl over a fitted image is not an entry into zoom mode. It is consumed rather than
	// left to fall through, so the cheapest possible input cannot reach a neighbouring surface's scale.
	if (notch.keys.primary()) return true;
	if (!notch.is_vertical()) return false;

	// The pane scrolls rather than navigating while there is a column of detail to read: a wheel notch
	// here is a reading gesture over a scrollable column. With nothing to scroll it means what it
	// means everywhere else over a picture.
	if (_media_scroller.can_scroll())
	{
		_media_scroller.offset(_host, 0, -notch.delta);
		return true;
	}

	if (!_display) return false;
	if (notch.delta == 0) return true;
	_state.select_next(&_host, notch.delta <= 0, false, notch.keys.shift);
	return true;
}

// A pinch is a deliberate two-finger gesture rather than the one accidental notch zoom.md refuses to
// let into zoom mode, so it is allowed to be the scale control for whatever it is over.
bool items_view::pinch(const pointi loc, const int steps)
{
	const core::scope_exit refresh_controller([this] { _state.invalidate_view(view_invalid::controller); });

	switch (region_at(loc))
	{
	case view_region::media:
	case view_region::media_scroll:
		if (!_display || !_display->can_zoom()) return false;
		return step_zoom(loc, steps);

	case view_region::items:
	case view_region::items_scroll:
		if (steps == 0) return true;
		setting.step_item_scale(steps > 0 ? 1 : -1);
		_state.invalidate_view(view_invalid::view_layout);
		return true;

	default: break;
	}

	return false;
}

// Which pane a comparison magnifies is chosen by the pointer, and the ladder anchors within that
// pane. Both take the pointer in client coordinates, because `zoom_layout` records each viewport's
// origin in those: subtracting the media region first counted that origin twice, which was invisible
// in zoom mode -- where the region is the whole client -- and wrong for every inspect zoom in the
// preview pane, where it is not.
bool items_view::step_zoom(const pointi loc, const int steps)
{
	if (steps == 0) return true;

	const auto local = pointd(loc);
	_display->active_zoom_pane_at(local);
	const auto anchor = _display->zoom_anchor_at(local);

	for (auto step = 0; step < std::abs(steps); ++step) _display->adjust_zoom_scale(steps > 0 ? 1 : -1, anchor);

	return true;
}

// Hands the visible working set to the surface-staging workers.
static df::item_elements visible_items(const std::vector<item_and_group>& visible)
{
	df::item_elements items;
	items.reserve(visible.size());
	for (const auto& entry : visible) items.emplace_back(entry.i);
	return items;
}

static void queue_stage_thumbnails(index_state& index, const df::item_elements& items)
{
	if (items.empty()) return;
	index.queue_stage_thumbnails(items);
}

// The visible working set in the order its thumbnails are wanted, for the visible plan.
static df::item_elements prioritised_items(const std::vector<item_and_group>& visible, const recti viewport,
                                           const int scroll_direction)
{
	auto items = visible_items(visible);
	df::order_by_thumbnail_priority(items, viewport, scroll_direction);
	return items;
}

void items_view::update_visible_items_list()
{
	std::vector<item_and_group> new_visible_items;
	new_visible_items.reserve(_visible_items.size());

	const auto logical_items_bounds = calc_logical_items_bounds();

	if (logical_items_bounds.top != _visible_items_top)
	{
		_thumbnail_scroll_direction = logical_items_bounds.top > _visible_items_top ? 1 : -1;
		_visible_items_top = logical_items_bounds.top;
	}

	const auto extended_logical_items_bounds = logical_items_bounds.inflate(0, logical_items_bounds.height() / 2);
	const auto& groups = _state.groups();
	const auto first_group = std::lower_bound(groups.begin(), groups.end(), extended_logical_items_bounds.top,
	                                          [](const df::item_group_ptr& group, const int top)
	{ return group->bounds.bottom < top; });

	for (auto group_it = first_group;
	     group_it != groups.end() && (*group_it)->bounds.top <= extended_logical_items_bounds.bottom; ++group_it)
	{
		const auto& group = *group_it;
		if (group->bounds.intersects(extended_logical_items_bounds))
		{
			const auto& items = group->items();
			const auto first = std::lower_bound(items.begin(), items.end(), extended_logical_items_bounds.top,
			                                    [](const df::item_element_ptr& item, const int top)
			{ return item->bounds.bottom < top; });

			for (auto it = first; it != items.end() && (*it)->bounds.top <= extended_logical_items_bounds.bottom; ++it)
			{
				if ((*it)->bounds.intersects(extended_logical_items_bounds))
				{
					new_visible_items.emplace_back(group, *it);
				}
			}
		}
	}

	// No sort: groups are walked in display order and each group's items are already ordered by
	// bounds, so the traversal above is the canonical order. Sorting would cost O(n log n) on every
	// scroll step and would make the order depend on pointer addresses.

	if (!_visible_items_valid || _visible_items != new_visible_items)
	{
		// Maintain a per-item visibility flag for the cloud (offline) thumbnail fetcher: an in-flight
		// batch reads it to abandon items that have scrolled out of view. Clear the ones leaving the
		// (extended) viewport, then mark the new set visible.
		for (const auto& i : _visible_items) i.i->is_visible(false);
		for (const auto& i : new_visible_items) i.i->is_visible(true);

		_visible_items = std::move(new_visible_items);
		_visible_items_valid = true;
		stage_visible_thumbnails();
		core::trace("items_view::update_visible_items_list changed");

		const auto visible_center_loc = logical_items_bounds.center();
		auto visible_center_distance = INT_MAX;
		df::item_element_ptr center_element;

		// Every entry already intersects the extended bounds by construction.
		for (const auto& i : _visible_items)
		{
			const auto distance_to_center = i.i->bounds.center().dist_sqrd(visible_center_loc);

			if (distance_to_center < visible_center_distance)
			{
				visible_center_distance = distance_to_center;
				center_element = i.i;
			}
		}

		_layout_center_item = center_element;

		// Replaces the plan the last scroll step made, so what is now on screen is read first and nothing
		// the thumbnailing thread had not reached waits behind rows already scrolled past.
		_state.item_index.load_visible_thumbnails(this, prioritised_items(_visible_items, logical_items_bounds,
		                                                                  _thumbnail_scroll_direction));
	}

	// Pick up re-armed cloud thumbnails whenever layout or scrolling changes the working set.
	df::item_elements offline_retry;

	for (const auto& i : _visible_items)
	{
		i.i->add_if_shell_thumbnail_needed(offline_retry);
	}

	if (!offline_retry.empty())
	{
		_state.item_index.queue_scan_offline_thumbnails(std::move(offline_retry));
	}
}

void items_view::retry_visible_thumbnails(const double time_now)
{
	if (time_now < _next_thumbnail_retry) return;
	_next_thumbnail_retry = time_now + 1.5;

	df::item_elements retry;
	for (const auto& entry : _visible_items)
	{
		if (entry.i->shell_thumbnail_retry_pending())
		{
			entry.i->shell_thumbnail_retry_pending(false);
			entry.i->add_if_shell_thumbnail_needed(retry);
		}
	}

	if (!retry.empty())
	{
		_state.item_index.queue_scan_offline_thumbnails(std::move(retry));
	}

	// A plan leaves out files being written, and anything else still without a thumbnail is asked for here.
	// Extending the plan takes nothing back from it, so this can run while it is being worked through.
	_state.item_index.extend_visible_thumbnails(
		prioritised_items(_visible_items, calc_logical_items_bounds(), _thumbnail_scroll_direction));
}

void items_view::stage_visible_thumbnails()
{
	auto items = visible_items(_visible_items);

	// The panel draws cover art from the displayed item's staged surface, and after a full release
	// that item may be nowhere near the visible band.
	if (_display)
	{
		for (const auto& i : {_display->_item1, _display->_item2})
		{
			if (i && std::ranges::find(items, i) == items.end()) items.emplace_back(i);
		}
	}

	queue_stage_thumbnails(_state.item_index, items);
}

void items_view::render(render::draw_context& dc, view_controller* const /*controller*/)
{
	const auto media_offset = -_media_scroller.scroll_offset();

	if (_display) _display->media_offset = media_offset;

	if (_display && (_display->is_zoom_mode() || _display->comparing()))
	{
		if (const auto* const media = media_element())
		{
			const render::scoped_clip clip(dc, calc_media_bounds());
			media->render(dc, -media_offset);
		}
	}
	else
	{
		const auto items_offset = -_items_scroller.scroll_offset();
		const auto logical_view_bounds = calc_logical_items_bounds();

		update_selection_marks();
		_items_scroller.draw_scroll(dc, &_items_map);
		_media_scroller.draw_scroll(dc);

		if (_splitter_active == 0)
		{
			draw_splitter(dc, _regions.splitter, _splitter_active != 0, false);
		}

		{
			const render::scoped_clip clip(dc, _regions.items);
			for (const auto& part : _listing)
			{
				const auto* const e = listed(part);
				if (e && e->bounds.intersects(logical_view_bounds))
				{
					e->render(dc, items_offset);
				}
			}
		}

		{
			const render::scoped_clip clip(dc, _regions.media);
			for (const auto& e : _media_elements)
			{
				e->render(dc, media_offset);
			}
		}

		{
			const render::scoped_clip items_clip(dc, _regions.items);
			const auto& state_focus = _state.focus_item();
			const auto has_related = _state.search().has_related();

			item_and_group focus;
			item_and_group hover;
			std::unordered_set<df::item_group_ptr> update_row_layout_groups;

			// One classification pass. _visible_items is deliberately larger than the viewport so
			// thumbnails are staged ahead of scrolling; only the items that actually intersect the
			// viewport are drawn. Focus and hover are drawn last so they paint over their
			// neighbours.
			_draw_items.clear();
			_draw_items.reserve(_visible_items.size());

			for (const auto& ii : _visible_items)
			{
				if (!ii.i->bounds.intersects(logical_view_bounds)) continue;

				if (ii.g->_display == df::item_group_display::detail && !ii.i->row_layout_valid)
				{
					ii.g->update_detail_row_layout(dc, ii.i, has_related);
					update_row_layout_groups.emplace(ii.g);
				}

				if (ii.i == state_focus)
				{
					focus = ii;
				}
				else if (ii.i->is_style_bit_set(view_element_style::hover))
				{
					hover = ii;
				}
				else
				{
					_draw_items.emplace_back(ii);
				}
			}

			for (const auto& g : update_row_layout_groups)
			{
				g->update_row_layout(dc);
			}

			// Backgrounds of the whole set are drawn before any content so that adjacent
			// backgrounds cannot paint over a neighbour's text.
			for (const auto& i : _draw_items)
			{
				i.i->render_bg(dc, *i.g, items_offset);
			}

			for (const auto& i : _draw_items)
			{
				i.i->render(dc, *i.g, items_offset);
			}

			if (focus.i)
			{
				focus.i->render_bg(dc, *focus.g, items_offset);
				focus.i->render(dc, *focus.g, items_offset);
			}

			if (hover.i)
			{
				hover.i->render_bg(dc, *hover.g, items_offset);
				hover.i->render(dc, *hover.g, items_offset);
			}

			// After the rows, so a group's headings held at the top of the view cover the rows scrolling under them.
			for (const auto& g : _state.groups())
			{
				g->render_headings(dc, items_offset, _regions.items);
			}
		}

		if (sidebar_visible())
		{
			_sidebar->render_embedded(dc);
			draw_splitter(dc, _regions.sidebar_splitter, _sidebar_splitter_active != 0, false);
		}
	}

	// Last, and over everything: the address bar above shares this view's background, so without an
	// edge the two read as one surface and it is not obvious which part scrolls.
	dc.draw_rect(recti(0, 0, _client_extent.cx, 1), core::color(0.0f, 0.0f, 0.0f, dc.colors.alpha * 0.5f));
}

void items_view::make_visible(const df::item_element_ptr& i)
{
	if (i)
	{
		const auto scroll_offset = _items_scroller.scroll_offset();
		const auto client_bounds = _items_scroller.client_bounds();
		const auto bounds = i->bounds;
		auto point_offset = scroll_offset;
		auto logical_top = scroll_offset.y + client_bounds.top;
		const auto logical_bottom = scroll_offset.y + client_bounds.bottom;

		// A detail group's headings are held at the top of the view over its rows, so an item scrolled up to the
		// top stops below them rather than under them.
		auto held = 0;

		for (const auto& g : _state.groups())
		{
			if (g->shows_headings() && g->bounds.contains(bounds.top_left()))
			{
				held = g->_heading_height;
				break;
			}
		}

		logical_top += held;

		if (bounds.top < logical_top)
		{
			point_offset.y = bounds.top - client_bounds.top - held;
		}
		else if (bounds.bottom > logical_bottom)
		{
			point_offset.y = bounds.bottom - client_bounds.bottom;
		}

		_items_scroller.scroll_offset(_host, point_offset.x, point_offset.y);
	}
}

bool items_view::is_visible(const df::item_element_ptr& i) const
{
	if (i)
	{
		const auto logical_bounds = calc_logical_items_bounds();
		return i->bounds.intersects(logical_bounds);
	}

	return false;
}

// The selection is marked on the scroll bar, as the strip's is, so an item scrolled out of sight can still be found.
// Worked out again only when the selection or the layout changes, since a selection can be the whole collection.
void items_view::update_selection_marks()
{
	const auto generation = _state.selection_generation();
	if (!_selection_marks_stale && generation == _marked_selection) return;
	_selection_marks_stale = false;
	_marked_selection = generation;

	std::vector<int> centres;

	if (!_state.selected_items().empty())
	{
		const auto top = _items_scroller.client_bounds().top;

		for (const auto& g : _state.groups())
		{
			for (const auto& i : g->items())
			{
				if (i->is_selected()) centres.push_back(i->bounds.center().y - top);
			}
		}
	}

	_items_scroller.marks(std::move(centres), ui::style::colors.view_selected_background);
}

// The bands named after the groups, over a minimap of the list: each laid-out item a grey block where it lies. A
// group's band - and the line the minimap draws where it starts - begins at its title, which heads it in the list.
void items_view::update_item_scroller_sections()
{
	const auto& groups = _state.groups();
	const auto top = _items_scroller.client_bounds().top;
	// Each group's title is the element laid out just before it.
	std::unordered_map<const df::item_group*, int> title_tops;
	for (const auto& part : _listing)
	{
		if (const auto* const title = part.title ? listed(part) : nullptr)
			title_tops[part.group.get()] = title->bounds.top;
	}
	std::vector<ui::scroller_run> runs;
	runs.reserve(groups.size());
	for (const auto& group : groups)
	{
		const auto title = title_tops.find(group.get());
		const auto start = title != title_tops.end() ? title->second : group->bounds.top;
		runs.push_back({group->scroll_text, group->icon, start - top});
	}
	_items_scroller.sections_from_runs(runs, groups.empty() ? 0 : groups.back()->bounds.bottom - top);
	paint_items_map();
}

void items_view::paint_items_map()
{
	const auto track = _items_scroller.can_scroll() ? _items_scroller.track_bounds() : recti{};
	_items_map.reset(track.extent());
	if (track.is_empty()) return;

	const auto client = _items_scroller.client_bounds();
	const auto extent = _items_scroller.scroll_extent();
	const auto ink = ui::scroll_map::entry_ink(ui::style::colors.view_background, ui::style::colors.view_text);
	for (const auto& group : _state.groups())
	{
		for (const auto& item : group->items())
		{
			if (!item->bounds.is_empty()) _items_map.block(item->bounds.offset(-client.left, -client.top), extent, ink);
		}
	}
}

int layout_stacked(const std::span<const view_element_ptr> elements, const std::vector<recti>& slots,
                   render::measure_context& mc, const pointi origin)
{
	auto lift = 0;
	auto bottom = 0;

	for (auto i = 0u; i < elements.size() && i < slots.size(); ++i)
	{
		const auto slot = slots[i].offset(origin.x, origin.y - lift);
		elements[i]->layout(mc, slot);

		// An element that fits itself reports what it took as its bounds.
		const auto unused = std::max(0, slot.height() - elements[i]->bounds.height());
		lift += unused;
		bottom = std::max(bottom, slot.bottom - unused - origin.y);
	}

	return bottom;
}

int layout_stacked(const std::span<view_element* const> elements, const std::vector<recti>& slots,
                   render::measure_context& mc, const pointi origin)
{
	auto lift = 0;
	auto bottom = 0;

	for (auto i = 0u; i < elements.size() && i < slots.size(); ++i)
	{
		const auto slot = slots[i].offset(origin.x, origin.y - lift);
		elements[i]->layout(mc, slot);

		// An element that fits itself reports what it took as its bounds.
		const auto unused = std::max(0, slot.height() - elements[i]->bounds.height());
		lift += unused;
		bottom = std::max(bottom, slot.bottom - unused - origin.y);
	}

	return bottom;
}

// The pointers layout_media_column takes, made for this layout alone from the column the view owns.
int items_view::layout_media(render::measure_context& mc, const recti bounds)
{
	std::vector<view_element*> all;
	all.reserve(_media_elements.size());
	for (const auto& e : _media_elements) all.push_back(e.get());
	const auto priority = std::min(_media_priority_count, all.size());
	const std::span<view_element* const> column(all);
	const media_column_inputs inputs{column.first(priority), column.subspan(priority), column, bounds, media_element()};
	return layout_media_column(inputs, mc);
}

int layout_media_column(const media_column_inputs& in, render::measure_context& mc)
{
	flex_container_layout media_column;
	media_column.direction = flex_direction::column;
	media_column.wrap = flex_wrap::no_wrap;
	media_column.align_items = flex_align::start;
	media_column.padding.cx = ui::panel_element::content_padding;
	media_column.gap.cy = ui::panel_element::spacing;

	if (in.priority.empty())
	{
		// Nothing is held above the fold, so the whole stack is one run.
		const auto extent = calc_flex_layout(in.all, mc, {in.bounds.width(), -1}, media_column).extent;
		if (extent.cy <= 0) return 0;

		const auto top = std::max(0, in.bounds.height() - extent.cy) / 2;
		const recti all_bounds{in.bounds.left, in.bounds.top + top, in.bounds.right, in.bounds.top + top + extent.cy};
		layout_flex_elements(in.all, mc, all_bounds, media_column);
		return top + extent.cy;
	}

	// The picture keeps half the pane. Information past that scrolls instead of being paid for by the
	// media, which is the bound fullscreen puts on its overlay read from the other side. Without it
	// the media was the only thing that ever gave way, down to the 64-unit floor of flex_item::media.
	auto* const media = in.media && in.media->flex.shrink > 0.0f ? in.media : nullptr;
	const auto restore_media_min = media ? media->flex.min_size.cy : 0;

	// The element is shared and outlives this call, so the floor has to come back even if measuring
	// or laying out a child throws - otherwise it keeps a raised minimum height for the session.
	const core::scope_exit restore_floor([media, restore_media_min]
	{
		if (media) media->flex.min_size.cy = restore_media_min;
	});

	if (media)
	{
		const auto content_width = std::max(0, in.bounds.width() -
		                                           core::round(media_column.padding.cx * 2 * mc.scale_factor));
		const auto natural_media = media->measure(mc, content_width).cy;
		const auto floor_px = std::min(natural_media, in.bounds.height() / 2);
		media->flex.min_size.cy = std::max(restore_media_min, core::round(floor_px / mc.scale_factor));
	}

	// One rule for both arrangements: the column is centred in the pane, and starts at the top once it
	// is taller than the pane. Verbose metadata used to be held at the top unconditionally, which is
	// right while there is more of it than the pane can hold and reads as a picture pinned to the
	// ceiling over an empty pane when there is not. The offset is continuous in the content height, so
	// growing metadata slides the column to the top rather than snapping there.
	const auto block = calc_flex_layout(in.priority, mc, in.bounds.extent(), media_column);
	const auto detail_extent = calc_flex_layout(in.detail, mc, {in.bounds.width(), -1}, media_column).extent;
	const auto detail_gap = block.extent.cy > 0 && detail_extent.cy > 0
	                            ? core::round(ui::panel_element::spacing * mc.scale_factor)
	                            : 0;
	const auto centre = [&](const int block_height)
	{
		return std::max(0, in.bounds.height() - (block_height + detail_gap + detail_extent.cy)) / 2;
	};

	// Applied here rather than through flex_justify::center, because a centred line reports the
	// container height instead of the content height, so asking where the block ended returned the
	// bottom of the pane and left a gap the size of the free space beneath it. A monitor can take less
	// than its slot, giving up a part to fit, so the block is centred again on what it takes.
	auto block_top = centre(block.extent.cy);
	auto block_height = layout_stacked(in.priority, block.layout_bounds, mc,
	                                   {in.bounds.left, in.bounds.top + block_top});

	if (block_height < block.extent.cy && centre(block_height) != block_top)
	{
		block_top = centre(block_height);
		block_height = layout_stacked(in.priority, block.layout_bounds, mc,
		                              {in.bounds.left, in.bounds.top + block_top});
	}

	// Detail stacks below the block at its natural height, so it scrolls off the bottom.
	const auto detail_top = block_top + block_height + detail_gap;
	const recti detail_bounds{in.bounds.left, in.bounds.top + detail_top, in.bounds.right,
	                          in.bounds.top + detail_top + detail_extent.cy};
	layout_flex_elements(in.detail, mc, detail_bounds, media_column);

	return detail_top + detail_extent.cy;
}

void items_view::layout(render::measure_context& mc, const sizei extent)
{
	const auto focus = _state.focus_item();
	const auto current_item_anchor = focus && is_visible(focus) ? focus : _layout_center_item;
	auto item_anchor = _pending_items_anchor.valid ? std::exchange(_pending_items_anchor, {})
	                                               : _items_scroller.capture_anchor(current_item_anchor.get());
	const auto* const current_media_anchor = find_center_scroll_element(_media_elements, _media_scroller);
	auto media_anchor = _pending_media_anchor.valid ? std::exchange(_pending_media_anchor, {})
	                                                : _media_scroller.capture_anchor(current_media_anchor);

	_client_extent = extent;
	_scroll_width = mc.scroll_width;
	_scale_factor = mc.scale_factor;
	_top_chrome_height = 0;
	_sidebar_splitter_width = mc.scroll_width;
	const auto sidebar_min = core::round(64 * mc.scale_factor);
	const auto sidebar_max = std::max(sidebar_min, extent.cx / 3);
	const auto sidebar_preferred = setting.sidebar.width > 0 ? core::round(setting.sidebar.width * mc.scale_factor)
	                                                         : sidebar_host::preferred_width(mc);
	_sidebar_width = std::clamp(sidebar_preferred, sidebar_min, sidebar_max);

	// Regions must exist before anything else in layout asks for the item or media bounds.
	update_regions();

	if (setting.show_sidebar)
	{
		_sidebar->layout_embedded(mc, sidebar_bounds());
	}

	core::assert_true(platform::is_ui_thread());

	const auto is_zoom = _display && (_display->is_zoom_mode() || _display->comparing());
	auto avail_media_bounds = calc_media_bounds();

	if (is_zoom)
	{
		if (auto* const media = media_element())
		{
			media->layout(mc, avail_media_bounds);
			_media_scroller.layout({}, avail_media_bounds, {});
		}
	}
	else
	{
		const auto media_height = layout_media(mc, avail_media_bounds);

		const auto split_x = splitter_pos();
		const auto control_padding = mc.scroll_width / 2;
		const recti media_scroll_bounds{split_x - control_padding, _client_extent.cy / 2, split_x + control_padding,
		                                _client_extent.cy};

		_media_scroller.layout({avail_media_bounds.width(), media_height}, avail_media_bounds, media_scroll_bounds);
		// The element the anchor names, where the column holds it still - by id, as a rebuild makes others where the
		// old ones were.
		const view_element* media_current = nullptr;
		for (const auto& p : _media_elements)
			if (p && p->id() == media_anchor.item) media_current = p.get();
		_media_scroller.restore_anchor(_host, media_anchor, media_current);

		const auto scroll_text_width = mc.measure_text("88888", render::font_face::dialog,
		                                               render::text_style::single_line, _client_extent.cx / 5)
		                                   .cx;
		// The scroll bar is a minimap of the list: wide enough for a band's name, and for two pixels for each
		// thumbnail abreast, at the thumbnails' size.
		const auto entry_width = core::round(setting.item_scale_dimension() * mc.scale_factor) + mc.padding1 * 2;
		const auto minimap_width = ui::scroller::minimap_width(calc_items_bounds().width(), entry_width,
		                                                       scroll_text_width, mc.scale_factor);
		auto item_layout_iteration_count = 1;

		for (auto i = 0; i < item_layout_iteration_count; i++)
		{
			const auto show_scroll_items = _items_scroller.can_scroll();
			const auto scroll_padding = show_scroll_items ? minimap_width : mc.padding1;
			auto avail_item_bounds = calc_items_bounds();
			avail_item_bounds.right -= scroll_padding;

			// docs/locations.md#the-places-row: the optional rows are budgeted against the height actually
			// available, so a tall window shows everything and a short one degrades gracefully.
			apply_control_row_budget(mc, avail_item_bounds.width(), avail_item_bounds.height() / 4);

			flex_container_layout item_column;
			item_column.direction = flex_direction::column;
			item_column.wrap = flex_wrap::no_wrap;
			item_column.align_items = flex_align::start;
			item_column.padding = {0, core::round(mc.padding2 / mc.scale_factor)};
			const auto items_height = layout_flex_elements(item_elements(), mc, avail_item_bounds, item_column).cy;

			const auto item_scroll_bounds = recti{_client_extent.cx - scroll_padding, _top_chrome_height,
			                                      _client_extent.cx, _client_extent.cy};
			const sizei scroll_extent = {avail_item_bounds.width(), items_height};
			_items_scroller.layout(scroll_extent, avail_item_bounds, item_scroll_bounds);

			if (show_scroll_items != _items_scroller.can_scroll())
			{
				// can scroll change - redo layout
				item_layout_iteration_count = 2;
			}
		}

		update_item_scroller_sections();
		_selection_marks_stale = true;

		const view_element* item_current = nullptr;
		for (const auto& i : _state.display_items()._items)
			if (i && i->id() == item_anchor.item) item_current = i.get();
		_items_scroller.restore_anchor(_host, item_anchor, item_current);
	}
	_reset_media_scroll = false;

	// The splitter and scroll bar regions depend on scrollability, which is only known once both
	// scrollers have been laid out.
	update_regions();

	update_visible_items_list();

	_host.frame().invalidate();
}

void items_view::broadcast_event(const view_element_event& event) const
{
	if (event.type == view_element_event_type::free_graphics_resources) _items_map.free_graphics_resources();
	for (const auto& i : _media_elements)
	{
		i->dispatch_event(event);
	}

	for (const auto& part : _listing)
	{
		if (auto* const e = listed(part)) e->dispatch_event(event);
	}

	// The sidebar is a host of its own and app_frame::dpi_changed already walks it, so only the
	// broadcasts nothing else delivers are forwarded here - a second dpi_changed would re-measure
	// every row for nothing.
	if (event.type != view_element_event_type::dpi_changed) _sidebar->broadcast_event(event);
}

class copy_clip_element final : public view_element
{
	std::function<std::string()> _generate;

public:
	copy_clip_element(std::function<std::string()> generate) :
		view_element(flex_item::right_justified | view_element_style::has_tooltip | view_element_style::can_invoke),
		_generate(std::move(generate))
	{
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto logical_bounds = bounds.offset(element_offset);
		const auto bg = calc_background_color(dc);
		xdraw_icon(dc, icon_index::edit_copy, logical_bounds, core::color(dc.colors.foreground, dc.colors.alpha), bg);
	}

	sizei measure(render::measure_context& mc, const int /*width_limit*/) const override
	{
		return {mc.icon_cxy, mc.icon_cxy};
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::invoke && _generate)
		{
			const auto text = _generate();
			if (!text.empty()) platform::set_clipboard(text);
		}
	}

	void tooltip(view_hover_element& hover, const pointi /*loc*/, const pointi element_offset) const override
	{
		hover.elements->add(make_icon_element(icon_index::edit_copy, flex_item::no_break));
		hover.elements->add(std::make_unique<text_element>(tt.copy_to_clipboard));
		hover.active_bounds = hover.window_bounds = bounds.offset(element_offset);
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& ctx) override
	{
		return default_controller_from_location(*this, host, loc, element_offset, ctx);
	}
};

class url_element final : public view_element
{
	std::vector<std::string> _urls;
	mutable recti _device_bounds;

public:
	url_element(std::vector<std::string> urls) noexcept :
		view_element(flex_item::right_justified | view_element_style::has_tooltip | view_element_style::can_invoke),
		_urls(std::move(urls))
	{
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto logical_bounds = bounds.offset(element_offset);
		_device_bounds = logical_bounds;
		const auto bg = calc_background_color(dc);
		xdraw_icon(dc, icon_index::link, logical_bounds, core::color(dc.colors.foreground, dc.colors.alpha), bg);
	}

	sizei measure(render::measure_context& mc, const int /*width_limit*/) const override
	{
		return {mc.icon_cxy, mc.icon_cxy};
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type != view_element_event_type::invoke || _urls.empty()) return;

		if (_urls.size() == 1)
		{
			platform::open(_urls.front());
			return;
		}

		// Several links means no single obvious destination, so the choice is the user's.
		std::vector<ui::command_ptr> menu;
		menu.reserve(_urls.size());

		for (const auto& url : _urls)
		{
			auto c = std::make_shared<ui::command>();
			c->icon = icon_index::link;
			c->text = ui::escape_mnemonic(url);
			c->invoke = [url]
			{
				platform::open(url);
			};
			menu.emplace_back(std::move(c));
		}

		event.host->track_menu(_device_bounds, menu);
	}

	void tooltip(view_hover_element& hover, const pointi /*loc*/, const pointi element_offset) const override
	{
		hover.elements->add(make_icon_element(icon_index::link, flex_item::no_break));
		hover.elements->add(std::make_unique<text_element>(
			_urls.size() == 1 ? str_format(tt.open_link_fmt.sv(), _urls.front()) : std::string(tt.open_link_choose)));
		hover.active_bounds = hover.window_bounds = bounds.offset(element_offset);
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& ctx) override
	{
		_device_bounds = bounds.offset(element_offset);
		return default_controller_from_location(*this, host, loc, element_offset, ctx);
	}
};

// A section is one panel carrying its own heading, which is what the panel above it already is. Drawn
// as a titled band over unbacked content, the heading read as a control and the sections needed a rule
// between them to be told apart; as one panel each, the gap between panels is what separates them and
// the rule is noise. Nothing inside grows: the column measures the section at its natural height, and
// a child claiming free space would open a gap between the heading and its own content.
static view_element_ptr make_section(view_element_ptr title, view_element_ptr content)
{
	auto section = std::make_unique<ui::panel_element>(flex_item::stretch);
	section->flex_container.direction = flex_direction::column;
	section->flex_container.wrap = flex_wrap::no_wrap;
	section->flex_container.align_items = flex_align::stretch;
	section->flex_container.gap = {0, 4};
	section->add(std::move(title));
	if (content) section->add(std::move(content));
	return section;
}

static std::string_view format_metadata_standard(const metadata_standard ms)
{
	switch (ms)
	{
	case metadata_standard::media: return tt.media_metadata_title;
	case metadata_standard::exif: return tt.exif_metadata_title;
	case metadata_standard::iptc: return tt.iptc_metadata_title;
	case metadata_standard::xmp: return tt.xmp_metadata_title;
	case metadata_standard::raw: return tt.raw_metadata_title;
	case metadata_standard::ffmpeg: return tt.media_metadata_title;
	case metadata_standard::icc: return tt.icc_metadata_title;
	// Structural, not a published metadata standard, so it carries a plain descriptive heading.
	case metadata_standard::structure: return "File structure";
	}

	return {};
}

class cover_art_control final : public view_element
{
public:
	df::item_element_ptr _item;
	mutable core::const_surface_ptr _tex_source;
	mutable render::texture_ptr _tex;
	mutable int _cx_surface = 0;

	std::unique_ptr<ui::group_control> _controls = std::make_unique<ui::group_control>();

	cover_art_control(df::item_element_ptr item) :
		view_element(view_element_style::has_tooltip | view_element_style::can_invoke), _item(std::move(item))
	{
	}

	void add(view_element_ptr p) const { _controls->add(std::move(p)); }

	// Read from the item rather than held: the surface is decoded by the render worker and dropped by
	// resource cleanup, so a copy kept here would outlive the eviction and miss the restage.
	core::const_surface_ptr surface() const { return _item ? _item->cover_art_surface() : nullptr; }

	bool is_control_area(const pointi loc, const pointi element_offset) const override
	{
		return _controls->is_control_area(loc, element_offset);
	}

	void dispatch_event(const view_element_event& event) override
	{
		// The cached texture belongs to the device being torn down, and nothing else releases it.
		if (event.type == view_element_event_type::free_graphics_resources)
		{
			_tex.reset();
			_tex_source.reset();
		}

		_controls->dispatch_event(event);
	}

	void hover(interaction_context& ic) override { _controls->hover(ic); }

	sizei measure(render::measure_context& mc, const int cx) const override
	{
		auto avail = cx;
		auto cy = 0;

		_cx_surface = 0;

		if (const auto s = surface(); is_valid(s))
		{
			const auto surf_cx = s->width() + mc.padding2;
			const auto show_surface = static_cast<int>(surf_cx) < cx / 2;

			if (show_surface)
			{
				_cx_surface = surf_cx;
				cy = s->height() + mc.padding2 * 2;
				avail -= surf_cx;
			}
		}

		const auto controls_extent = _controls->measure(mc, avail);
		cy = std::max(cy, controls_extent.cy);
		return {cx, cy};
	}

	void layout(render::measure_context& mc, const recti bounds_in) override
	{
		view_element::layout(mc, bounds_in);

		auto control_bounds = bounds_in;
		control_bounds.left += _cx_surface;
		_controls->layout(mc, control_bounds);
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto s = surface();

		if (_cx_surface > 0 && is_valid(s))
		{
			// Keyed on the surface, because a restage after eviction produces a different one and a
			// texture built from the old surface would be the picture that was evicted.
			if (!_tex || _tex_source != s)
			{
				const auto t = dc.create_texture();

				if (t && t->update(s) != render::texture_update_result::failed)
				{
					_tex = t;
					_tex_source = s;
				}
			}

			if (_tex)
			{
				const auto extent = _tex->dimensions();
				auto top_left = bounds.top_left();
				top_left.x += dc.padding2 / 2;
				top_left.y += dc.padding2;

				const recti surface_bounds = {top_left, extent};
				dc.draw_texture(_tex, surface_bounds.offset(element_offset));
			}
		}

		_controls->render(dc, element_offset);
	}

	void visit_children(core::function_ref<void(view_element&)> visit) const override
	{
		if (_controls) visit(*_controls);
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& ctx) override
	{
		return _controls->controller_from_location(host, loc, element_offset, ctx);
	}
};

// A container is opened by default only while it stays small enough to read at a glance; beyond
// that the user asks for it.
static constexpr auto metadata_auto_expand_limit = ui::default_property_tree_auto_expand_limit;

static std::string metadata_row_key(const std::string_view prefix, const metadata_kv& row)
{
	const auto id = row.id.empty() ? std::string_view(row.key) : std::string_view(row.id);
	return std::format("{}/{}", prefix, id);
}

static std::vector<ui::property_tree_row> build_metadata_tree_rows(const metadata_kv_list& values,
                                                                   const std::string_view id_prefix,
                                                                   const std::string_view raw)
{
	std::vector<ui::property_tree_row> rows;
	rows.reserve(values.size() + (raw.empty() ? 0u : 1u));

	for (const auto& r : values)
	{
		auto& added = rows.emplace_back();
		added.key = r.key;
		added.value = r.value;
		added.shape = r.shape;
		if (const auto binary = std::get_if<metadata_binary_detail>(&r.detail))
		{
			added.detail_element = std::make_unique<document_control>(binary->bytes, flex_item::center);
		}
		else if (const auto image = std::get_if<metadata_image_detail>(&r.detail); image && image->surface)
		{
			// surface_element releases its texture when the graphics device goes away.
			added.detail_element = std::make_unique<surface_element>(image->surface, 0, flex_item::center);
		}
		else if (const auto numeric = std::get_if<metadata_numeric_detail>(&r.detail);
		         numeric && !numeric->values.empty() && numeric->columns > 0)
		{
			added.detail_element = std::make_unique<ui::numeric_table_element>(numeric->values, numeric->columns);
		}
		else if (const auto text = std::get_if<metadata_text_detail>(&r.detail))
		{
			added.detail = text->text;
		}
		added.id = metadata_row_key(id_prefix, r);
		added.depth = r.depth;
		added.container = r.container;
		added.open_by_default = r.open_by_default;
		added.prose = r.prose;
	}

	if (!raw.empty())
	{
		auto& added = rows.emplace_back();
		added.key = "Raw block";
		added.value = std::format("{} bytes", raw.size());
		added.detail = raw;
		added.id = std::format("{}/raw", id_prefix);
		added.is_raw = true;
	}

	return rows;
}

class metadata_tree_control final : public ui::property_tree_element, public keyboard_parts_source
{
public:
	metadata_tree_control(const metadata_block& block, ui::property_tree_state_ptr tree_state,
	                      const view_element_options& options) :
		ui::property_tree_element(build_metadata_tree_rows(block.values,
	                                                       std::format("{}", static_cast<int>(block.standard)),
	                                                       block.raw),
	                              std::move(tree_state), options, metadata_auto_expand_limit)
	{
	}

	metadata_tree_control(const metadata_kv_list& values, const std::string_view id_prefix,
	                      ui::property_tree_state_ptr tree_state, const view_element_options& options) :
		ui::property_tree_element(build_metadata_tree_rows(values, id_prefix, {}), std::move(tree_state), options,
	                              metadata_auto_expand_limit)
	{
	}

	// Each row that opens, and the links in the prose open below one, in the order they are drawn.
	std::vector<recti> keyboard_parts() const override
	{
		auto parts = expandable_part_bounds();
		std::ranges::move(link_bounds(), std::back_inserter(parts));
		std::ranges::stable_sort(parts, [](const recti a, const recti b)
		{ return a.top != b.top ? a.top < b.top : a.left < b.left; });
		return parts;
	}
};

void items_view::add_metadata_elements(std::vector<view_element_ptr>& elements, const metadata_block& block)
{
	core::assert_true(platform::is_ui_thread());

	if (block.values.empty() && block.raw.empty() && block.parsed) return;

	auto value_count = 0;

	for (const auto& r : block.values)
	{
		if (!r.container) ++value_count;
	}

	// The block reports its own extent and whether it was understood, so an unreadable block is
	// not mistaken for an absent one.
	auto title = std::string(format_metadata_standard(block.standard));
	std::string summary;

	if (block.bytes > 0) summary = platform::format_size(core::file_size(block.bytes));

	if (value_count > 0)
	{
		if (!summary.empty()) summary += ", ";
		summary += std::format("{} values", value_count);
	}

	if (!block.parsed)
	{
		if (!summary.empty()) summary += ", ";
		summary += "not understood";
	}

	if (!summary.empty()) title = std::format("{}  ({})", title, summary);

	auto tree = std::make_unique<metadata_tree_control>(block, _metadata_tree, flex_item::stretch);
	auto* const tree_raw = tree.get();

	// Both title and tree belong to the same section panel, so tree_raw outlives the copy button.
	std::vector<view_element_ptr> title_buttons;
	title_buttons.emplace_back(
		std::make_unique<copy_clip_element>([tree_raw, title] { return tree_raw->copy_text(title); }));
	auto section_title = std::make_unique<group_title_control>(title, std::move(title_buttons));

	elements.emplace_back(make_section(std::move(section_title), std::move(tree)));
}

// Every prose field the item carries reads as one section. A lone field is just its text; a list
// becomes a tree so the secondary fields cost one line each until the user opens them.

// A collapsed row is one line, so its preview cannot keep the line breaks and runs of space that
// would leave it looking blank or ragged.
static std::string single_line_preview(const std::string_view text)
{
	std::string result;
	result.reserve(text.size());
	auto pending_space = false;

	for (const auto c : text)
	{
		if (static_cast<uint8_t>(c) <= ' ')
		{
			pending_space = !result.empty();
			continue;
		}

		if (pending_space)
		{
			result += ' ';
			pending_space = false;
		}

		result += c;
	}

	return result;
}

void items_view::add_description_elements(std::vector<view_element_ptr>& elements, const df::item_element_ptr& item,
                                          const prop::item_metadata_const_ptr& md, const prop::windows_text& windows)
{
	core::assert_true(platform::is_ui_thread());

	if (!md) return;

	// docs/metadata.md#windows-own-tags: a photo's title, subject or comment that Windows' Explorer shows otherwise is
	// listed after the item's own fields, so the two are seen apart until an edit writes them alike.
	const auto fields = prop::descriptive_fields(*md);
	const auto differences = prop::windows_differences(*md, windows);

	struct entry
	{
		std::string_view id;
		std::string_view name;
		std::string_view text;
		bool duplicate = false;
	};

	std::vector<entry> entries;
	for (const auto& f : fields) entries.push_back({f.id, f.name, f.text.sv(), f.duplicate});
	for (const auto& d : differences) entries.push_back({d.id, d.name, d.text});
	if (entries.empty()) return;

	// The header names the content: the field itself while there is only one, the section once
	// there is a list to hold together.
	const auto title = entries.size() == 1 ? entries.front().name : std::string_view(tt.prop_name_description);

	std::string all_text;
	std::string copy_text;

	for (const auto& e : entries)
	{
		if (!all_text.empty()) all_text += '\n';
		all_text += e.text;

		if (entries.size() > 1)
		{
			copy_text += e.name;
			copy_text += ":\n";
		}

		copy_text += e.text;
		copy_text += '\n';
	}

	std::vector<view_element_ptr> buttons;

	if (auto urls = core::url_extract_all(all_text); !urls.empty())
	{
		buttons.emplace_back(std::make_unique<url_element>(std::move(urls)));
	}

	buttons.emplace_back(std::make_unique<copy_clip_element>([text = std::move(copy_text)] { return text; }));

	if (auto edit_command = _state.find_command(commands::tool_edit_description))
	{
		buttons.emplace_back(std::make_unique<command_link_element>(std::move(edit_command)));
	}

	view_element_ptr body;

	// selection-controls.md: one field is its text alone, several become the tree. There was a byte
	// bound here that collapsed a long lone field to one clipped line with nothing to say it could be
	// opened -- and the eviction it was written for is gone, because the stream summary it used to
	// displace now sits above this section rather than below it. A byte count was also the wrong
	// measure: 400 bytes is a paragraph in English and a sentence in Japanese. Either way the text is
	// read rather than edited, so it is selected and copied as text is, and the addresses in it open.
	if (entries.size() == 1)
	{
		body = std::make_unique<ui::selectable_text>(entries.front().text, _display ? _display->_texts : nullptr,
		                                             std::format("description/{}", entries.front().id));
	}
	else
	{
		metadata_kv_list rows;
		rows.reserve(entries.size());

		for (const auto& e : entries)
		{
			// A repeat is still worth listing -- both fields really are populated -- but not worth
			// reading twice, so it says so and opens only if asked.
			auto& row = rows.emplace_back(e.name,
			                              e.duplicate ? std::string(tt.duplicate_text) : single_line_preview(e.text));
			row.detail = metadata_text_detail{std::string(e.text)};
			row.id = e.id;
			row.prose = true;
			row.open_by_default = rows.size() == 1;
		}

		body = std::make_unique<metadata_tree_control>(rows, "description"sv, _metadata_tree, flex_item::stretch);
	}

	view_element_ptr content = std::move(body);

	if (item->has_cover_art())
	{
		auto cover = std::make_unique<cover_art_control>(item);
		cover->add(std::move(content));
		content = std::move(cover);
	}

	elements.emplace_back(
		make_section(std::make_unique<group_title_control>(title, std::move(buttons)), std::move(content)));
}

// Stream selection and container facts are optional detail, outside the primary media budget.
void items_view::add_stream_elements(std::vector<view_element_ptr>& elements, const display_state_ptr& display,
                                     const df::item_element_ptr& item)
{
	core::assert_true(platform::is_ui_thread());

	auto table = std::make_unique<ui::table_element>(flex_item::stretch);
	// The short columns keep their width; the title, codec and format wrap in a narrow pane rather than squeeze
	// one another out.
	table->no_shrink_col[0] = true;
	table->no_shrink_col[1] = true;
	table->no_shrink_col[4] = true;
	table->headings({{"#", true, true, true},
	                 stack_heading(tt.sort_by_file_type.sv()),
	                 stack_heading(tt.prop_name_title.sv()),
	                 stack_heading(tt.table_codec.sv()),
	                 stack_heading("FourCC"),
	                 stack_heading(tt.table_format.sv())});
	keep_table_choices(table.get(), display, "streams");

	auto audio_track_number = 0;

	// Tokens in the same terse form as the audio row's, which is the form the format and codec names already take.
	const auto append = [](std::string& text, const std::string_view token)
	{
		if (token.empty()) return;
		if (!text.empty()) text += "  ";
		text += token;
	};

	for (const auto& st : display->_player_media_info.streams)
	{
		std::string type;

		switch (st.type)
		{
		case av_stream_type::video: type = tt.video; break;
		case av_stream_type::audio: type = tt.audio; break;
		case av_stream_type::data: type = tt.data; break;
		case av_stream_type::subtitle: type = tt.subtitle; break;
		}

		auto format = st.pixel_format;
		auto codec = st.codec;

		if (st.type == av_stream_type::video)
		{
			append(codec, st.profile);
			if (st.bit_depth > 0) append(format, std::format("{}bit", st.bit_depth));
			append(format, av_colour_text(st));
			if (!st.hdr_transfer.empty()) append(format, std::format("HDR {}", st.hdr_transfer));
			append(format, av_scan_text(st));
		}

		if (st.type == av_stream_type::audio)
		{
			++audio_track_number;
			format = prop::format_audio_sample_rate(st.audio_sample_rate);

			if (st.audio_channels != 0)
			{
				format += "  ";
				format += prop::format_audio_channels(st.audio_channels);
			}

			if (st.audio_sample_type != prop::audio_sample_t::none)
			{
				format += "  ";
				format += format_audio_sample_type(st.audio_sample_type);
			}
		}

		// The rare turned stream says so among its format's tokens rather than holding a column empty for the rest.
		if (st.rotation != 0.0) append(format, std::format("rotation={}", st.rotation));

		// A tag that is not four printable letters - a WAV format number, written [3][0][0][0] - names nothing.
		const auto fourcc = !st.fourcc.contains('[') ? st.fourcc : std::string{};

		auto stream = std::make_unique<stream_element>(_state, item, st, audio_track_number);
		const auto stream_text = stream->text();

		std::vector<view_element_ptr> row;
		row.reserve(6);
		row.emplace_back(std::make_unique<text_element>(core::to_string(st.index)));
		row.emplace_back(std::make_unique<text_element>(type));
		row.emplace_back(std::move(stream));
		row.emplace_back(std::make_unique<text_element>(codec));
		row.emplace_back(std::make_unique<text_element>(fourcc));
		row.emplace_back(std::make_unique<text_element>(format));

		const auto text_key = [](const std::string_view text)
		{
			return text.empty() ? ui::table_sort_key{} : ui::table_sort_key(text);
		};

		table->add_row(std::move(row), {ui::table_sort_key(st.index), text_key(type), text_key(stream_text),
		                                text_key(codec), text_key(fourcc), text_key(format)});
	}

	elements.emplace_back(make_section(std::make_unique<group_title_control>(tt.prop_name_streams), std::move(table)));
}

media_presentation make_media_presentation(view_state& state, const display_state_ptr& display, ui::element_host& host,
                                           const bool fullscreen, const bool other_screen)
{
	media_presentation result;
	if (!display) return result;

	const auto shows = [&result](view_element_ptr e)
	{
		result.media = e->id();
		result.above.emplace_back(std::move(e));
	};

	// Two files stand side by side only when they compare; any other pair is summarised, as more are.
	if (display->is_comparison())
	{
		shows(std::make_unique<side_by_side_control>(state, display, host, other_screen));
		result.picture = true;
	}
	else if (display->is_multi())
	{
		shows(std::make_unique<images_control2>(state, display));
	}
	else if (display->is_one())
	{
		const auto& item = display->_item1;
		const auto* const file_type = item->file_type();

		// A media file the decoder could not open has nothing to play or draw, so it falls through to the
		// hex dump rather than presenting an empty player.
		const auto media_unavailable = display->_av_open_failed;
		const auto has_data = display->_document && !display->_selected_item_data.empty();

		if (file_type->has_trait(file_traits::bitmap))
		{
			shows(std::make_unique<photo_control>(state, display, host, other_screen));
			result.picture = true;
		}
		else if (file_type->has_trait(file_traits::sid_tune) && !media_unavailable)
		{
			shows(std::make_unique<sid_monitor_control>(state, display, other_screen));
		}
		else if (is_tracker_extension(file_type->extension) && !media_unavailable)
		{
			shows(std::make_unique<tracker_monitor_control>(state, display, host));

			// The module's sample and instrument names are what it says rather than what it plays, so they
			// stack below the panel as a file's streams do.
			if (!fullscreen)
			{
				if (auto bank = make_tracker_bank_panel(display)) result.below.emplace_back(std::move(bank));
			}
		}
		else if (file_type->has_trait(file_traits::visualize_audio) && !media_unavailable)
		{
			shows(std::make_unique<audio_control>(state, display, host, fullscreen, other_screen));
		}
		else if (file_type->has_trait(file_traits::av) && !media_unavailable)
		{
			shows(std::make_unique<video_control>(state, display, host, other_screen));
			result.picture = true;
		}
		else if (file_type->has_trait(file_traits::archive))
		{
			// A listing runs on as long as the archive does: the items view scrolls it below the panel, and
			// fullscreen, which does not scroll, fits what it can of it above.
			auto listing = std::make_unique<file_list_control>(display, flex_item::stretch);

			if (fullscreen)
			{
				listing->flex.shrink = 1.0f;
				result.above.emplace_back(std::move(listing));
			}
			else
			{
				result.below.emplace_back(std::move(listing));
				result.scrolls = true;
			}
		}
		else if (file_type->has_trait(file_traits::commodore))
		{
			if (display->_c64)
			{
				// The running machine is the item's media: a picture, as a video is.
				shows(std::make_unique<c64_screen_control>(state, display, other_screen));
				result.picture = true;
			}
			else if (is_c64_cartridge(*file_type))
			{
				// A cartridge holds one thing to run, so it is drawn as itself with the way to start it.
				if (has_data) result.above.emplace_back(std::make_unique<c64_cartridge_control>(state, display));
			}
			else if (!fullscreen)
			{
				// The listing stands where media does, above the item's panel. It can run to hundreds of rows,
				// so nothing is held above the fold: the column scrolls as one. Fullscreen does not scroll, and
				// shows the panel alone.
				result.scrolls = true;

				if (has_data)
				{
					result.above.emplace_back(
						std::make_unique<commodore_disk_control>(state, display, flex_item::center));

					// Single-file program containers also show a hex view of the content.
					if (file_type->extension == "prg" || file_type->extension == "p00")
					{
						result.below.emplace_back(std::make_unique<document_control>(display, flex_item::center));
					}
				}
			}
		}
		else if (!fullscreen)
		{
			result.scrolls = true;

			// The head of the file, as text when it reads as text and as a hex dump when not.
			if (has_data)
			{
				auto document = std::make_unique<document_control>(display, flex_item::stretch);

				if (item->file_size().to_int64() > core::one_meg)
				{
					document->add(std::make_unique<text_element>(tt.truncated_at_one_mb, render::font_face::dialog,
					                                             render::text_style::multiline_center,
					                                             flex_item::stretch));
				}

				result.below.emplace_back(std::move(document));
			}
		}
	}

	return result;
}

void items_view::update_media_elements()
{
	core::assert_true(platform::is_ui_thread());
	const auto display = _state.display_state();

	// Starting a Commodore 64 or leaving it swaps the item's media for something else entirely, so the column
	// starts again from its top. The scroll that reached a row of the listing would otherwise be kept for the
	// machine, which could then open with its picture scrolled out of sight.
	const auto showed_c64 = dynamic_cast<const c64_screen_control*>(media_element()) != nullptr;
	if (showed_c64 != (display && display->_c64)) reset_media_scroll();

	if (!_reset_media_scroll)
	{
		_pending_media_anchor = _media_scroller.capture_anchor(
			find_center_scroll_element(_media_elements, _media_scroller));
	}

	_display = display;
	// The prose of the metadata trees shares the one selection of the item's texts.
	_metadata_tree->texts = display ? display->_texts : nullptr;

	// Only some selections produce a media element. Without this the previous item's control -- and
	// through it its display state, decoded surface and player references -- would be retained for
	// the whole of the next selection and could still answer the zoom and comparison paths.
	_media = 0;

	std::vector<view_element_ptr> elements;
	view_element* priority_end_element = nullptr;

	if (display)
	{
		auto presentation = make_media_presentation(_state, display, _host, false);
		_media = presentation.media;
		elements = std::move(presentation.above);

		// The preview represents the selection, so the commands that act on the selection are drawn with the
		// panel that describes it rather than in a bar of their own. What stands above it is held on screen
		// with it, unless it can run on for screens.
		auto media_control_element = _state.create_selection_controls();
		if (!presentation.scrolls) priority_end_element = media_control_element.get();
		elements.emplace_back(std::move(media_control_element));

		if (display->is_one())
		{
			const auto& item = display->_item1;
			const auto md = item->metadata();

			// The toggle only earns its place when there is something behind it to reveal.
			const auto& media_info = display->_player_media_info;
			const auto has_streams = !media_info.streams.empty();
			// The same test add_metadata_elements admits a block by. A packet that could not be parsed
			// still draws as a block reporting that, so counting values alone withheld the toggle from
			// the one file whose metadata the reader most needs to see.
			const auto has_verbose_content = std::ranges::any_of(media_info.metadata, [](const auto& m)
			{ return !m.values.empty() || !m.raw.empty() || !m.parsed; });

			add_description_elements(elements, item, md, display->_player_media_info.windows);
			std::ranges::move(presentation.below, std::back_inserter(elements));

			if (setting.verbose_metadata)
			{
				if (has_streams) add_stream_elements(elements, display, item);
				if (!display->_player_media_info.metadata.empty())
				{
					for (const auto& block : display->_player_media_info.metadata)
					{
						add_metadata_elements(elements, block);
					}
				}
			}

			if (has_streams || has_verbose_content)
			{
				elements.emplace_back(
					std::make_unique<link_element>(setting.verbose_metadata ? tt.hide_verbose_metadata
				                                                            : tt.show_verbose_metadata,
				                                   _state.find_command(commands::verbose_metadata),
				                                   render::font_face::dialog, render::text_style::multiline_center,
				                                   flex_item::center));
			}
		}
		else
		{
			std::ranges::move(presentation.below, std::back_inserter(elements));
		}
	}

	// The preview represents the selection, so the commands that act on the selection are drawn
	// with the panel that describes it rather than in a bar of their own.
	const auto priority_end = std::ranges::find_if(elements, [priority_end_element](const view_element_ptr& e)
	{ return e.get() == priority_end_element; });
	_media_priority_count = priority_end == elements.end()
	                            ? 0
	                            : static_cast<size_t>(std::distance(elements.begin(), priority_end)) + 1;
	_host.reset_controller();
	_media_elements = std::move(elements);
}

void items_view::display_changed()
{
	reset_media_scroll();
	_state.invalidate_view(view_invalid::view_layout);
};

void items_view::reset_media_scroll()
{
	_pending_media_anchor = {};
	_reset_media_scroll = true;
	_media_scroller.scroll_offset(_host, 0, 0);
}

// The keys reaching an item, as they reach an entry of any list: Ctrl alone moves the focus to it, and otherwise it is
// selected as a click with the same keys selects it.
void items_view::key_to(const df::item_element_ptr& i, const bool control, const bool shift) const
{
	if (control && !shift) _state.move_focus(i);
	else _state.select(&_host, i, control, shift, false);
}

void items_view::line_up(const bool control, const bool shift) const
{
	const auto focus = _state.focus_item();

	if (focus)
	{
		auto top = focus->bounds.top_center();

		// scan up looking for something above
		for (int i = 0; i < 100; i++)
		{
			top.y -= 8;

			auto found = _state.item_from_layout_location(top);

			if (found)
			{
				_state.stop_slideshow();
				key_to(found, control, shift);
				return;
			}
		}
	}

	if (control && !shift) _state.focus_next(false);
	else _state.select_next(&_host, false, control, shift);
}

void items_view::line_down(const bool control, const bool shift) const
{
	const auto focus = _state.focus_item();

	if (focus)
	{
		auto bottom = focus->bounds.bottom_center();

		// scan looking for something below
		for (int i = 0; i < 100; i++)
		{
			bottom.y += 8;

			auto found = _state.item_from_layout_location(bottom);

			if (found)
			{
				_state.stop_slideshow();
				key_to(found, control, shift);
				return;
			}
		}
	}

	if (control && !shift) _state.focus_next(true);
	else _state.select_next(&_host, true, control, shift);
}

void items_view::items_scroll_popup(view_hover_element& hover, const pointi loc) const
{
	const auto found = scroll_loc_to_item(loc);

	if (found.group && found.item)
	{
		auto elements = std::make_unique<view_elements>();
		found.group->scroll_tooltip(found.item, *elements, _state._async);

		if (!elements->is_empty())
		{
			const auto scroll_bounds = _items_scroller.scroll_bounds();
			const auto top = loc.y;
			const auto left = scroll_bounds.left;
			const auto right = scroll_bounds.right;

			hover.elements = std::move(elements);
			hover.window_bounds = recti(left, top, right, top + 16);
			hover.active_bounds = recti(left, loc.y - 1, right, loc.y + 1);
			hover.active_delay = bubble_delay::scrollbar_entry;
			hover.horizontal = true;
			hover.preferred_size = 200;
		}
	}
}

group_and_item items_view::scroll_loc_to_item(const pointi loc) const
{
	// Below a short list's map the bar shows nothing to name.
	if (loc.y >= _items_scroller.track_bounds().bottom) return {};
	const auto y = _items_scroller.scrollbar_pos_to_logical(loc.y);

	df::item_group_ptr group;
	df::item_element_ptr item;

	{
		// Groups are stacked top to bottom, so binary search to the boundary and compare the two
		// candidates either side of it instead of walking every group on each mouse move.
		const auto& item_groups = _state.groups();
		const auto centre = [](const df::item_group_ptr& g)
		{
			return (g->bounds.top + g->bounds.bottom) / 2;
		};
		const auto found = std::ranges::lower_bound(item_groups, y, {}, centre);

		if (found != item_groups.end())
		{
			group = *found;
		}

		if (found != item_groups.begin())
		{
			const auto& before = *std::prev(found);
			if (!group || abs(y - centre(before)) <= abs(y - centre(group))) group = before;
		}
	}

	if (group)
	{
		// Items are ordered top to bottom, so only the row before and the row after y can hold the
		// closest item. Binary search to that boundary instead of walking the whole group.
		const auto& items = group->items();
		const auto centre = [](const df::item_element_ptr& i)
		{
			return (i->bounds.top + i->bounds.bottom) / 2;
		};
		const auto found = std::ranges::lower_bound(items, y, {}, centre);

		auto first = found;

		if (first != items.begin())
		{
			--first;
			const auto row = centre(*first);
			while (first != items.begin() && centre(*std::prev(first)) == row) --first;
		}

		auto last = found;

		if (last != items.end())
		{
			const auto row = centre(*last);
			while (last != items.end() && centre(*last) == row) ++last;
		}

		auto distance = 0;

		for (auto it = first; it != last; ++it)
		{
			const auto d = abs(y - centre(*it));

			if (!item || distance > d || (distance == d && (*it)->has_thumb() && !item->has_thumb()))
			{
				item = *it;
				distance = d;
			}
		}
	}

	return {group, item};
}
