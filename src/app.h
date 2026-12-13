// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Main application frame and view management. Contains the app_frame class which
// orchestrates the UI, handles commands, manages views, and coordinates background tasks.

#pragma once

#include "libdesktop/ui/app_bars.h"
#include "libdesktop/ui/menu_bar.h"
#include "libdesktop/ui/pane.h"
#include "model_display.h"
#include "model_tile_cache.h"
#include "app_commands.h"
#include "app_record.h"
#include "app_tutorial.h"
#include "app_search.h"

class sidebar_host;
class app_logo_element;
class view_state;
class edit_view_controls;
class items_view;
class selector_view;
class edit_view;
class movie_view;
class media_view;
class presentation_view;
class rename_view;
class batch_tool_view;
class sync_view;
class tags_view;
class tag_review_view;
class import_view;
class locate_view;
class explore_view;
class faces_view;
class options_view;
class view_controls_host;
class diffractor_agent;

namespace ui
{
	class agent_host;
}

using view_controls_host_ptr = std::unique_ptr<view_controls_host>;

constexpr std::array media_volumes = {999, 777, 555, 333, 0};
extern icon_index volumes_icons[5];

std::vector<std::pair<std::string_view, std::string>> calc_app_info(const index_state& index, bool include_state);
bool is_app_installed();
// The translation setting.language names, from the languages folder beside the program, as the window starts with it:
// the words it shows, and those a name template makes. Nothing for English.
void load_setting_language();

inline float command_progress_alpha(const bool active, const int64_t total, const int64_t now_ms)
{
	if (!active || total != 0) return 1.0f;
	if (!render::animations_enabled()) return 0.65f;

	constexpr int64_t period_ms = 1200;
	constexpr double pi = 3.14159265358979323846;
	const auto phase = static_cast<double>(now_ms % period_ms) / period_ms;
	return 0.45f + 0.35f * static_cast<float>((std::sin(phase * pi * 2.0) + 1.0) / 2.0);
}

inline bool command_progress_needs_animation(const bool active, const int64_t total)
{
	return render::animations_enabled() && active && total == 0;
}

// What each tick repaints on the status's behalf: the status bar while an open-ended run pulses in it,
// and the view while debug overlays are drawn over it.
struct status_repaint
{
	bool status_bar = false;
	bool view = false;
};

inline status_repaint status_repaints(const bool progress_active, const int64_t progress_total,
                                      const bool show_debug_info)
{
	return {command_progress_needs_animation(progress_active, progress_total), show_debug_info};
}

// One part of a bar as arrange_bar sees it.
// The bars' parts are arranged by libdesktop's rules (ui/app_bars.h), which ImageWalker and Potato share.
using ui::arrange_bar;
using ui::bar_alignment;
using ui::bar_arrangement;
using ui::bar_slot;

// Whether a focused control is worked by key, which is then the control's before any meaning the view gives it:
// Enter for a button or a toolbar, Space for any control, and the arrows, Home, End, Page Up and Page Down a
// toolbar, slider or radio group moves by. Enter on any other control still submits a task, as Enter in a dialog
// presses its default button, and a control that takes typing has had every key it edits with already.
bool control_takes_key(const ui::control& c, platform::key key, platform::key_state keys);

// Defined in app.cpp so callers do not need the whole sidebar header for the logo lockup.
view_element_ptr create_app_logo_element(view_state& s, render::font_face font, bool interactive, bool show_plasma,
                                         double logo_scale, const view_element_options& options);

class view_frame;
class bar_frame;
class app_frame;

// The panes of the window and of the view frame, each owning the host that draws in it.
using view_pane = ui::pane_of<view_frame>;
using bar_pane = ui::pane_of<bar_frame>;

// The window held while the shell copies or moves files: the view says what is under way, and the window takes no
// input until it is done. Kept on the stack of the operation, which the window outlives.
class shell_file_operation_ui final : core::no_copy
{
	view_frame& _view;
	ui::frame& _main_frame;

public:
	shell_file_operation_ui(view_frame& view, ui::frame& main_frame);
	~shell_file_operation_ui();
};

// A region of the window that shows a view: the main view, with the panel of its controls beside it and the strip
// of thumbnails under it where the view has them; the strip itself; or the view on another screen. It draws in a pane
// of whatever holds it - the window's tree, the main view's frame for the strip, the other screen's window - and the
// pane owns it. It owns the strip's pane, which it places as an element of its own tree, and draws the panel, which
// is the view's. The view it shows is the application's, which outlives it: it asks whoever made it which view that
// is each time it needs it.
class view_frame final : public view_host
{
public:
	using this_type = view_frame;

	// The pane it draws in, which owns it.
	ui::pane& _pane;
	app_frame& _app;
	view_state& _state;
	// The view shown, as whoever made the frame names it now.
	std::function<view_base&()> _shown;

	pointi _pan_start_loc;

	// Where the view is drawn: the frame, less the panel, the splitter and the strip.
	recti _view_bounds;

	// Whether the panel of the view's controls is the whole frame - Options has nothing beside it. The panel is the
	// view's, which owns it and makes it again as it needs: the frame reaches it through the view (panel()).
	bool _panel_fills = false;

	// The pane of the strip of thumbnails under the view, this frame's own, where it has one: placed where its
	// layout says, shown where wanted.
	std::unique_ptr<view_pane> _strip;
	bool _strip_wanted = false;

	// Told as the keyboard comes to or leaves the view or a control of its panel.
	std::function<void(bool, ui::control*)> focus_listener;

	// Whether a press gives the frame the keyboard. The strip's does not: a press there picks an item and leaves
	// the keyboard where it was, as a press on a toolbar does.
	bool _press_takes_keyboard = true;

	// The drawn part the keyboard is on, when it is on neither the view's own content nor a control of the panel:
	// the area that holds it, which part of which element - by its id, as a rebuild replaces the element, and one
	// made where it was is another - and where it was last found. A part that has gone is followed to the part now
	// nearest where it was, unless pressing it took it away, which leaves the keyboard on the view.
	struct keyboard_focus
	{
		keyboard_area area = keyboard_area::view;
		ui::element_id element = 0;
		int index = 0;
		recti bounds;
		bool pressed = false;
	} _keyboard;

	// Whether the keyboard has moved since the pointer last pressed, so the view's own content shows the ring too.
	bool _keyboard_cues = false;

	// The element of the view's own content the gesture last found under the pointer acts on, by id: the one element of
	// that content the frame offers among its own (visit_elements).
	ui::element_id _gesture_target = 0;

	// The strip between the view and the panel, dragged to share the width between them. Written only by
	// layout, so a drag can map a pointer back to the proportion stored for the view.
	struct splitter_t
	{
		recti bounds;
		int width = 0;
		int min_pane = 0;
		int min_other = 0;
		bool tracking = false;
	} _splitter;

	// The horizontal strip between the view and the bottom thumbnail strip, dragged to resize the strip.
	splitter_t _strip_splitter;

	bool _control_down = false;

	// Wheel accumulation happens once, here, rather than in each consumer. Two remainders per axis
	// because the two answers are quantised differently: whole detents for the surfaces that move by
	// detent, whole logical units for the ones that scroll.
	struct wheel_accumulator
	{
		double steps = 0.0;
		double scroll = 0.0;
	};

	wheel_accumulator _wheel_vertical;
	wheel_accumulator _wheel_horizontal;
	double _wheel_pending_pinch = 0.0;

	// How a view frame in the window looks: the view's colours, drawn by the GPU, and a press on it takes the
	// keyboard and files dropped on it are taken.
	static ui::frame_style view_style()
	{
		ui::frame_style fs;
		fs.hardware_accelerated = true;
		fs.colors = {ui::style::colors.view_background, ui::style::colors.view_text,
		             ui::style::colors.view_selected_background};
		fs.can_focus = true;
		fs.can_drop = true;
		return fs;
	}

	// How the view on another screen looks: black behind what it shows, as fullscreen is.
	static ui::frame_style presentation_style()
	{
		ui::frame_style fs;
		fs.hardware_accelerated = true;
		fs.colors = {core::rgba(0, 0, 0), ui::style::colors.view_text, ui::style::colors.view_selected_background};
		return fs;
	}

	// Made by its pane, which is given the style it is drawn in.
	view_frame(ui::pane& pane, app_frame& app, view_state& s, std::function<view_base&()> shown) :
		_pane(pane), _app(app), _state(s), _shown(std::move(shown))
	{
	}

	~view_frame() override;

	ui::frame& frame() const override { return _pane.frame(); }

	// The view shown now: never none, since a frame with no view has nothing useful to become.
	view_base& view() const { return _shown(); }

	// The strip, which only the main view's frame has.
	view_frame& strip() const { return _strip->host(); }

	// A device reporting whole detents and one reporting fractions of them reach the view as the same
	// thing: both remainders are carried, so a touchpad accumulates instead of being divided to
	// nothing, and neither answer can be rounded away twice on the way through.
	bool dispatch_wheel(const pointi loc, const int delta, const platform::key_state keys,
	                    const platform::wheel_axis axis, wheel_accumulator& pending)
	{
		const platform::wheel_notch notch{axis, platform::accumulate_wheel_steps(pending.steps, delta),
		                                  platform::accumulate_wheel_steps(pending.scroll, delta / 2.0, 1.0), keys};

		if (notch.steps == 0 && notch.delta == 0) return false;
		return view().mouse_wheel(loc, notch);
	}

	void tick()
	{
		if (auto* const c = active_controller())
		{
			c->send_event(ui::tick_event{});
		}

		sync_modifier_cursor();
	}

	// zoom.md: cursor state follows state rather than waiting for the next pointer move. Ctrl is what
	// arms drawing a region, and a held pointer produces no event that would otherwise re-ask.
	// key_down calls this on the press so the change is immediate; the tick covers the release, for
	// which there is no key event at all.
	void sync_modifier_cursor()
	{
		const auto control_down = platform::current_key_state().primary();
		if (_control_down == control_down) return;
		_control_down = control_down;
		if (_hover && active_controller()) update_cursor();
	}

	bool is_occluded() const { return frame().is_occluded(); }

	void invalidate_controller()
	{
		_controller_invalid = true;
		update_controller(frame().cursor_location());
	}

	// The panel of the view's controls beside it, the view's own; none for a view without one.
	view_controls_host* panel() const { return view().panel(); }
	// The view has made its panel again, or shows another view: what the frame keeps of the old - the gesture
	// under the pointer, a splitter's drag - goes, and fills says whether the new is the whole frame.
	void panel_changed(bool fills);
	bool in_panel(pointi loc) const;
	bool in_view(const pointi loc) const { return _view_bounds.contains(loc); }
	void drag_splitter(pointi loc);
	void drag_strip_splitter(pointi loc);

	// The groups of drawn parts in the frame - the view's, then its panel's - and those of one area, where they are
	// drawn now.
	std::vector<keyboard_region> keyboard_regions() const;
	std::optional<keyboard_region> keyboard_region_of(keyboard_area area) const;
	std::vector<keyboard_part> keyboard_parts(keyboard_area area) const;
	// The part the keyboard is on, where it is drawn now; none while the keyboard is on the view's own content.
	std::optional<keyboard_part> focused_part();
	// Puts the keyboard on a part, brought into view, or with none on the view's own content.
	void keyboard_to(keyboard_area area, const keyboard_part* part);
	// The keys of the part the keyboard is on: the arrows, Home and End move it among its group, Enter and Space
	// press it, and Escape takes the keyboard back to the view - except from the panel, a task's dialog, where
	// Escape keeps its meaning for the task.
	bool keyboard_part_key_down(platform::key key, platform::key_state keys);
	void draw_keyboard_focus(render::draw_context& dc);

	// A press on the view gives it the keyboard; one between the panel's controls, or on the splitter beside
	// them, leaves the keyboard where it was, as it did when the panel was a window of its own.
	bool takes_keyboard_at(const pointi loc) const override
	{
		return _press_takes_keyboard && !in_panel(loc) && !_splitter.bounds.contains(loc) &&
		       !_strip_splitter.bounds.contains(loc);
	}

	void on_window_layout(render::measure_context& mc, sizei extent, bool is_minimized) override;
	void on_window_paint(render::draw_context& dc) override;

	// The trees the frame serves as a window serves its own - the strip, and the panel, whose controls take the pointer
	// and the keyboard - and of the view's own content only what the gesture under the pointer acts on.
	void visit_elements(core::function_ref<void(view_element&, pointi)> visit) override;

	bool on_event(const ui::frame_event& event) override
	{
		return ui::dispatch_or(event, [this](const ui::frame_event& e) { return view_host::on_event(e); },
		                       [this](const ui::tick_event&) { tick(); }, [this](const ui::wheel_event& e) -> bool
		{ return on_wheel(e); }, [this](const ui::pointer_down_event& e) { on_pointer_down(e); },
		                       [this](const ui::pointer_up_event& e) { on_pointer_up(e); },
		                       [this](const ui::pointer_move_event& e) { on_pointer_move(e); },
		                       [this](const ui::pointer_leave_event& e) { on_pointer_leave(e); },
		                       [](const ui::key_event&) -> bool { return false; },
		                       [this](const ui::gesture_event& e) -> bool
		{
			return std::visit(core::overloaded{
								  [this](const ui::pinch_gesture& g) { return on_pinch(g.loc, g.delta, g.begins); },
								  [this](const ui::pan_gesture& g)
			{
				if (g.phase == ui::gesture_phase::begin) pan_start(g.start);
				else if (g.phase == ui::gesture_phase::end) pan_end(g.start, g.current);
				else pan(g.start, g.current);
				return true;
			},
								  [this](const ui::double_tap_gesture& g) { return touch_double_tap(g.loc); },
							  },
			                  e.detail);
		}, [this](const ui::focus_changed_event& e)
		{ focus_changed(e.has_focus, e.child); }, [this](const ui::drag_leave_event&) { drag_leave(); });
	}

	bool on_wheel(const platform::wheel_event& e);

	bool on_pinch(const pointi loc, const int delta, const bool begins)
	{
		if (begins) _wheel_pending_pinch = 0.0;
		const auto steps = platform::accumulate_wheel_steps(_wheel_pending_pinch, delta);
		const auto handled = steps != 0 && in_view(loc) && view().pinch(loc, steps);
		update_controller(loc);
		return handled;
	}

	// The view sees a left press before the controller does, so it can release text focus the press
	// did not land in. A rendered edit that kept focus would swallow every keyboard command. A press
	// also takes the keyboard off any drawn part, as it takes it off the panel's controls.
	void on_pointer_down(const platform::pointer_event& e)
	{
		if (e.button == platform::pointer_button::left)
		{
			_keyboard_cues = false;
			if (_keyboard.area != keyboard_area::view) keyboard_to(keyboard_area::view, nullptr);
			if (in_view(e.loc)) view().mouse_down(e.loc);
		}
		view_host::on_event(ui::pointer_down_event{e});
	}

	// The side buttons go back and forward through the history.
	void on_pointer_up(const platform::pointer_event& e)
	{
		if (e.button == platform::pointer_button::x1) _state.browse_back(this);
		else if (e.button == platform::pointer_button::x2) _state.browse_forward(this);
		view_host::on_event(ui::pointer_up_event{e});
	}

	void on_pointer_move(const platform::pointer_event& e)
	{
		view().pointer_moved(e.loc);
		view_host::on_event(ui::pointer_move_event{e});
	}

	void on_pointer_leave(const platform::pointer_event& e)
	{
		view().pointer_left();
		view_host::on_event(ui::pointer_leave_event{e});
	}

	bool is_caption_area(const pointi loc) const override { return in_view(loc) && view().is_caption_area(loc); }

	void pan_start(const pointi start_loc)
	{
		_pan_start_loc = start_loc;
		if (in_view(start_loc)) view().pan_start(_pan_start_loc);
	}

	void pan(const pointi /*start_loc*/, const pointi current_loc)
	{
		if (in_view(_pan_start_loc)) view().pan(_pan_start_loc, current_loc);
	}

	void pan_end(const pointi /*start_loc*/, const pointi final_loc)
	{
		if (in_view(_pan_start_loc)) view().pan_end(_pan_start_loc, final_loc);
	}

	bool touch_double_tap(const pointi location) { return in_view(location) && view().touch_double_tap(location); }

	// The view has the keyboard while the frame does and none of the panel's controls holds it.
	void focus_changed(bool has_focus, ui::control* child);

	// What a dialog or a menu the view opens is owned by: the application's window.
	ui::frame& owner() override;

	void controller_changed() override { _state.invalidate_view(view_invalid::tooltip); }

	// The splitter, the panel or the view, whichever holds loc; each answers within its own region.
	view_controller_ptr controller_from_location(pointi loc, hit_test_context& ctx) override;

	// at is in this frame's pixels; the menu opens where it is on the screen, a pane's client pixels being its
	// window's moved by where the pane is in it.
	void track_menu(const recti at, const std::vector<ui::command_ptr>& commands) override
	{
		auto& f = frame();
		_state.track_menu(f, at.offset(f.client_to_screen({})), commands);
	}

	// Laid out again, which the frame does with its panes.
	void layout() const { frame().layout(); }

	void invalidate_element(const view_element& /*e*/) override { frame().invalidate(); }

	std::string _status_title;
	std::string _status_text;
	int _status_padding = 8;

	void update_status(std::string_view title, std::string_view text, int spacing = 8);
	void clear_status();
	void draw_status(render::draw_context& dc) const;
	void redraw_now() const { frame().redraw_now(); }

	platform::drop_effect drag_over(const platform::clipboard_data& data, const platform::key_state keys,
	                                const pointi loc) override
	{
		auto result = platform::drop_effect::none;

		// The Movie timeline is a document, so a drop adds to the movie rather than opening a file
		// or copying one into a folder. It is answered before anything else because none of the
		// questions below - is this over the items, is there a save path - mean anything there.
		if (_state.view_mode() == view_type::movie)
		{
			if (data.has_drop_files())
			{
				update_status(tt.command_movie_add, data.files_description().first_name);
				view().drag_paths_over(loc);
				result = platform::drop_effect::copy;
			}
			else
			{
				view().drag_paths_over(std::nullopt);
			}

			return result;
		}

		if (df::dragging_items == 0)
		{
			if (view().is_over_items(loc))
			{
				const auto has_save_path = _state.search().is_showing_folder();

				if (has_save_path)
				{
					if (data.has_drop_files())
					{
						const auto dest_path = _state.save_path();
						const auto desc = data.files_description();
						const auto is_copy = !keys.shift && (keys.control ||
						                                     desc.preferred_drop_effect == platform::drop_effect::copy);

						update_status(is_copy ? tt.platform_text.menu_copy : tt.menu_move,
						              std::format("{}\n{}\n{}", desc.first_name, tt.copy_to_join, dest_path.text()));

						result = is_copy ? platform::drop_effect::copy : platform::drop_effect::move;
					}
					else if (data.has_bitmap())
					{
						update_status(tt.save_new_photo, {});
						result = platform::drop_effect::copy;
					}
				}
			}
			else if (data.has_drop_files())
			{
				update_status(tt.open_title, data.first_path().str());
				result = platform::drop_effect::link;
			}
		}

		return result;
	}

	platform::drop_effect drag_drop(platform::clipboard_data& data, const platform::key_state keys,
	                                const pointi loc) override
	{
		auto result = platform::drop_effect::none;

		if (_state.view_mode() == view_type::movie)
		{
			if (data.has_drop_files() && view().drop_paths(data.drop_paths(), loc))
			{
				result = platform::drop_effect::copy;
			}

			drag_leave();
			return result;
		}

		if (df::dragging_items == 0)
		{
			if (view().is_over_items(loc))
			{
				const auto has_save_path = _state.search().is_showing_folder();

				if (has_save_path)
				{
					if (data.has_drop_files())
					{
						const auto save_path = _state.save_path();
						const auto desc = data.files_description();
						const auto is_copy = !keys.shift && (keys.control ||
						                                     desc.preferred_drop_effect == platform::drop_effect::copy);
						const auto drop_action = is_copy ? platform::drop_effect::copy : platform::drop_effect::move;

						// What a drop is given, read before it runs, as a move takes them away.
						const auto given = data.drop_paths();
						const auto given_is_folder = folders_among(given);

						detach_file_handles detach(_state);
						shell_file_operation_ui processing(*this, owner());
						const auto drop_result = data.drop_files(save_path, drop_action);

						if (drop_result.success())
						{
							record_dropped_files(_state,
							                     is_copy ? icon_index::copy_to_folder : icon_index::move_to_folder,
							                     is_copy ? tt.command_copy.sv() : tt.command_move.sv(), given,
							                     given_is_folder, drop_result.created_files, !is_copy);
							if (!drop_result.created_files.files.empty() || !drop_result.created_files.folders.empty())
								detach.keep_display_closed();
							_state.open(this, _state.search(), make_unique_paths(drop_result.created_files));
							result = drop_action;
						}
					}
					else if (data.has_bitmap())
					{
						// Saved as a pasted picture is: as PNG, which loses nothing of it.
						const auto save_result = data.save_bitmap(_state.save_path(), std::string(tt.dropped_file_name),
						                                          true);

						if (save_result.success())
						{
							result = platform::drop_effect::copy;
							_state.open(this, _state.search(), make_unique_paths(save_result.created_files));
						}
					}
				}
			}
			else if (data.has_drop_files())
			{
				const auto path = data.first_path();
				_state.open(this, path);
				result = platform::drop_effect::link;
			}
		}

		drag_leave();
		return result;
	}

	void drag_leave()
	{
		clear_status();
		view().drag_paths_over(std::nullopt);
	}

	void invalidate_view(const view_invalid invalid) override { _state.invalidate_view(invalid); }
};

// The window's title bar along its top, or its status bar along its base: it draws in a pane of the window's tree,
// which owns it and which the application owns, on the CPU renderer apart from the view, so a bar that changes draws
// itself alone. The application lays it out, draws it and answers its pointer in the bar's own coordinates; the
// address box, the filter, the item size and the toolbars the views declare are its controls, which the application
// owns too.
class bar_frame final : public ui::frame_host
{
public:
	enum class kind
	{
		title,
		status
	};

	// The pane it draws in, which owns it.
	ui::pane& _pane;
	app_frame& _app;
	const kind _kind;
	sizei _extent;
	// What the bar shows now, in the order Tab visits it.
	std::vector<ui::control*> _controls;
	// Whether the title saw the press its next release ends.
	bool _title_pressed = false;

	// Made by its pane, which is given style().
	bar_frame(ui::pane& pane, app_frame& app, const kind k) : _pane(pane), _app(app), _kind(k) {}

	ui::frame& frame() const { return _pane.frame(); }

	// In the toolbars' colours.
	static ui::frame_style style()
	{
		ui::frame_style fs;
		fs.colors = {ui::style::colors.toolbar_background, ui::style::colors.view_text,
		             ui::style::colors.view_selected_background};
		return fs;
	}

	void on_window_layout(render::measure_context& mc, sizei extent, bool is_minimized) override;
	void on_window_paint(render::draw_context& dc) override;
	void visit_elements(core::function_ref<void(view_element&, pointi)> visit) override;
	bool is_caption_area(pointi loc) const override;
	bool on_event(const ui::frame_event& e) override;
	void on_pointer_move(const platform::pointer_event& /*e*/);
	void on_pointer_leave(const platform::pointer_event& /*e*/);
	void on_pointer_down(const platform::pointer_event& /*e*/);
	void on_pointer_up(const platform::pointer_event& /*e*/);
	void focus_changed(bool has_focus, ui::control* child);
	void command_hover(const ui::command_ptr& c, recti window_bounds);
	std::vector<ui::command_ptr> menu(pointi loc) override;
};

// What the window shows on another screen: a window of its own there, which the application's window makes and the
// application owns while it shows, holding one pane over all of it, which owns the frame the presentation is shown
// in. It owns the pane and the presentation view, which goes before the pane it draws in, and the window goes before
// both.
class other_screen final : public ui::frame_host
{
	std::unique_ptr<view_pane> _pane;
	std::unique_ptr<presentation_view> _view;
	ui::frame_ptr _window;

public:
	other_screen(app_frame& app, view_state& s, ui::frame& owner);
	~other_screen() override;
	other_screen(const other_screen&) = delete;
	other_screen& operator=(const other_screen&) = delete;

	view_frame& pane() const { return _pane->host(); }
	presentation_view& view() const { return *_view; }
	// The window on the other screen; ui::no_frame() where it could not be made.
	ui::frame& window() const { return _window ? *_window : ui::no_frame(); }

	void on_window_layout(render::measure_context& mc, sizei extent, bool is_minimized) override;
	void on_window_paint(render::draw_context& /*dc*/) override {}
	void visit_elements(core::function_ref<void(view_element&, pointi)> visit) override { visit(*_pane, {}); }
};

struct lerp_animate
{
	int val = 0;
	int target = 0;

	bool step()
	{
		if (val != target)
		{
			const auto step = (target - val) / 2;
			val = step == 0 ? target : val + step;
			return true;
		}

		return false;
	}

	core::color32 lerp(const core::color32& c1, const core::color32& c2) const
	{
		return val == 0 ? c1 : core::lerp(c1, c2, val);
	}
};

// The application: its model, its workers, and its window, of which it is the host. It owns everything the window
// shows - the three panes of the window's tree and the views - and they refer back to it, which outlives them.
// frame_host, the base it is deleted through, comes first so that it starts the object (platform::deferred_deletion).
class app_frame final : public ui::frame_host, public state_strategy, public async_strategy, public ui::app
{
public:
	using this_type = app_frame;

	location_cache _locations;
	index_state _item_index;
	std::shared_ptr<av_player> _player;
	view_state _state;
	edit_view_state _edit_view_state;
	movie_view_state _movie_view_state;
	database _db;
	tile_cache_db _tile_db;
	platform::setting_file_ptr _settings;

	// Callbacks for the UI thread, drained when it is idle, each with when it was queued, for the idle wait counters.
	struct ui_task
	{
		std::function<void()> run;
		int64_t queued_us = 0;
	};

	df::handoff_queue<ui_task> _ui_queue;
	platform::work_queue cloud_task_queue{"cloud"};
	platform::work_queue database_task_queue{"database"};
	platform::work_queue index_task_queue{"index"};
	platform::work_queue load_task_queue{"load"};
	platform::work_queue load_raw_task_queue{"load_raw"};
	platform::work_queue location_task_queue{"locations"};
	platform::work_queue sidebar_task_queue{"sidebar"};
	platform::work_queue web_task_queue{"web"};
	platform::work_queue map_tile_task_queue{"map_tile"};
	// One thread, because the SQLite build serialises nothing for us: this connection is only ever
	// touched from here.
	platform::work_queue tile_db_task_queue{"map_tile_db"};
	platform::work_queue predictions_task_queue{"predictions"};
	platform::work_queue summary_task_queue{"summary"};
	platform::work_queue presence_task_queue{"presence"};
	platform::work_queue search_index_task_queue{"search_index"};
	platform::work_queue auto_complete_task_queue{"auto_complete"};
	platform::work_queue query_task_queue{"query"};
	platform::work_queue render_task_queue{"render"};
	// Separate from render, whose placeholders, strips and collages each decode in a fraction of the time the image
	// being viewed takes, so neither waits behind the other.
	platform::work_queue render_display_task_queue{"render_display"};
	// Several threads, started on first use: they decode the thumbnails items hold into surfaces to draw, which a
	// folder opening asks for by the hundred, so the render queue's work never waits behind them.
	platform::work_queue thumbnail_stage_task_queue{"thumbnail_stage"};
	platform::work_queue scan_folder_task_queue{"scan_folder"};
	platform::work_queue scan_modified_items_task_queue{"scan_modified_items"};
	platform::work_queue scan_displayed_items_task_queue{"scan_displayed_items"};
	// Several threads, started on first use: they decode the stills the scan_displayed_items thread reads,
	// so that thread is never held up by a decode.
	platform::work_queue thumbnail_decode_task_queue{"thumbnail_decode"};
	platform::work_queue crc_task_queue{"crc"};
	platform::work_queue work_task_queue{"work"};
	// An agent's long work: a render holds its thread for as long as it runs.
	platform::work_queue agent_task_queue{"agent"};
	// Face search's scan holds the first's thread for as long as it reads; the second's few threads decode, detect
	// and embed what it read (docs/faces.md#32-the-scan); the third's makes the overview of people and suggestions.
	platform::work_queue faces_task_queue{"faces"};
	platform::work_queue faces_work_task_queue{"faces_work"};
	platform::work_queue faces_overview_task_queue{"faces_overview"};

	// The workers serving the queues above and the threads of the application's own loops, each kept from its start
	// - at startup, or on first use from any thread - until exit stops them together. One started after that is
	// stopped at once.
	core::mutex _workers_rw;
	_Guarded_by_(_workers_rw) std::vector<platform::worker_ptr> _workers;
	_Guarded_by_(_workers_rw) std::vector<platform::worker_thread_ptr> _threads;
	_Guarded_by_(_workers_rw) bool _workers_stopped = false;

	// UI-thread owned. The database-open completion and every collection walk ask to bring the index
	// workers up, and any of them can win, so the bring-up is claimed once.
	bool _index_workers_started = false;

	// These workers are created on first use rather than at startup, so a session that never opens the
	// map, never reaches the network and never types in search pays for none of them. Claimed once by
	// claim_worker_start, which runs on whichever thread first queues to that queue.
	std::atomic_bool _web_worker_started = false;
	std::atomic_bool _cloud_worker_started = false;
	std::atomic_bool _auto_complete_worker_started = false;
	std::atomic_bool _search_index_worker_started = false;
	std::atomic_bool _map_tile_workers_started = false;
	std::atomic_bool _thumbnail_decode_workers_started = false;
	std::atomic_bool _thumbnail_stage_workers_started = false;
	std::atomic_bool _tile_db_worker_started = false;
	std::atomic_bool _media_preview_worker_started = false;
	std::atomic_bool _agent_worker_started = false;
	std::atomic_bool _faces_worker_started = false;
	std::atomic_bool _faces_work_workers_started = false;
	std::atomic_bool _faces_overview_worker_started = false;

	ui::window_frame_ptr _app_frame;
	std::unique_ptr<app_logo_element> _app_logo;

	// Shared native top-bar controls remain available independently of the primary renderer.
	ui::toolbar_ptr _navigate1;
	ui::edit_ptr _search_edit;
	ui::toolbar_ptr _navigate2;
	ui::toolbar_ptr _navigate3;

	// One part of a bar as the frame builds it from a view's declaration: a toolbar for each run of
	// commands, or, where `toolbar` is null, the frame's own control named by `control`.
	struct frame_bar_part
	{
		ui::toolbar_ptr toolbar;
		bar_control control = bar_control::item_filter;
		// The commands the toolbar shows, in order.
		std::vector<commands> run;
	};

	using frame_bar = std::vector<frame_bar_part>;

	// Keyed by the declared entries, so views that declare the same set - every task view's title bar
	// - share one set of controls. Built before the first layout and never rebuilt: the commands they
	// show update in place, and a view switch only shows and hides what already exists.
	std::map<std::vector<bar_entry>, frame_bar> _bars;

	// What the status bar had no room for: the leading commands of a run it shows in part, which the More
	// button that stands in for them lists.
	std::vector<ui::command_ptr> _bar_overflow;

	// The bar controls that are not toolbar buttons, one of each whichever views declare them.
	ui::edit_ptr _filter_edit;
	ui::slider_control_ptr _item_size;
	ui::edit_ptr _face_filter_edit;
	ui::slider_control_ptr _face_size;
	std::string _totals_text;
	// The filter as it stood when its box took focus, which Escape puts back.
	std::string _filter_edit_original;
	// Which filter box has the keyboard, where one does: the items' or the people's.
	enum class filter_box
	{
		none,
		items,
		faces
	};
	filter_box _focused_filter = filter_box::none;
	// The box that has the keyboard, which the application owns; null where neither does.
	ui::control* focused_filter_edit() const;
	bool _item_size_dragging = false;
	bool _face_size_dragging = false;

	std::unique_ptr<ui::complete_strategy_t> _search_completes;
	ui::list_window_ptr _search_predictions_frame;

	bool _search_has_focus = false;
	ui::completion_session _search_session;
	bool _app_logo_hover = false;

	// The item full screen selected on the user's behalf, so leaving full screen can undo it.
	df::item_element_ptr _full_screen_auto_selected;
	bool _view_has_focus = false;
	bool _view_controls_have_focus = false;

	// The window is a container of three panes, each drawn by the host it owns: the title bar, the view's frame - with
	// its panel and strip - and the status bar. They are the window's tree, which the application owns and places;
	// their frames refer to the window, which goes after them. Their hosts are reached through them (title_bar(),
	// body(), status_bar()).
	std::unique_ptr<bar_pane> _title_pane;
	std::unique_ptr<view_pane> _body_pane;
	std::unique_ptr<bar_pane> _status_pane;

	// The views, which the application owns and shows in the panes above, each drawn in the one it was made with -
	// which outlives it - and the one on screen.
	std::unique_ptr<rename_view> _view_rename;
	std::unique_ptr<batch_tool_view> _view_batch;
	std::unique_ptr<import_view> _view_import;
	std::unique_ptr<locate_view> _view_locate;
	std::unique_ptr<sync_view> _view_sync;
	std::unique_ptr<tags_view> _view_tags;
	// docs/design.md#a-tag-everywhere: Tags reviewing a tag across the collection, or an undo, shown in its place.
	std::unique_ptr<tag_review_view> _view_tag_review;
	std::unique_ptr<options_view> _view_options;
	std::unique_ptr<explore_view> _view_explore;
	std::unique_ptr<faces_view> _view_faces;
	// The grouping face search published that a listing it answers and the sidebar's counts were last brought up to.
	std::weak_ptr<const faces::overview> _faces_listed;

	std::unique_ptr<items_view> _view_items;
	std::unique_ptr<selector_view> _view_selector;
	std::unique_ptr<edit_view> _view_edit;
	std::unique_ptr<movie_view> _view_movie;
	std::unique_ptr<media_view> _view_media;
	view_base* _view = nullptr;

	// What the window shows on another screen while setting.show_other_screen asks for it, the window is not full
	// screen and there is another screen: docs/design.md#another-screen.
	std::unique_ptr<other_screen> _other_screen;
	recti _other_screen_bounds;
	// Whether the other screen lies left of the window's, where the toggle's arrow points.
	bool _other_screen_left = false;

	ui::bubble_window_ptr _bubble;
	pointer_dwell _tooltip_dwell;
	bool _tooltip_content_dirty = false;
	bool _hover_has_content = false;

	int _frame_delay = 0;
	// Previous frame_tick timestamp, for the elapsed time the picture's fades advance by.
	int64_t _last_prepare_us = 0;
	lerp_animate _search_color_lerp;
	group_by _starting_group_order = group_by::file_type;
	sort_by _starting_sort_order = sort_by::def;
	std::vector<file_group_ref> _starting_media_filter;

	sizei _extent;
	// Whether the title and status bars show: not in full screen, nor while a picture is zoomed.
	bool _show_bars = true;
	// In the title bar's coordinates, the title.
	recti _title_bounds;
	// In the status bar's coordinates, the parts of it drawn rather than controls: the view's status,
	// and the item totals among the bar's controls.
	recti _status_text_bounds;
	recti _receipt_prefix_bounds;
	// The link to where a placement went, among the status bar's controls as it was last laid out: by id, as the bar
	// is laid out again.
	ui::element_id _receipt_link = 0;
	recti _receipt_suffix_bounds;
	std::string _receipt_prefix;
	std::string _receipt_suffix;
	int _status_text_row_height = 0;
	recti _totals_bounds;
	std::optional<recti> _last_texture_eviction_bounds;

	enum class status_part
	{
		none,
		status,
		totals
	};

	status_part _status_hover = status_part::none;
	// Whether the last paint had to cut the status short, which is when hovering it says the rest.
	bool _status_text_clipped = false;

	// Time of the most recent folder-watch notification that has not yet produced a response, and the
	// folders that signalled during that burst. UI thread only.
	double _folder_change_time = 0.0;
	core::unique_folders _folders_changed;
	std::string saved_current_search;
	bool _is_active = false;

	// Machine-scoped and only changed by a device arriving, which system_device_change reports, so it
	// is answered once rather than by instantiating a shell COM object on every command-state update.
	std::optional<bool> _has_burner;

	// Whether this machine can encode a movie, once the startup worker has asked. Asking starts Media
	// Foundation and enumerates its encoders, about half a second, which the first command-state update
	// used to spend on the UI thread before the window had painted. Unknown reads as no, so Render is
	// absent for the moment before the answer, as it is on a machine that cannot render at all.
	std::optional<bool> _can_write_movies;

	// Recovery from a crash that happened before the user could touch anything. _safe_start says
	// this launch reverted presentation because previous ones never settled; _startup_settled
	// latches the moment this one did, which clears the persisted count.
	bool _safe_start = false;
	bool _startup_settled = false;
	bool _owns_startup_scope = false;
	void mark_startup_settled();
	void report_safe_start();

	platform::instance_receiver_ptr _instance_receiver;
	core::file_path _pending_instance_file;
	bool _forwarded_launch = false;
	bool _instance_ready = false;
	bool _instance_open_queued = false;
	// Another window held the receiver when this one asked for it: tick() asks again, so this window takes
	// over once that one has closed.
	bool _instance_claim_retry = false;
	double _next_instance_claim = 0.0;
	double _next_face_book_poll = 0.0;
	bool reuse_running_instance(bool forward_file = true);
	bool accept_instance_files(std::vector<core::file_path> files);
	// Whether the view on screen gives way to another without asking. One running a task refuses, and Edit or Options
	// holding changes asks first, so a file sent by another launch is declined - and opens in a window of its own -
	// rather than accepted and then dropped when the task refuses or the user chooses to stay.
	bool view_gives_way() const;
	void open_pending_instance_file();

	// The window's recording, which record_start or a tutorial starts; null while nothing records.
	std::unique_ptr<screen_recording> _recording;
	// Told what a recording that ends by itself - its length written, or a failure - has written.
	std::function<void(std::string_view summary)> _recording_ended;
	// The script being acted out - tutorial_run's, or ui_input's steps - which starts and ends its recording itself.
	std::unique_ptr<tutorial_player> _tutorial;

	// What an agent session's host asks of the window (app_mcp.h), and the host: of a session, or of a -tool: call;
	// null for an ordinary run. The host goes first, as it holds the hooks.
	std::unique_ptr<diffractor_agent> _agent_hooks;
	std::unique_ptr<ui::agent_host> _mcp;
	// Whether the window and the index have been made: by init, or for an agent session when a tool first needs them.
	bool _window_started = false;
	// Held while this process has its profile open, so an agent session can tell it is not alone with it.
	platform::instance_lock_ptr _profile_lock;

	commands_map _commands;
	command_groups _command_groups;
	// The commands key_down runs by their accelerators, in the order commands are declared, so where two share a key the
	// first that is enabled runs.
	ui::command_set _command_set;
	ui::command_ptr _hover_command;
	recti _hover_command_bounds;
	work_progress_reports _work_reports;

	std::atomic<view_invalid> _invalids = view_invalid::none;
	std::atomic<bool> _view_redraw_whole = false;

	// Guards against re-entrant draining of pending UI work. complete_pending_events can be reached
	// again while it is already running, because a UI-thread wait (ui_wait_for_signal) pumps messages
	// and re-runs the idle action. A nested drain would run more queued callbacks on the same stack -
	// unbounded growth if any of them wait again - so nested calls return immediately and the queued
	// work is picked up on the next idle pass instead.
	std::atomic_int _completing_pending_events = 0;

	// Set when the cap above skipped a drain. queue_ui only wakes idle on the empty-to-nonempty
	// transition, so a skipped drain leaves an already-nonempty queue with no wake pending; the
	// outermost drain re-arms idle on its way out. Re-arming from the nested call instead would
	// spin, because the wait that re-entered us would wake straight back into the same cap.
	std::atomic_bool _pending_events_deferred = false;

	view_hover_element _hover;

	// What is handed back to the application later - an animation's step, a worker's result - reaches it only while
	// it lives.
	platform::ui_scope _scope;

	app_frame();
	~app_frame() override;
	app_frame(const app_frame&) = delete;
	app_frame& operator=(const app_frame&) = delete;

	// The application's window; ui::no_frame() before it is made, or where it could not be.
	ui::window_frame& window() const { return _app_frame ? *_app_frame : ui::no_frame(); }
	// The strip of thumbnails under the view, a pane of the view's frame.
	bar_frame& title_bar() const { return _title_pane->host(); }
	// The frame the view is shown in, between the bars.
	view_frame& body() const { return _body_pane->host(); }
	bar_frame& status_bar() const { return _status_pane->host(); }
	view_frame& strip() const { return body().strip(); }

	void free_graphics_resources(bool items_only, bool offscreen_only) override;
	void track_menu(ui::frame& parent, recti bounds, const std::vector<ui::command_ptr>& commands) override;
	void idle() override;
	void hide_search_predictions();
	bool key_down(platform::key key, platform::key_state keys) override;
	bool handle_search_key_down(platform::key key, platform::key_state keys);
	bool handle_zoom_pan_key_down(platform::key key, platform::key_state keys);
	bool handle_items_navigation_key_down(platform::key key, platform::key_state keys);
	bool handle_zoom_scale_key_down(platform::key key, platform::key_state keys);
	bool text_input(std::string_view text) override;
	ui::focus_mode focus_mode() const override;
	void create_toolbars();

	// The bar the frame shows for a view's declared entries, built on first use.
	const frame_bar& bar(const std::vector<bar_entry>& entries);
	// The toolbar a run of commands shows when the bar has room for only its last `keep`: the More button, whose
	// menu holds the rest, then those. Built once for each length and kept, as every bar is.
	const ui::toolbar_ptr& trimmed_run(const std::vector<commands>& run, size_t keep);
	// What a running task's status bar offers in place of its view's own commands.
	static const std::vector<bar_entry>& running_task_bar();
	std::vector<bar_slot> measure_bar(render::measure_context& mc, const frame_bar& b, int control_height) const;
	void draw_status_bar(render::draw_context& dc);
	void status_tooltip(view_hover_element& hover) const;
	void update_status_hover(pointi loc);
	bool filter_key_down(platform::key key, platform::key_state keys);
	void filter_text_changed(std::string_view text);
	void focus_filter(ui::control* edit, bool has_focus);
	void focus_filter_edit();
	void cancel_filter_edit();

	// One place Tab stops at, in the window's order: a control, which takes the focus itself; a group of drawn parts
	// in the view's frame, entered at its checked part or else its first; the strip; or, with none of these, the
	// view's own content.
	struct keyboard_stop
	{
		ui::control* control = nullptr;
		std::vector<keyboard_part> parts;
		keyboard_area area = keyboard_area::view;
		bool strip = false;
	};

	// Where Tab stops, in order: the title bar's controls; the view's sidebar, its own content, the links of its
	// listing and its media pane, the strip, and each control and link of its panel; then the status bar's controls.
	std::vector<keyboard_stop> keyboard_stops() const;
	// The one of them that has the keyboard, or -1.
	int current_keyboard_stop(const std::vector<keyboard_stop>& stops);
	// Tab and Shift+Tab: the keyboard to the next stop or the one before, round the window.
	void move_keyboard(bool forward);
	void keyboard_to(const keyboard_stop& stop);
	// The control that has the keyboard, in whichever of the window's frames holds it.
	ui::control* keyboard_control() const;
	// Apps and Shift+F10: the menu a right-click on what has the keyboard opens, beside it.
	void open_keyboard_menu();
	void item_size_changed(int pos, bool tracking);
	void update_item_size_slider() const;
	void crash(const platform::crash_info& info) override;
	std::string restart_command_line() override;
	void save_recovery_state() override;
	void invalidate_view(view_invalid invalid) override;
	void invoke(commands id) override;
	// Shows, moves or closes what the window shows on another screen, as the setting, full screen and the monitors
	// the window is on and beside ask: the one Options names where it is another, else the first other one.
	void update_other_screen();
	void update_other_screen(std::span<const platform::monitor> all);
	// Points the toggle's arrow at the screen the picture shows on, or would: left of the window's screen, or right.
	void update_other_screen_side(std::span<const platform::monitor> all);
	bool other_screen_left() const { return _other_screen_left; }
	bool other_screen_shown() const { return _other_screen != nullptr; }
	// How far the other screen's Close has faded in, from 0 to 1, and where its centre is, as fractions of that screen.
	float other_screen_close_alpha() const;
	std::optional<pointd> other_screen_close_at() const;
	// Told just before each command runs, from wherever it is run (ui::on_command_start, set while the window is up):
	// the log says what was running should it never return.
	static void command_starting(const ui::command& c);
	// Told after each command runs, from wherever it was run - a menu, a toolbar, a link, a key or an agent
	// (ui::on_command_run, set while the window is up): the commands' states follow what it did.
	void command_ran(const ui::command& c);
	// The commands a zoomed picture leaves their keys to: its zoom, full screen and the grades.
	bool runs_in_zoom_mode(commands id) const;
	void toggle_full_screen() override;
	bool can_open_search(const df::search_t& path) override;
	void report_scope_unavailable(const df::search_t& path) override;
	void folder_changed(core::folder_path folder) override;
	void dpi_changed();
	void on_window_layout(render::measure_context& mc, sizei extent, bool is_minimized) override;
	void on_window_paint(render::draw_context& dc) override;
	bool on_event(const ui::frame_event& e) override;
	void visit_elements(core::function_ref<void(view_element&, pointi)> visit) override;

	// The bars, each in its own coordinates.
	void layout_title_bar(render::measure_context& mc, sizei extent, std::vector<ui::control*>& shown);
	void layout_status_bar(render::measure_context& mc, sizei extent, std::vector<ui::control*>& shown);
	void paint_title_bar(render::draw_context& dc);
	void title_bar_mouse_move(pointi loc);
	void title_bar_mouse_leave();
	void title_bar_click(pointi loc);
	int title_bar_height(render::measure_context& mc);
	int status_bar_height(render::measure_context& mc, int width);
	void activate(bool is_active);
	void fail(std::string_view message, std::string_view more_text) override;
	void invalidate_status() const;
	void update_overlay();
	void tick();
#ifdef _DEBUG
	void run_test_action(std::string_view action);
#endif
	// -profile's and -collection's settings, and an agent session's, put over what was read: after each read of the
	// settings.
	void apply_run_settings();
	// Starts recording the window, logging that it has. Why it cannot, where it cannot; empty once it records.
	std::string start_recording(const screen_recording_request& request);
	// Ends the recording and finishes its file: what was written, or why nothing was.
	std::string finish_recording();
	void frame_tick() override;
	void update_tooltip();
	void update_tooltip_visibility(int64_t now_ms, pointi screen_position, double scale_factor);
	void item_focus_changed(const df::item_element_ptr& focus, const df::item_element_ptr& previous) override;

	// One test decides whether a view shows the selector strip, what it offers and what a click on it
	// does, so the three cannot disagree.
	enum class selector_strip
	{
		none,
		edit,
		metadata
	};

	selector_strip selector_strip_for_view(view_type m) const;
	void select_from_selector(const df::item_element_ptr& item, platform::key_state keys);
	void reset_selector_selection_anchor();
	void make_visible(const df::item_element_ptr& i) override;
	void element_broadcast(const view_element_event& event) override;
	recti calc_search_popup_bounds() const;
	void layout(render::measure_context& mc);
	void complete_pending_events();
	bool load_settings(const platform::setting_file_ptr& store) override;
	void load_options(const platform::setting_file_ptr& store);
	void display_changed() override;
	void open_default_folder();
	void view_changed(view_type m) override;
	void search_complete(const df::search_t& path, bool path_changed) override;
	void save_options(bool search_only = false);
	void reload();
	void queue_ui(std::function<void()> f) override;
	void queue_async(async_queue q, std::function<void()> f) override;
	platform::worker_thread_ptr start_thread(std::string_view name,
	                                         std::function<void(platform::worker_thread&)> loop) override;
	void queue_async_after(async_queue q, uint32_t delay_ms, std::function<void()> f) override;
	void queue_location(std::function<void(location_cache&)>) override;
	void queue_database(std::function<void(database&)> f) override;
	void queue_tile_db(std::function<void(tile_cache_db&)> f) override;
	void web_service_cache(std::string key, std::function<void(const std::string&)> f) override;
	void web_service_cache(std::string key, std::string value) override;
	void queue_media_preview(std::function<void(media_preview_state&)> f, bool must_run) override;
	void work_progress(const void* source, int64_t done, int64_t total) override;
	void work_finished(const void* source) override;
	static icon_index repeat_toggle_icon();
	bool update_toolbar_text(commands cc, const std::string& text);
	void update_button_state(bool resize);
	bool edit_has_changes() const;
	void update_index();
	void rebuild_index();
	void queue_index_update(bool forget_cached_metadata);
	void toggle_volume();
	static icon_index sound_icon();
	void def_command(commands id, command_group group, icon_index icon, std::string_view text,
	                 std::string_view tooltip = {});
	void language_changed(std::string_view lang_code);
	// Shows the app in a language: English, or a translation installed beside the app.
	void select_language(std::string_view lang_code);
	void update_command_text();
	void initialise_commands();
	command_info_ptr find_or_create_command_info(commands id);
	void add_command_invoke(commands id, std::function<void()> invoke);
	ui::command_ptr find_command(commands id) const override;
	void tooltip(view_hover_element& hover, commands id) const;
	commands close_shortcut_target() const;
	void search_text_changed(std::string_view text);
	void preview_search_prediction(const std::string& text);
	void set_search_edit_text(std::string_view text);
	void delete_items(const df::item_set& items) override;
	// docs/design.md#a-tag-everywhere and docs/design.md#undoing-a-bulk-change: Tags opened on a tag across the
	// collection, or on the last bulk change with Undo ready.
	void open_tag_review(std::string_view tag, bool rename) override;
	void open_bulk_change() override;

	// The run command of the task view currently shown, or none outside the task views.
	commands task_view_run_command() const;

	void focus_view() override;
	bool can_exit() override;
	bool pre_init() override;
	bool parse_command_line(std::string_view command_line_text) override;
	int run_console_mode() override;
	std::shared_ptr<core::mcp::server> agent_server() override;
	// Makes the window and starts the index and its workers: the rest of init, which an agent session puts off until a
	// tool first needs them. False, with why, where the window cannot be made.
	bool start_window(std::string& why);
	bool wants_gpu() const override;
	const ui::frame_host* as_frame_host() const noexcept override { return this; }
	void start_workers();
	void start_index_workers();
	bool claim_worker_start(std::atomic_bool& started);
	// Keeps a worker or a thread until stop_workers, which exit and the destructor call.
	void keep(platform::worker_ptr worker);
	void keep(platform::worker_thread_ptr thread);
	void stop_workers();
	// A worker of one thread for the queue; name, a literal, is its thread's and its row's in the performance summary.
	void serve_queue(platform::work_queue& q, std::string_view name, bool background_work = true,
	                 platform::task_priority priority = platform::task_priority::normal,
	                 platform::thread_purpose purpose = platform::thread_purpose::worker);
	void ensure_worker(std::atomic_bool& started, platform::work_queue& q, std::string_view name,
	                   bool background_work = true, platform::task_priority priority = platform::task_priority::normal,
	                   platform::thread_purpose purpose = platform::thread_purpose::worker);
	void update_font_size() const;
	bool init(std::string_view command_line) override;
	void init_search();
	void final_exit() override;
	void exit() override;
	void system_event(platform::os_event_type ost) override;
	void search_enter();
	void cancel_search_edit();
	bool search_accept_selected();

	void focus_search(bool has_focus);
	void focus_changed(bool has_focus, ui::control* child);
	void on_window_destroy();
	void command_hover(const ui::command_ptr& c, recti window_bounds) override;

	// loc is a point on the screen, as every frame's menu is asked for.
	std::vector<ui::command_ptr> menu(pointi loc) override;
	// What a right-click at a point on the screen offers, before it is built.
	view_menu menu_at(pointi screen);

	// A menu a view names, built: its row of buttons, then the rest.
	std::vector<ui::command_ptr> context_menu(const view_menu& menu) const;
};

class pause_media
{
	view_state& _state;
	display_state_ptr _display;

	bool _is_playable = false;
	bool _is_playing = false;

public:
	pause_media(view_state& s) : _state(s)
	{
		_display = s.display_state();

		if (_display)
		{
			_is_playable = _display->can_play_media();
			_is_playing = _display->is_playing_media();

			if (_is_playing && _display->_session)
			{
				_state._player->pause(_display->_session);
			}

			_display->stop_slideshow();
		}
	}

	~pause_media()
	{
		if (_is_playable && _is_playing)
		{
			if (_display == _state.display_state() && _display->_item1 && _display->_session)
			{
				const auto path = _display->_item1->path();

				if (platform::exists(path))
				{
					_state._player->play(_display->_session);
				}
			}
		}
	}

	pause_media(const pause_media& other) = delete;
	pause_media(pause_media&& other) noexcept = delete;
	pause_media& operator=(const pause_media& other) = delete;
	pause_media& operator=(pause_media&& other) noexcept = delete;
};
