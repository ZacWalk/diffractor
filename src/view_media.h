// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Fullscreen media viewing and playback. A photo, a video, a running Commodore 64 or a comparison
// has the screen, with the compact selection panel floating over it; anything else - a monitor, the
// visualizer, a collage, a cartridge, a folder - is the items view's stack of panels, centred. The same
// presentation without the panel is what the window shows on another screen, with a caption under a picture there
// where the user asks for one.

#pragma once

// An icon that runs one of the window's commands, and whose bubble is the command's. The view showing it is made before
// the window's commands are, so the command is found each time it is wanted rather than when the link is made.
inline view_element_ptr make_icon_command_link(view_state& s, const icon_index i, const commands id,
                                               const view_element_options& style_in)
{
	auto element = std::make_unique<link_element>(icon_to_utf8(i),
	                                              [&s, id] { s.invoke(id); }, [&s, id](view_hover_element& hover) {
		hover.command = s.find_command(id);
	}, render::font_face::icons, render::text_style::single_line_center, style_in);
	element->full_background(true);
	return element;
}

// design.md: the media overlay identifies rather than summarises, and this is the invariant that
// stops it returning to a summary. Never more than a quarter of the media's height, truncated rather
// than grown. The floor keeps a small window showing the identification rather than nothing at all.
// Where the picture is not a photograph or a film - a running Commodore 64 - the panel is part of the
// presentation rather than a caption on one, so it may take half.
constexpr int calc_media_overlay_height(const int measured, const int media_height, const int min_height,
                                        const bool panel_is_the_presentation = false)
{
	const auto limit = panel_is_the_presentation ? media_height / 2 : media_height / 4;
	return std::min(measured, std::max(min_height, limit));
}

// The widest fullscreen's stack of panels grows, in logical units: wide enough for a monitor's three voices
// and a tracker's channels side by side, and no wider than a line is comfortably read across.
constexpr int media_stack_max_width = 1120;

// The tallest a description grows in fullscreen's stack, in logical units, before its panel clips it.
constexpr int stack_description_max_height = 240;

// Fullscreen's stack: the panels one above another with the column's one gap between them, no wider than
// media_stack_max_width and centred in avail. Fullscreen does not scroll, so what can give way - a monitor,
// the visualizer, a listing - is fitted to the height. Returns where the stack went.
inline recti layout_media_stack(const std::vector<view_element_ptr>& stack, render::measure_context& mc,
                                const recti avail)
{
	if (stack.empty() || avail.is_empty()) return {};

	const auto width = std::min(avail.width(), core::round(media_stack_max_width * mc.scale_factor));
	const auto left = avail.left + (avail.width() - width) / 2;

	flex_container_layout column;
	column.direction = flex_direction::column;
	column.wrap = flex_wrap::no_wrap;
	column.align_items = flex_align::stretch;
	column.gap.cy = ui::panel_element::spacing;

	const auto block = calc_flex_layout(stack, mc, {width, avail.height()}, column);
	const auto centre = [&avail](const int height)
	{
		return avail.top + std::max(0, avail.height() - height) / 2;
	};

	// A monitor can take less than its slot, giving up a part to fit; the stack closes up behind it and is
	// centred again on what it takes.
	auto top = centre(block.extent.cy);
	auto height = layout_stacked(stack, block.layout_bounds, mc, {left, top});

	if (height < block.extent.cy && centre(height) != top)
	{
		top = centre(height);
		height = layout_stacked(stack, block.layout_bounds, mc, {left, top});
	}

	return {left, top, left + width, top + height};
}

class media_view final : public view_base
{
	df::zoom_view_state _touch_pan_start_zoom;
	using this_type = media_view;

	view_state& _state;
	ui::element_host& _host;

	view_element_ptr _left_arrow_element;
	view_element_ptr _right_arrow_element;
	view_element_ptr _media_owner;
	// What the view shows of the item, by id: the picture it owns alone, or the panel of the stack it is.
	ui::element_id _media = 0;
	view_elements_ptr _controls_element;
	view_element_ptr _description_element;
	display_state_ptr _display;

	// What a selection that is not a picture is shown as: the panels above its selection panel, the panel
	// and its description, centred. Empty while a picture has the screen.
	std::vector<view_element_ptr> _stack;
	bool _is_stack = false;

	sizei _client_extent;

public:
	float overlay_alpha = 1.0f;
	float overlay_alpha_target = 1.0f;

	media_view(view_state& state, ui::element_host& host) :
		_state(state), _host(host),
		_left_arrow_element(
			make_icon_command_link(state, icon_index::left, commands::browse_previous_item, view_element_style::none)),
		_right_arrow_element(
			make_icon_command_link(state, icon_index::right, commands::browse_next_item, view_element_style::none))
	{
	}

	~media_view() override { core::log(__FUNCTION__, "destruct"); }

	recti calc_media_bounds() const { return {0, 0, _client_extent.cx, _client_extent.cy}; }

	// What the view shows of the item, as the last update_media_elements made it, found for this use alone.
	view_element* media_element() const
	{
		if (!_media) return nullptr;
		if (_media_owner && _media_owner->id() == _media) return _media_owner.get();
		for (const auto& e : _stack)
			if (e->id() == _media) return e.get();
		return nullptr;
	}

	// The panels a selection that is not a picture is shown as, in order; empty for a picture.
	const std::vector<view_element_ptr>& stack() const { return _stack; }

	void activate(const sizei extent) override
	{
		_client_extent = extent;
		update_media_elements();
	}

	void deactivate() override {}

	void refresh() override { _state.open(&_host, _state.search(), {}); }

	view_menu context_menu(const pointi /*loc*/) override { return media_view_menu(); }

	// docs/zoom.md#the-wheel: fullscreen has one surface, so the modifier alone chooses which of its axes moves.
	bool mouse_wheel(const pointi loc, const platform::wheel_notch notch) override
	{
		if (!_display) return false;

		// The panel floating over the picture is drawn over it, so while it shows the scrubber in it takes the wheel
		// turned over it first, as it does in Items.
		if (!_is_stack && _controls_element && overlay_alpha_target > 0.0f && !notch.keys.primary() &&
		    !_display->is_zoom_mode() && !_display->comparing() && !_controls_element->bounds.is_empty() &&
		    _controls_element->wheel(loc, {}, notch.delta))
			return true;

		auto* const media = media_element();
		if (media && media->wheel(loc, {}, notch.delta)) return true;

		// A panel that scrolls what it shows - a tracker's pattern - takes the wheel over it; anywhere else
		// on the stack it steps through the items, as it does over a picture.
		if (_is_stack && std::ranges::any_of(_stack, [&](const view_element_ptr& e)
		{ return e.get() != media && e->wheel(loc, {}, notch.delta); }))
		{
			return true;
		}

		const auto magnified = _display->is_temporary_zoom() || _display->is_zoom_mode();

		if (magnified)
		{
			// Horizontal is the secondary axis in every magnified state, inspect zoom included: a tilt is
			// not a magnification gesture, and its steps come from the other accumulator anyway.
			if (notch.is_horizontal())
			{
				_display->active_zoom_pane_at(pointd(loc));
				_display->pan_zoom_by({-notch.delta / 2.0, 0.0});
				return true;
			}

			// Inspect zoom is a gesture the user is already holding, so its wheel adjusts the temporary
			// magnification whatever the modifier says; in durable zoom mode Ctrl is the ladder.
			if (_display->is_temporary_zoom() || notch.keys.primary())
			{
				return step_zoom(loc, notch.steps);
			}
		}
		else if (notch.keys.primary())
		{
			// Not an entry into zoom mode. Consumed so the cheapest possible input cannot reach
			// something else's scale instead.
			return true;
		}

		if (!notch.is_vertical()) return false;
		if (notch.delta == 0) return true;
		_state.select_next(&_host, notch.delta <= 0, false, notch.keys.shift);
		return true;
	}

	bool pinch(const pointi loc, const int steps) override
	{
		return _display && _display->can_zoom() && step_zoom(loc, steps);
	}

	bool step_zoom(const pointi loc, const int steps)
	{
		if (steps == 0) return true;
		_display->active_zoom_pane_at(pointd(loc));
		const auto anchor = _display->zoom_anchor_at(pointd(loc));
		for (auto step = 0; step < std::abs(steps); ++step) _display->adjust_zoom_scale(steps > 0 ? 1 : -1, anchor);
		return true;
	}

	void pan_start(const pointi /*start_loc*/) override
	{
		if (_display) _touch_pan_start_zoom = _display->zoom_state();
	}

	void pan(const pointi start_loc, const pointi current_loc) override
	{
		if (_display && _display->zoom()) _display->pan_zoom(pointd(current_loc - start_loc), _touch_pan_start_zoom);
	}

	void pan_end(const pointi start_loc, const pointi final_loc) override { pan(start_loc, final_loc); }

	bool touch_double_tap(const pointi location) override
	{
		if (!_display || !_display->can_zoom()) return false;
		_display->active_zoom_pane_at(pointd(location));
		if (_display->zoom()) _display->zoom(false);
		else _display->zoom_100(_display->zoom_anchor_at(pointd(location)));
		return true;
	}

	void render(render::draw_context& dc, view_controller* /*controller*/) override
	{
		const auto original_colors = dc.colors;
		dc.colors.overlay_alpha = overlay_alpha;
		dc.colors.bg_alpha = overlay_alpha * 0.55f;

		if (_is_stack)
		{
			// The panels are the presentation, so they never fade as a caption over a picture does.
			for (const auto& e : _stack) e->render(dc, {0, 0});

			dc.colors.alpha = dc.colors.alpha * overlay_alpha;
			_left_arrow_element->render(dc, {0, 0});
			_right_arrow_element->render(dc, {0, 0});
			dc.colors = original_colors;
			return;
		}

		if (auto* const media = media_element())
		{
			// Subtitles rise over the controls only where the controls float over the picture.
			const auto controls_float = _display && !_display->is_zoom_mode() && !_display->comparing() &&
			                            _controls_element && !_controls_element->bounds.is_empty();
			if (_display)
			{
				_display->_overlay_top = controls_float ? _controls_element->bounds.top -
				                                              (_controls_element->padding * dc.scale_factor).cy
				                                        : 0;
			}
			const core::scope_exit clear_overlay_top([this]
			{
				if (_display) _display->_overlay_top = 0;
			});

			media->render(dc, {0, 0});
		}

		if (_display && !_display->is_zoom_mode() && !_display->comparing())
		{
			dc.colors.alpha = dc.colors.alpha * overlay_alpha;

			if (_controls_element && !_controls_element->bounds.is_empty())
			{
				// The overlay is laid out into at most a quarter of the media height, which is less
				// than it measured, so it truncates rather than growing. Without the clip the excess
				// paints over the picture the view exists to show. The clip admits the rounded
				// background the element paints outside its bounds, as the description's does.
				const auto pad = _controls_element->padding * dc.scale_factor;
				const render::scoped_clip clip(dc, _controls_element->bounds.inflate(pad.cx, pad.cy));
				_controls_element->render(dc, {0, 0});
			}
			if (_description_element && !_description_element->bounds.is_empty())
			{
				// The clip caps overlong prose, so it must admit the rounded background the element
				// paints outside its bounds or the panel loses its corners.
				const auto pad = _description_element->padding * dc.scale_factor;
				const render::scoped_clip clip(dc, _description_element->bounds.inflate(pad.cx, pad.cy));
				_description_element->render(dc, {0, 0});
			}

			_left_arrow_element->render(dc, {0, 0});
			_right_arrow_element->render(dc, {0, 0});

			dc.colors.alpha = original_colors.alpha;

			const auto is_slide_show = _display->is_playing_slideshow();

			if (is_slide_show)
			{
				const auto alpha = dc.colors.alpha * (1.0f - dc.colors.overlay_alpha);
				const auto scale_factor = dc.scale_factor;

				auto progress_bounds = calc_media_bounds().inflate(core::round(-20 * scale_factor));
				progress_bounds.top = progress_bounds.bottom - core::round(16 * scale_factor);
				progress_bounds.right = progress_bounds.left + core::round(64 * scale_factor);

				dc.draw_rect(progress_bounds, core::color(ui::style::colors.group_background, alpha * 0.7f));

				auto r = progress_bounds.inflate(core::round(-2 * scale_factor));
				r.right = r.left + core::mul_div(std::min(_display->slideshow_pos(), 1000), r.width(), 1000);
				dc.draw_rect(r, core::color(ui::style::colors.view_selected_background, alpha * 0.7f));
			}
		}

		dc.colors = original_colors;
	}

	void layout(render::measure_context& mc, const sizei extent) override
	{
		_client_extent = extent;

		auto avail_bounds = calc_media_bounds();
		const auto scale_factor = mc.scale_factor;

		if (_is_stack)
		{
			layout_stack(mc, avail_bounds.inflate(core::round(-4 * scale_factor)));
			_host.frame().invalidate();
			return;
		}

		if (!_state.is_full_screen || !_display || !_display->is_one())
		{
			avail_bounds = avail_bounds.inflate(core::round(-4 * scale_factor));
		}

		const int minimum_media_control_width = core::round(32 * 7 * scale_factor);
		// Zoom and compare give the whole client to the media element, as items_view does, so its
		// navigator and rating overlays stay in the client corners after a resize.
		const auto media_owns_client = _display && (_display->is_zoom_mode() || _display->comparing());
		const auto overlay_media_control = media_owns_client ||
		                                   (_display && _display->is_one() &&
		                                    _display->display_item_has_trait(file_traits::hide_overlays));
		auto media_bounds_avail = avail_bounds;
		if (_controls_element) _controls_element->bounds.clear();
		if (_description_element) _description_element->bounds.clear();

		if (avail_bounds.width() > minimum_media_control_width && _controls_element)
		{
			const auto control_limit = avail_bounds.inflate(-mc.padding2);
			const auto panel_gap = mc.padding2;
			const auto controls_width = std::min(control_limit.width(),
			                                     std::max(core::round(360 * scale_factor),
			                                              core::mul_div(control_limit.width(), 5, 11)));
			const auto controls_extent = _controls_element->measure(mc, controls_width);
			// design.md: the overlay identifies rather than summarises, and this is the bound that
			// stops it growing back into a summary as a file turns out to carry more metadata. An item
			// with no picture of its own reserves space for the panel instead of floating over the media,
			// and the panel is then what the view is showing, so it is allowed twice as much.
			const auto panel_is_the_presentation = !overlay_media_control && _display && _display->is_one();
			const auto controls_height = calc_media_overlay_height(controls_extent.cy, avail_bounds.height(),
			                                                       mc.icon_cxy * 2, panel_is_the_presentation);
			const auto controls_left = (control_limit.left + control_limit.right - controls_width) / 2;
			const recti control_bounds{controls_left, control_limit.bottom - controls_height,
			                           controls_left + controls_width, control_limit.bottom};

			_controls_element->layout(mc, control_bounds);

			// The description takes only the free space between the controls and the right edge, so
			// showing one never narrows the controls or moves them.
			auto panel_height = controls_height;
			const auto description_avail = control_limit.right - control_bounds.right - panel_gap;
			const auto min_description_width = core::round(220 * scale_factor);

			if (_description_element && description_avail >= min_description_width)
			{
				const auto description_width = std::min(description_avail, core::round(420 * scale_factor));
				const auto description_extent = _description_element->measure(mc, description_width);
				const auto max_description_height = std::max(core::round(112 * scale_factor),
				                                             avail_bounds.height() / 3);
				const auto description_height = std::min(description_extent.cy, max_description_height);
				const recti description_bounds{control_limit.right - description_width,
				                               control_limit.bottom - description_height, control_limit.right,
				                               control_limit.bottom};
				_description_element->layout(mc, description_bounds);
				panel_height = std::max(panel_height, description_height);
			}

			if (!overlay_media_control)
			{
				media_bounds_avail.bottom = control_limit.bottom - panel_height - mc.padding2;
			}
		}

		const auto arrow_cx = avail_bounds.width() / 17;
		const auto arrow_cy = avail_bounds.height() / 7;
		const auto left_top = (avail_bounds.top + avail_bounds.bottom - arrow_cy) / 2;
		const auto right_top = (avail_bounds.top + avail_bounds.bottom - arrow_cy) / 2;

		_left_arrow_element->layout(mc, recti(avail_bounds.left, left_top, avail_bounds.left + arrow_cx,
		                                      left_top + arrow_cy));
		_right_arrow_element->layout(mc, recti(avail_bounds.right - arrow_cx, right_top, avail_bounds.right,
		                                       right_top + arrow_cy));

		if (!overlay_media_control)
		{
			media_bounds_avail.left += arrow_cx + mc.padding2;
			media_bounds_avail.right -= arrow_cx + mc.padding2;
		}

		if (auto* const media = media_element())
		{
			auto media_bounds = media_bounds_avail;

			if (!media_owns_client)
			{
				const auto media_extent = media->measure(mc, media_bounds_avail.width());
				media_bounds = recti(media_bounds_avail.top_left(), media_extent);

				if (media_bounds.height() < media_bounds_avail.height() ||
				    media_bounds.width() < media_bounds_avail.width())
				{
					media_bounds = center_rect(media_bounds, media_bounds_avail);
				}
				else if (media->flex.shrink > 0.0f && (media_bounds.height() > media_bounds_avail.height() ||
				                                       media_bounds.width() > media_bounds_avail.width()))
				{
					media_bounds = media_bounds_avail;
				}
			}

			media->layout(mc, media_bounds);
		}

		_host.frame().invalidate();
	}

	// The arrows keep the screen's edges, and the stack is centred between them.
	void layout_stack(render::measure_context& mc, const recti avail_bounds)
	{
		const auto arrow_cx = avail_bounds.width() / 17;
		const auto arrow_cy = avail_bounds.height() / 7;
		const auto arrow_top = (avail_bounds.top + avail_bounds.bottom - arrow_cy) / 2;

		_left_arrow_element->layout(mc, recti(avail_bounds.left, arrow_top, avail_bounds.left + arrow_cx,
		                                      arrow_top + arrow_cy));
		_right_arrow_element->layout(mc, recti(avail_bounds.right - arrow_cx, arrow_top, avail_bounds.right,
		                                       arrow_top + arrow_cy));

		auto stack_bounds = avail_bounds.inflate(-mc.padding2);
		stack_bounds.left += arrow_cx;
		stack_bounds.right -= arrow_cx;
		layout_media_stack(_stack, mc, stack_bounds);
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc,
	                                             hit_test_context& ctx) override
	{
		constexpr pointi media_offset{};

		if (_display && (_display->is_zoom_mode() || _display->comparing()))
		{
			auto* const media = media_element();
			return media ? media->controller_from_location(host, loc, media_offset, ctx) : nullptr;
		}

		// The arrows float on the picture, so they are opaque only where they actually answer; asking
		// first and recording the miss is what keeps the picture usable when they are not offered.
		for (auto* const arrow : std::array<view_element*, 2>{_left_arrow_element.get(), _right_arrow_element.get()})
		{
			if (!arrow) continue;
			if (auto controller = arrow->controller_from_location(host, loc, media_offset, ctx)) return controller;
			ctx.passed_over(arrow->bounds);
		}

		if (_is_stack)
		{
			for (const auto& panel : _stack)
			{
				if (panel && ctx.occluded(panel->bounds))
				{
					return panel->controller_from_location(host, loc, media_offset, ctx);
				}
			}

			return nullptr;
		}

		// The panels are drawn backgrounds, so they are opaque throughout: a pointer on one must not
		// reach the picture underneath even where the panel itself answers nothing.
		for (auto* const panel : std::array<view_element*, 2>{_controls_element.get(), _description_element.get()})
		{
			if (panel && ctx.occluded(panel->bounds))
			{
				return panel->controller_from_location(host, loc, media_offset, ctx);
			}
		}

		auto* const media = media_element();
		return media ? media->controller_from_location(host, loc, media_offset, ctx) : nullptr;
	}

	// What the frame hit tests into, among which it finds the element a gesture acts on: the arrows, then the stack,
	// or the panels over the picture and the picture.
	void visit_elements(core::function_ref<void(view_element&, pointi)> visit) override
	{
		for (auto* const arrow : std::array<view_element*, 2>{_left_arrow_element.get(), _right_arrow_element.get()})
			if (arrow) visit(*arrow, {});

		if (_is_stack)
		{
			for (const auto& e : _stack)
				if (e) visit(*e, {});
			return;
		}

		for (auto* const panel : std::array<view_element*, 2>{_controls_element.get(), _description_element.get()})
			if (panel) visit(*panel, {});
		if (auto* const media = media_element()) visit(*media, {});
	}

	// docs/design.md#selection-and-viewing: Escape peels one layer. A region can be drawn here too, so clearing
	// it comes before the unwind ladder that would otherwise leave fullscreen with the rectangle still on the
	// picture.
	bool escape() override
	{
		if (auto* const photo = dynamic_cast<photo_control*>(media_element()); photo && photo->has_region())
		{
			photo->clear_region();
			return true;
		}

		return false;
	}

	void display_changed() override { _state.invalidate_view(view_invalid::view_layout); }

	// The panels on the screen - the selection panel and description over a picture, or the stack - are one stop of
	// the keyboard's, beside the picture, which its own keys zoom and step through. A picture zoomed or compared
	// has the keyboard alone.
	std::vector<keyboard_region> keyboard_regions() override
	{
		if (_display && (_display->is_zoom_mode() || _display->comparing())) return {};

		std::vector<view_element*> roots;
		if (_is_stack)
		{
			roots.reserve(_stack.size());
			for (const auto& e : _stack)
				if (e) roots.push_back(e.get());
		}
		else
		{
			if (auto* const media = media_element()) roots.push_back(media);
			if (_controls_element) roots.push_back(_controls_element.get());
			if (_description_element) roots.push_back(_description_element.get());
		}
		return {{keyboard_area::media, std::move(roots), {}, calc_media_bounds(), {}}};
	}

	void update_media_elements() override;

	void broadcast_event(const view_element_event& event) const override
	{
		if (_left_arrow_element) _left_arrow_element->dispatch_event(event);
		if (_right_arrow_element) _right_arrow_element->dispatch_event(event);

		// The stack holds the panel, its description and the media with whatever else stands above them.
		if (_is_stack)
		{
			for (const auto& e : _stack) e->dispatch_event(event);
			return;
		}

		if (_controls_element) _controls_element->dispatch_event(event);
		if (_description_element) _description_element->dispatch_event(event);
		if (auto* const media = media_element()) media->dispatch_event(event);
	}
};

// What the window shows on another screen (docs/design.md#another-screen): the selection's media alone filling it - a
// photo, a video, a running Commodore 64, a pair compared, a collage - or for anything else the stack of panels
// fullscreen shows, without the selection panel, which the window beside it shows. It takes no keyboard, and its
// picture follows the window's selection and playback; a photo zooms there apart from the window. Close fades in at
// its top right while the pointer moves over it. Where the option asks, a photo or a video has a line under it naming
// when, where and who, which fades as fullscreen's panel does.
class presentation_view final : public view_base
{
	view_state& _state;
	ui::element_host& _host;
	display_state_ptr _display;
	view_element_ptr _media_owner;
	// What the view shows of the item, by id: the picture it owns alone, or the panel of the stack it is.
	ui::element_id _media = 0;
	std::vector<view_element_ptr> _stack;
	bool _is_stack = false;

	ui::animate_alpha _close_alpha;
	recti _close_bounds;
	bool _close_hover = false;
	double _pointer_moved_at = 0.0;
	// How long the pointer rests before Close fades out again.
	static constexpr double close_rest_seconds = 3.0;

	// The picture's line, empty where there is none, where it is drawn, and how far it has faded in.
	std::string _caption;
	recti _caption_bounds;
	ui::animate_alpha _caption_alpha;

	void show_close(const bool show)
	{
		const auto target = show ? 1.0f : 0.0f;
		if (_close_alpha.target() == target) return;
		_close_alpha.target(target);
		ui::animate(this, [this]
		{
			const auto moving = _close_alpha.step();
			_host.frame().invalidate();
			return moving;
		});
		_host.invalidate(ui::host_invalid::animations);
	}

	void show_caption(const bool show)
	{
		const auto target = show ? 1.0f : 0.0f;
		if (_caption_alpha.target() == target) return;
		_caption_alpha.target(target);
		ui::animate(&_caption_alpha, [this]
		{
			const auto moving = _caption_alpha.step();
			_host.frame().invalidate();
			return moving;
		});
		_host.invalidate(ui::host_invalid::animations);
	}

public:
	presentation_view(view_state& state, ui::element_host& host) : _state(state), _host(host) {}

	~presentation_view() override
	{
		ui::stop_animation(this);
		ui::stop_animation(&_caption_alpha);
	}

	// What the view shows of the item, found for this use alone.
	view_element* media_element() const
	{
		if (!_media) return nullptr;
		if (_media_owner && _media_owner->id() == _media) return _media_owner.get();
		for (const auto& e : _stack)
			if (e->id() == _media) return e.get();
		return nullptr;
	}

	const std::vector<view_element_ptr>& stack() const { return _stack; }
	recti close_bounds() const { return _close_bounds; }
	float close_alpha() const { return _close_alpha.val(); }
	const std::string& caption() const { return _caption; }
	recti caption_bounds() const { return _caption_bounds; }

	void activate(const sizei /*extent*/) override { update_media_elements(); }
	void deactivate() override {}
	void refresh() override {}

	// Nothing to offer: the window beside it has the commands.
	view_menu context_menu(const pointi /*loc*/) override { return {}; }

	void update_media_elements() override;

	void layout(render::measure_context& mc, const sizei extent) override
	{
		const recti avail{0, 0, extent.cx, extent.cy};
		const auto close_size = mc.icon_cxy + mc.padding2 * 2;
		const auto close_edge = mc.padding2 * 2;
		_close_bounds = recti(extent.cx - close_edge - close_size, close_edge, extent.cx - close_edge,
		                      close_edge + close_size);

		// The caption is one line across the foot of the screen, as wide as its words, to be read from the sofa.
		_caption_bounds = {};
		if (!_caption.empty())
		{
			const auto edge = mc.padding2 * 4;
			const auto pad = mc.padding2;
			const auto widest = std::max(0, extent.cx - edge * 2);
			const auto words = mc.measure_text(_caption, render::font_face::title, render::text_style::single_line,
			                                   std::max(0, widest - pad * 2));
			const auto width = std::min(widest, words.cx + pad * 2);
			const auto height = words.cy + pad;
			const auto left = (extent.cx - width) / 2;
			_caption_bounds = recti(left, extent.cy - edge - height, left + width, extent.cy - edge);
		}

		if (_is_stack)
		{
			layout_media_stack(_stack, mc, avail.inflate(-mc.padding2));
		}
		else if (auto* const media = media_element())
		{
			// A photo takes the screen, which it zooms in; anything else is of its own shape, centred, as fullscreen
			// places it, but for a comparison, which takes the screen.
			auto media_bounds = avail;

			if (!dynamic_cast<const photo_control*>(media) && !(_display && _display->comparing()))
			{
				const auto extent_wanted = media->measure(mc, avail.width());
				media_bounds = recti(avail.top_left(), extent_wanted);
				if (media_bounds.height() < avail.height() || media_bounds.width() < avail.width())
					media_bounds = center_rect(media_bounds, avail);
				else if (media->flex.shrink > 0.0f) media_bounds = avail;
			}

			media->layout(mc, media_bounds);
		}

		_host.frame().invalidate();
	}

	void render(render::draw_context& dc, view_controller* /*controller*/) override
	{
		if (_is_stack)
		{
			for (const auto& e : _stack) e->render(dc, {0, 0});
		}
		else if (auto* const media = media_element())
		{
			// Subtitles rise clear of the caption as it fades in, as they rise clear of fullscreen's panel.
			if (_display)
			{
				_display->_other_overlay_top = _caption_bounds.is_empty() ? 0 : _caption_bounds.top - dc.padding2;
				_display->_other_overlay_alpha = _caption_alpha.val();
			}
			const core::scope_exit clear_overlay_top([this]
			{
				if (_display) _display->_other_overlay_top = 0;
			});

			media->render(dc, {0, 0});
		}

		if (const auto alpha = _caption_alpha.val() * dc.colors.alpha; alpha > 0.0f && !_caption_bounds.is_empty())
		{
			// Quiet: light words on a soft shade, which read on a bright picture as on the black round one.
			dc.draw_rounded_rect(_caption_bounds, core::color(0.0f, 0.0f, 0.0f, alpha * 0.45f), dc.padding1);
			dc.draw_text(_caption, _caption_bounds, render::font_face::title, render::text_style::single_line_center,
			             core::color(1.0f, 1.0f, 1.0f, alpha * 0.9f), {});
		}

		if (const auto alpha = _close_alpha.val() * dc.colors.alpha; alpha > 0.0f && !_close_bounds.is_empty())
		{
			// Grey, so it reads on the black round a picture as well as on the picture.
			const auto shade = _close_hover ? 0.38f : 0.25f;
			dc.draw_rounded_rect(_close_bounds, core::color(shade, shade, shade, alpha * 0.85f), dc.padding1);
			xdraw_icon(dc, icon_index::close, _close_bounds, core::color(1.0f, 1.0f, 1.0f, alpha), {});
		}
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc,
	                                             hit_test_context& ctx) override
	{
		// Close answers wherever it is, faded in or not: a pointer over it has shown it, and it stays while the pointer
		// rests there - so nothing beneath may hold the pointer as it reaches Close.
		if (ctx.occluded(_close_bounds))
		{
			return make_other_screen_close_controller(host, _state, _close_bounds);
		}

		if (_is_stack)
		{
			for (const auto& e : _stack)
			{
				if (e && ctx.occluded(e->bounds)) return e->controller_from_location(host, loc, {}, ctx);
			}
		}
		else if (auto* const media = media_element(); media && ctx.occluded(media->bounds))
		{
			return media->controller_from_location(host, loc, {}, ctx);
		}

		return nullptr;
	}

	// What the frame hit tests into, among which it finds the element a gesture acts on: the stack, or the picture.
	void visit_elements(core::function_ref<void(view_element&, pointi)> visit) override
	{
		if (_is_stack)
		{
			for (const auto& e : _stack)
				if (e) visit(*e, {});
		}
		else if (auto* const media = media_element())
		{
			visit(*media, {});
		}
	}

	// The wheel zooms a photo here about the pointer, a notch a step of the window's ladder, and a tilt moves it.
	bool mouse_wheel(const pointi loc, const platform::wheel_notch notch) override
	{
		auto* const media = media_element();
		if (_is_stack || !_display || !_display->other_screen_zooms() || !media || !media->bounds.contains(loc))
			return false;

		if (notch.is_horizontal())
		{
			if (_display->other_zoom_magnified())
				_display->pan_other_zoom({notch.delta / 2.0, 0.0}, _display->other_zoom_state());
			return true;
		}

		const auto anchor = pointd(loc - media->bounds.top_left());
		for (auto i = 0; i < std::abs(notch.steps); ++i) _display->step_other_zoom(notch.steps > 0 ? 1 : -1, anchor);
		_host.invalidate(ui::host_invalid::controller);
		return true;
	}

	void pointer_moved(const pointi loc) override
	{
		_pointer_moved_at = core::now();
		if (const auto hover = _close_bounds.contains(loc); hover != _close_hover)
		{
			_close_hover = hover;
			_host.frame().invalidate();
		}
		show_close(true);
	}

	void pointer_left() override
	{
		_close_hover = false;
		show_close(false);
	}

	// Close fades out once the pointer has rested a moment, unless it rests on Close. The caption shows while
	// fullscreen's panel would, and fades out as it does.
	void tick(const double time_now)
	{
		if (_close_alpha.target() > 0.0f && !_close_hover && time_now - _pointer_moved_at > close_rest_seconds)
			show_close(false);
		show_caption(!_caption.empty() && _state.other_screen_caption_shown());
	}

	void broadcast_event(const view_element_event& event) const override
	{
		if (_is_stack)
		{
			for (const auto& e : _stack) e->dispatch_event(event);
		}
		else if (auto* const media = media_element())
		{
			media->dispatch_event(event);
		}
	}
};
