// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application frame. Startup and shutdown, settings load and save, the frame layout and
// the status bar it paints, draining view invalidation in dependency order, what follows each command run, keyboard
// routing and the order Tab visits the window in, switching views, update checks and crash reporting, and in a Debug
// build the screenshot scenes and the window's recording. Command behavior, toolbars, workers and the address box
// live in app_commands.cpp, app_toolbar.cpp, app_workers.cpp and app_search.cpp.

#include "pch.h"
#include <sstream>

#include "app_text.h"
#include "util_zip.h"
#include "crypto_sha.h"

#include "model_location.h"
#include "model_db.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model.h"
#include "model_bulk_change.h"
#include "ui_dialog.h"
#include "libdesktop/ui/input_manager.h"
#include "util_crash_files_db.h"
#include "app_crash_report.h"

#include "files.h"
#include "av_format.h"
#include "av_movie_writer.h"
#include "view_items.h"
#include "view_edit.h"
#include "view_movie.h"
#include "view_media.h"
#include "ui_sid.h"
#include "ui_tracker.h"
#include "ui_c64.h"
#include "view_selector.h"
#include "view_import.h"
#include "view_locate.h"
#include "view_rename.h"
#include "view_batch.h"
#include "view_sync.h"
#include "view_tags.h"
#include "view_tag_review.h"
#include "view_options.h"
#include "view_explore.h"
#include "view_faces.h"
#include "app_sidebar.h"
#include "app_commands.h"
#include "app_dialogs.h"
#include "app_command_line.h"
#include "app.h"

#include <cstdio>
#include <utility>

#include "app_command_status.h"
#include "app_mcp.h"
#include "util_spell.h"

std::atomic_int df::file_handles_detached = 0;
std::atomic_int df::jobs_running = 0;
std::atomic_int df::loading_media = 0;
std::atomic_int df::dragging_items = 0;
std::atomic_int df::handling_crash = 0;
std::atomic<core::file_path> df::last_loaded_path;
std::atomic_bool df::network_allowed = true;
const std::string_view s_app_version = "1.27.6";
const std::string_view g_app_build = "1318";

extern const unsigned char diffractor_resource_icon_font[];
extern const std::size_t diffractor_resource_icon_font_size;

void register_diffractor_icon_font()
{
	render::set_icon_font({diffractor_resource_icon_font, diffractor_resource_icon_font_size});
}
static constexpr auto s_search = "search";

df::app_version::app_version(const std::string_view text)
{
	const auto parts = core::split(text, true, [](const char c) { return c == '.'; });
	const auto part = [&parts](const size_t i)
	{
		return i < parts.size() ? core::to_int(parts[i]) : 0;
	};

	// The two-part form folds the major into the minor, 127.4 being 1.27.4; no release has a major of 100.
	if (part(0) >= 100)
	{
		major = part(0) / 100;
		minor = part(0) % 100;
		patch = part(1);
	}
	else
	{
		major = part(0);
		minor = part(1);
		patch = part(2);
	}
}

std::string df::app_version::to_string() const
{
	return std::format("{}.{}.{}", major, minor, patch);
}

std::string df::format_version(const bool short_text)
{
	if (short_text)
	{
		return std::format("{}.{}", s_app_version, g_app_build);
	}

	return std::format("{}: {}.{}  |  {}", tt.version, s_app_version, g_app_build, core::utf8_cast(__DATE__));
};

bool is_app_installed()
{
	const auto running_folder = platform::running_app_path().folder();
	const auto install_folder = known_path(platform::known_folder::app_data);
	return running_folder == install_folder;
}

#ifndef DIFFRACTOR_PACKAGE_UPDATES
struct app_updates_and_location_params
{
	gps_coordinate gps = setting.default_location;
	std::string version;
	std::string test_version = setting.available_test_version;

	void apply(app_frame& app, const view_state& s) const
	{
		core::assert_true(platform::is_ui_thread());

		setting.default_location = gps;
		setting.available_version = version;
		setting.available_test_version = test_version;
		// settings_t is plain UI-owned state, so the report's own side effect is applied here rather
		// than on the web worker that observed it.
		setting.first_run_ever = false;

		s.invalidate_view(view_invalid::app_layout);

		app.save_options(true);
	}
};

static gps_coordinate parse_coordinates(const std::string_view text, const gps_coordinate def_coords)
{
	const auto splits = core::split(text, true);

	if (splits.size() == 2)
	{
		const auto latitude = splits[0];
		const auto longitude = splits[1];

		if (!longitude.empty() && !latitude.empty())
		{
			return {core::to_double(latitude), core::to_double(longitude)};
		}
	}

	return def_coords;
}
#endif

// Runs on a shared worker thread (which already owns its own name and COM
// initialisation) and only queues the actual network request, so it must not
// rename the thread or re-initialise it.
static void check_for_updates_and_location([[maybe_unused]] app_frame& app, view_state& s)
{
	log_func lf(__FUNCTION__);

#ifndef WINSTORE
	// What a crashed run left is sent, dropped or kept as this run's settings say, whether or not it can reach the
	// network: a report the user has turned off is removed, not left to be asked again.
	s.queue_async(async_queue::web, [] { df::send_collected_crash_reports(); });
#endif

	spell().configure_async(&s._async);

	// An agent session reaches the network only where it was started with -mcp-allow:network.
	if (platform::is_online() && df::network_allowed)
	{
#ifndef DIFFRACTOR_PACKAGE_UPDATES
		if (setting.first_run_today && setting.check_for_updates)
		{
			s.queue_async(async_queue::web, [&app, &s]
			{
				platform::web_request req;
				req.path = "/ver";
				req.query = platform::web_params{
					{"v"s, std::string(s_app_version)},
					{"b"s, std::string(g_app_build)},
					{"f"s, setting.first_run_ever ? "1"s : "0"s},
					{"os"s, platform::OS()},
					// The packed platform identity, recomputed on every check rather than persisted.
					{"s"s, core::to_hex(platform::pack_environment(platform::environment()))},
				};

				const auto con = platform::connect_to_host("diffractor.com");
				const auto response = send_request(con, req);

				if (response.status_code == 200)
				{
					core::json::json_doc json;
					json.Parse(response.body);

					app_updates_and_location_params params;
					params.version = core::json::safe_string(json, "current_version");
					params.test_version = core::json::safe_string(json, "test_version");
					params.gps = parse_coordinates(core::json::safe_string(json, "latlon"), params.gps);

					s.queue_ui([params, &app, &s] { params.apply(app, s); });
				}
			});
		}
#endif
		spell().lazy_download(s._async);
	}
}

std::vector<std::pair<std::string_view, std::string>> calc_app_info(const index_state& index, const bool include_state)
{
	std::vector<std::pair<std::string_view, std::string>> result;
	// The pointer's width, not a compiler's macro: one test named only MSVC's x64 and called every other build 32-bit.
	const auto arch = sizeof(void*) == 8 ? "64-bit" : "32-bit";
#ifdef _DEBUG
	constexpr auto config = "debug";
#else
	constexpr auto config = "release";
#endif

	const auto seconds_running = core::utc_now().to_seconds() - ui::session_start().to_seconds();

	result.reserve(include_state ? 25_z : 19_z);
	result.emplace_back("Version:", df::format_version(true));
	result.emplace_back("Windows:", std::format("{} {} {}", platform::OS(), arch, config));
	result.emplace_back("Id:", core::to_hex(core::crc32c(platform::user_name()), false));
	result.emplace_back("Running:", std::format("{} seconds", seconds_running));
	platform::memory_usage_t mem;

	if (platform::memory_usage(mem))
	{
		// Private working set first: it is what Task Manager's Memory column reports, so a user
		// comparing the two sees the same number. Shared pages are mapped data files, which cost
		// this process nothing private.
		result.emplace_back("Memory:",
		                    std::format("{} (commit {}, shared {})", core::file_size(mem.private_working_set),
		                                core::file_size(mem.commit), core::file_size(mem.shared_working_set)));
		result.emplace_back("Peak memory:", platform::format_size(core::file_size(mem.peak_working_set)));
	}

	result.emplace_back("Static Memory:", platform::format_size(core::file_size(
											  core::static_memory_usage.load(std::memory_order_relaxed))));

	result.emplace_back("GPU:", render::gpu_desc);
	result.emplace_back("GPU Id:", render::gpu_id);
	result.emplace_back("D3D:", render::d3d_info);

	result.emplace_back("Indexed items:", core::to_string(index.stats.index_item_count));
	result.emplace_back("Indexed folders:", core::to_string(index.stats.index_folder_count));
	result.emplace_back("Duplicates:", std::format("g={} mcomp={}", index.stats.indexed_dup_folder_count,
	                                               index.stats.indexed_max_compare_count));
	result.emplace_back("Hashes:",
	                    std::format("crc={} phash={} declined={} uninvited={}", index.stats.indexed_crc_count,
	                                index.stats.indexed_phash_count, index.stats.indexed_phash_declined_count,
	                                index.stats.indexed_phash_uninvited_count));
	result.emplace_back("DB size:", platform::format_size(index.stats.database_size));
	result.emplace_back("Saved:",
	                    std::format("{} items | {} thumbs", index.stats.items_saved, index.stats.thumbs_saved));

	result.emplace_back("Index load:", std::format("{} ms", index.stats.index_load_ms));
	result.emplace_back("Predictions:", std::format("{} ms", index.stats.predictions_ms));
	result.emplace_back("Count Matches:", std::format("{} ms", index.stats.count_matches_ms));

	if (include_state)
	{
		result.emplace_back("Jobs running: ", core::to_string(df::jobs_running));
		result.emplace_back("Is indexing: ", core::to_string(index.indexing));
		result.emplace_back("Is searching: ", core::to_string(index.searching));
		result.emplace_back("Is command active: ", core::to_string(ui::is_command_active()));
		result.emplace_back("Is closing: ", core::to_string(platform::is_closing()));
		result.emplace_back("Rendering function: ",
		                    core::utf8_cast(render::rendering_func.load(std::memory_order_relaxed)));
	}

	return result;
}

void app_logo_element::tooltip(view_hover_element& hover, const pointi /*loc*/, const pointi element_offset) const
{
	hover.elements->add(std::make_unique<text_element>(_text, render::font_face::title, render::text_style::single_line,
	                                                   flex_item::line_break));
	hover.elements->add(std::make_unique<text_element>(df::format_version(false), render::font_face::dialog,
	                                                   render::text_style::single_line, flex_item::line_break));

	if (setting.show_debug_info)
	{
		auto table = std::make_unique<ui::table_element>(flex_item::center);

		for (const auto& i : calc_app_info(_state.item_index, true))
		{
			table->add(i.first, i.second);
		}

		hover.elements->add(std::move(table));
	}

	if (_interactive)
	{
		hover.elements->add(std::make_unique<text_element>(tt.help_more_info));
		add_shortcut_hint(hover, _state.find_command(commands::view_help));
	}
	hover.active_bounds = hover.window_bounds = bounds.offset(element_offset);
}

view_element_ptr create_app_logo_element(view_state& s, const render::font_face font, const bool interactive,
                                         const bool show_plasma, const double logo_scale,
                                         const view_element_options& options)
{
	return std::make_unique<app_logo_element>(s, font, interactive, show_plasma, logo_scale, options);
}

void app_frame::fail(const std::string_view message, const std::string_view more_text)
{
	auto message_s = std::string(message);
	auto more_text_s = std::string(more_text);

	// A failure during startup has no window to parent a dialog and no message loop to run one:
	// main returns as soon as init() fails, so a queued dialog would never be shown and the
	// process would simply disappear. Say it synchronously instead. Restricted to the UI thread so
	// a worker reporting a failure after the window has gone still just queues and is dropped.
	if (!_app_frame && platform::is_ui_thread())
	{
		auto text = message_s;
		if (!more_text_s.empty()) text += "\n\n" + more_text_s;
		platform::show_startup_failure(text);
		return;
	}

	queue_ui([this, message_s, more_text_s]
	{
		auto& parent = window();
		const auto dlg = make_dlg(parent);

		std::vector<view_element_ptr> controls;
		controls.emplace_back(
			set_margin(std::make_unique<ui::title_control>(icon_index::error, tt.platform_text.title_error)));
		controls.emplace_back(set_margin(std::make_unique<text_element>(tt.platform_text.error_cannot_continue)));
		if (!message_s.empty()) controls.emplace_back(set_margin(std::make_unique<text_element>(message_s)));
		if (!more_text_s.empty()) controls.emplace_back(set_margin(std::make_unique<text_element>(more_text_s)));
		controls.emplace_back(std::make_unique<ui::close_control>(dlg->frame()));

		dlg->show_modal(std::move(controls));
		parent.close();
	});
}

void media_view::update_media_elements()
{
	core::assert_true(platform::is_ui_thread());
	const auto display = _state.display_state();
	_display = display;

	// The same presentation the items view shows. A picture has the screen, with the panel floating over
	// it; anything else is the items view's stack of panels, with the compact panel and its description.
	// What it replaces goes once the event under way has returned, and the gesture on it with it.
	auto presentation = make_media_presentation(_state, display, _host, true);
	_host.reset_controller();
	_media_owner.reset();
	_controls_element.reset();
	_description_element.reset();
	_stack.clear();
	_media = 0;
	_is_stack = display && !presentation.picture;
	_controls_element = _state.create_selection_controls(true);
	_description_element = _state.create_selection_description();

	if (_is_stack)
	{
		_media = presentation.media;
		_stack = std::move(presentation.above);
		if (_controls_element && !_controls_element->is_empty()) _stack.emplace_back(std::move(_controls_element));

		if (_description_element)
		{
			// Prose can run on, and the stack does not scroll: the panel clips what does not fit.
			_description_element->flex.max_size.cy = stack_description_max_height;
			_stack.emplace_back(std::move(_description_element));
		}
	}
	else
	{
		if (!presentation.above.empty())
		{
			_media_owner = std::move(presentation.above.front());
			_media = _media_owner->id();
		}
		if (_controls_element)
		{
			_controls_element->set_style_bit(view_element_style::dark_background, true);
		}
		if (_description_element)
		{
			_description_element->set_style_bit(view_element_style::dark_background, true);
		}
	}
}

void presentation_view::update_media_elements()
{
	core::assert_true(platform::is_ui_thread());
	_display = _state.display_state();

	// Fullscreen's presentation without its panel: the window beside it shows the panel.
	auto presentation = make_media_presentation(_state, _display, _host, true, true);
	_host.reset_controller();
	_media_owner.reset();
	_stack.clear();
	_media = 0;
	_is_stack = _display && !presentation.picture;

	if (_is_stack)
	{
		_media = presentation.media;
		_stack = std::move(presentation.above);
	}
	else if (!presentation.above.empty())
	{
		_media_owner = std::move(presentation.above.front());
		_media = _media_owner->id();
	}

	if (!_media_owner && _stack.empty())
	{
		_is_stack = false;
		auto icon = std::make_unique<app_logo_element>(_state, render::font_face::title, false, false, 4.0);
		icon->text({});
		_media_owner = std::move(icon);
		_media = _media_owner->id();
	}

	// docs/design.md#another-screen: a photo or a video alone there has its line, where Options or the playback menu
	// asks for one.
	const auto* const media = media_element();
	const auto picture = dynamic_cast<const photo_control*>(media) != nullptr ||
	                     dynamic_cast<const video_control*>(media) != nullptr;
	_caption = setting.other_screen_captions && picture ? _state.other_screen_caption() : std::string{};
}

void app_frame::update_other_screen()
{
	update_other_screen(platform::monitors());
}

void app_frame::update_other_screen(const std::span<const platform::monitor> all)
{
	core::assert_true(platform::is_ui_thread());

	// Full screen shows the picture already, on the screen the window is on.
	const auto wanted = setting.show_other_screen && !_state.is_full_screen && _app_frame &&
	                    !_app_frame->is_minimized();
	const auto monitor = wanted ? platform::other_monitor(_app_frame->window_bounds(), all, setting.other_screen)
	                            : std::nullopt;

	if (!monitor)
	{
		if (_other_screen)
		{
			_other_screen.reset();
			_other_screen_bounds = {};

			// The picture need no longer be decoded for the other screen's size, nor its bars kept up to date, nor
			// the window mark what it showed.
			if (const auto display = _state.display_state())
			{
				for (const auto& texture : {display->_selected_texture1, display->_selected_texture2})
					if (texture) texture->end_presentation();
				display->_other_audio_verts.reset();
				display->_other_sid_motion.reset();
				display->end_other_zoom_layout();
				invalidate_view(view_invalid::view_redraw);
			}
		}
		return;
	}

	if (!_other_screen)
	{
		_other_screen = std::make_unique<other_screen>(*this, _state, *_app_frame);
		_other_screen->view().update_media_elements();
	}

	if (_other_screen_bounds != monitor->bounds)
	{
		_other_screen_bounds = monitor->bounds;
		_other_screen->window().window_bounds(monitor->bounds, true);
		_other_screen->window().layout();
	}
}

void app_frame::update_other_screen_side(const std::span<const platform::monitor> all)
{
	if (!_app_frame) return;
	const auto bounds = _app_frame->window_bounds();
	const auto other = platform::other_monitor(bounds, all, setting.other_screen);
	const auto left = other && other->bounds.center().x < platform::monitor_work_area(bounds).center().x;
	if (left == _other_screen_left) return;
	_other_screen_left = left;
	invalidate_view(view_invalid::command_state);
}

float app_frame::other_screen_close_alpha() const
{
	return _other_screen ? _other_screen->view().close_alpha() : 0.0f;
}

std::optional<pointd> app_frame::other_screen_close_at() const
{
	if (!_other_screen) return std::nullopt;
	const auto extent = _other_screen->pane().frame().client_extent();
	const auto close = _other_screen->view().close_bounds();
	if (extent.cx < 1 || extent.cy < 1 || close.is_empty()) return std::nullopt;
	const auto centre = close.center();
	return pointd(centre.x / static_cast<double>(extent.cx), centre.y / static_cast<double>(extent.cy));
}

other_screen::other_screen(app_frame& app, view_state& s, ui::frame& owner)
{
	_pane = std::make_unique<view_pane>(view_frame::presentation_style(), app, s,
	                                    [this]() -> view_base& { return *_view; });
	// Never given the keyboard, as the window it is in never is.
	pane()._press_takes_keyboard = false;
	_view = std::make_unique<presentation_view>(s, pane());

	// A window of its own on another screen, which the application places at that monitor's bounds, holding the pane
	// over all of it.
	auto style = view_frame::presentation_style();
	style.presentation = true;
	style.container = true;
	_window = owner.create_frame(*this, style);
}

other_screen::~other_screen()
{
	// The window goes first, while what it holds still answers it, and the gesture on the view before the view.
	if (_window) _window->destroy();
	_window.reset();
	pane().reset_controller();
}

void other_screen::on_window_layout(render::measure_context& /*mc*/, const sizei extent, const bool is_minimized)
{
	if (is_minimized) return;
	_pane->bounds = recti(extent);
	_pane->is_visible(true);
}

// Case-insensitive exact match for a switch name.
static bool is_switch(const std::string_view op, const std::string_view name)
{
	return core::icmp(op, name) == 0;
}

// Case-insensitive match for "<prefix><value>" where value is non-empty.
static bool switch_value(const std::string_view op, const std::string_view prefix, std::string_view& value)
{
	if (op.size() > prefix.size() && core::icmp(op.substr(0, prefix.size()), prefix) == 0)
	{
		value = op.substr(prefix.size());
		return true;
	}

	return false;
}

void command_line_t::parse(const std::string_view command_line_text)
{
	// core::split with detect_quotes strips the surrounding quotes, so a quoted
	// path containing spaces arrives here as a single part.
	for (const auto part : core::split(core::trim(command_line_text), true, core::is_white_space))
	{
		if (part.empty())
		{
			continue;
		}

		// -mcp, its options and -tool:, with the name=value arguments that follow it.
		if (agent.read(part)) continue;

		// A leading '/' introduces a switch only where it cannot begin an absolute path. Everywhere
		// else '/home/zac' would be read as a switch and never reach the path branch below.
		const auto starts_switch = part[0] == '-' || (core::windows_path_semantics && part[0] == '/');

		if (starts_switch && part.size() > 1)
		{
			const auto op = part.substr(part[1] == '-' ? 2 : 1);
			std::string_view value;

			if (is_switch(op, "no-gpu")) no_gpu = true;
			else if (is_switch(op, "no-indexing")) no_indexing = true;
			else if (is_switch(op, "new-window")) new_window = true;
			else if (is_switch(op, "test")) console_test = true;
			else if (switch_value(op, "test:", value))
			{
				console_test = true;
				test_filter = value;
			}
			else if (switch_value(op, "test-temp:", value)) test_temp_folder = value;
			else if (is_switch(op, "validate-po")) validate_po = true;
			else if (switch_value(op, "profile:", value)) profile_folder = value;
			else if (switch_value(op, "collection:", value)) collection_folder = value;
		}
		else if (part.ends_with("**"))
		{
			// A trailing "**" asks for the folder with its subfolders, as it does in the address box.
			// AutoPlay opens an inserted card that way, and may name a drive without its separator.
			auto text = std::string(part);
			if (core::windows_path_semantics && text.size() == 4 && text[1] == ':')
				text.insert(2, 1, core::preferred_path_sep);

			if (core::is_path(text))
			{
				const core::item_selector selector(text);

				if (selector.is_recursive() && !selector.has_wildcard() && platform::exists(selector.folder()))
				{
					folder_path = selector;
					selection = {};
				}
			}
		}
		else if (core::is_path(part))
		{
			const auto folder = core::folder_path(part);

			if (platform::exists(folder))
			{
				folder_path = folder;
				selection = {};
			}
			else
			{
				const auto file = core::file_path(part);

				if (platform::exists(file))
				{
					folder_path = file.folder();
					selection = file;
				}
			}
		}
	}
}

std::string command_line_t::format_restart_cmd_line() const
{
	std::string result;
	if (no_gpu) result += " -no-gpu";
	if (no_indexing) result += " -no-indexing";
	if (new_window) result += " -new-window";
	return result;
}

bool command_line_t::can_forward_file() const
{
	return !new_window && !selection.is_empty() && !no_gpu && !no_indexing && !console_test && !validate_po &&
	       !agent.wanted() && profile_folder.empty() && collection_folder.empty();
}

void view_frame::update_status(const std::string_view title, const std::string_view text, const int spacing)
{
	if (_status_title != title || _status_text != text || _status_padding != spacing)
	{
		_status_title = title;
		_status_text = text;
		_status_padding = spacing;
		_state.invalidate_view(view_invalid::view_redraw);
	}
}

void view_frame::clear_status()
{
	update_status({}, {});
}

void view_frame::draw_status(render::draw_context& dc) const
{
	if (!_status_title.empty() || !_status_text.empty())
	{
		constexpr auto title_font = render::font_face::title;
		constexpr auto text_font = render::font_face::dialog;

		const auto text_color = core::color(dc.colors.foreground, dc.colors.alpha);
		const auto bg_color = core::color(ui::style::colors.important_background, dc.colors.alpha);
		const sizei avail_extent{_view_bounds.width() / 2, _view_bounds.height() / 2};

		const auto title_extent = dc.measure_text(_status_title, title_font, render::text_style::multiline_center,
		                                          avail_extent.cx);
		const auto text_extent = dc.measure_text(_status_text, text_font, render::text_style::multiline_center,
		                                         avail_extent.cx);
		const auto text_spacing = !_status_title.empty() && !_status_text.empty() ? _status_padding : 0;

		const auto extent = sizei(std::max(title_extent.cx, text_extent.cx),
		                          title_extent.cy + text_extent.cy + text_spacing);
		const auto shown = center_rect(extent, _view_bounds);

		auto title_bounds = shown;
		title_bounds.bottom = title_bounds.top + title_extent.cy;
		auto text_bounds = shown;
		text_bounds.top = text_bounds.bottom - text_extent.cy;

		dc.draw_rect(shown.inflate(_status_padding), bg_color);
		dc.draw_text(_status_title, title_bounds, title_font, render::text_style::multiline_center, text_color, {});
		dc.draw_text(_status_text, text_bounds, text_font, render::text_style::multiline_center, text_color, {});
	}
}

shell_file_operation_ui::shell_file_operation_ui(view_frame& view, ui::frame& main_frame) :
	_view(view), _main_frame(main_frame)
{
	_view.update_status(tt.processing_files, {}, 20);
	_view.redraw_now();
	_main_frame.enable(false);
}

shell_file_operation_ui::~shell_file_operation_ui()
{
	_main_frame.enable(true);
	_view.clear_status();
}

// Both panes stay usable, so a splitter drag can never collapse either one out of reach.
static int clamp_pane_width(const int width, const int available, const int min_pane)
{
	const auto lo = std::min(min_pane, available / 2);
	return std::clamp(width, lo, std::max(lo, available - min_pane));
}

static int clamp_strip_height(const int height, const int available, const int min_strip, const int min_view)
{
	const auto lo = std::min(min_strip, available / 3);
	const auto hi = std::max(lo, std::min(core::mul_div(available, 3, 5), available - min_view));
	return std::clamp(height, lo, hi);
}

// The strip between a view and its panel: dragged, it shares the width between them, and the width the
// panel took is kept for the view. Internal to this file: the Items view has a splitter_controller of its own,
// and two classes of one name in two files are one class to the linker, which keeps one vtable for both.
namespace
{
	class panel_splitter_controller final : public view_controller
	{
		view_frame& _view;

	public:
		explicit panel_splitter_controller(view_frame& view) : view_controller(view, view._splitter.bounds), _view(view)
		{
		}

	private:
		void released() noexcept override
		{
			_view._splitter.tracking = false;
			_view.frame().invalidate(_view._splitter.bounds);
		}

	public:
		platform::cursor cursor() const override { return platform::cursor::left_right; }

		void draw(render::draw_context& dc) override
		{
			const auto& s = _view._splitter;
			draw_splitter_handle(dc, s.bounds, s.width, true, s.tracking);
		}

		bool on_event(const ui::controller_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_view._splitter.tracking = true;
				_view.drag_splitter(e.loc);
			},
			                    [this](const ui::pointer_move_event& e)
			{
				if (_view._splitter.tracking) _view.drag_splitter(e.loc);
			}, [this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				if (!_view._splitter.tracking) return;

				_view.drag_splitter(e.loc);
				_view._splitter.tracking = false;
				_view.frame().invalidate(_view._splitter.bounds);
				_view.invalidate_view(view_invalid::options_save);
			});
		}
	};

	class strip_splitter_controller final : public view_controller
	{
		view_frame& _view;

	public:
		explicit strip_splitter_controller(view_frame& view) :
			view_controller(view, view._strip_splitter.bounds), _view(view)
		{
		}

	private:
		void released() noexcept override
		{
			_view._strip_splitter.tracking = false;
			_view.frame().invalidate(_view._strip_splitter.bounds);
		}

	public:
		platform::cursor cursor() const override { return platform::cursor::up_down; }

		void draw(render::draw_context& dc) override
		{
			const auto& s = _view._strip_splitter;
			draw_splitter_handle(dc, s.bounds, s.width, true, s.tracking, true);
		}

		bool on_event(const ui::controller_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_view._strip_splitter.tracking = true;
				_view.drag_strip_splitter(e.loc);
			},
			                    [this](const ui::pointer_move_event& e)
			{
				if (_view._strip_splitter.tracking) _view.drag_strip_splitter(e.loc);
			}, [this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				if (!_view._strip_splitter.tracking) return;

				_view.drag_strip_splitter(e.loc);
				_view._strip_splitter.tracking = false;
				_view.frame().invalidate(_view._strip_splitter.bounds);
				_view.invalidate_view(view_invalid::options_save);
			});
		}
	};
}

view_frame::~view_frame() = default;

ui::frame& view_frame::owner()
{
	return _app.window();
}

void view_frame::panel_changed(const bool fills)
{
	reset_controller();
	_panel_fills = fills;
	_splitter.tracking = false;
	_strip_splitter.tracking = false;
}

bool view_frame::in_panel(const pointi loc) const
{
	const auto* const p = panel();
	return p && p->_bounds.contains(loc);
}

void view_frame::drag_splitter(const pointi loc)
{
	const auto& s = _splitter;
	const auto available = std::max(0, _extent.cx - s.width);
	if (available <= 0) return;

	// The pointer holds the middle of the strip, so the grab point does not jump on the first move.
	const auto panel_width = clamp_pane_width(_extent.cx - loc.x - s.width / 2, available, s.min_pane);
	const auto pos = std::max(1, core::mul_div(panel_width, settings_t::view_splitter_max, available));

	if (setting.set_view_splitter(_state.view_mode(), pos))
	{
		// Direct pointer input, so lay out and repaint inside this message. Deferring to idle would
		// paint the strip at its new position while the panes are still at the old one. The setting
		// is written once the drag ends rather than on every move.
		frame().layout();
		frame().redraw_now();
	}
}

void view_frame::drag_strip_splitter(const pointi loc)
{
	const auto& s = _strip_splitter;
	const auto available = std::max(0, _extent.cy - s.width);
	if (available <= 0) return;

	const auto strip_height = clamp_strip_height(_extent.cy - loc.y - s.width / 2, available, s.min_pane, s.min_other);
	const auto pos = std::max(1, core::mul_div(strip_height, settings_t::view_splitter_max, available));

	if (setting.strip_splitter_pos != pos)
	{
		setting.strip_splitter_pos = pos;
		frame().layout();
		frame().redraw_now();
	}
}

// The view takes what the panel, the splitter and the strip leave: the panel the share of the width the
// view keeps for it - all of it when it is the whole frame - and the strip a band along the base.
void view_frame::on_window_layout(render::measure_context& mc, const sizei extent, const bool /*is_minimized*/)
{
	const auto resized = extent != _extent;
	_extent = extent;

	const auto scale_factor = mc.scale_factor;
	auto* const panel = this->panel();
	const auto has_panel = panel != nullptr;
	const auto fills = has_panel && _panel_fills;
	const auto splitter_width = has_panel && !fills ? core::mul_div(mc.scroll_width, 3, 5) : 0;
	const auto min_pane = core::round(200 * scale_factor);
	const auto available = std::max(0, extent.cx - splitter_width);
	const auto stored = setting.view_splitter(_state.view_mode());
	// Faces has a group list as well as the inspector. Leave the largest share for the faces themselves.
	const auto default_width = _state.view_mode() == view_type::faces
	                               ? std::clamp(available / 4, core::round(280 * scale_factor),
	                                            core::round(360 * scale_factor))
	                               : std::max(extent.cx / 4, core::round(400 * scale_factor));
	const auto preferred = stored > 0 ? core::mul_div(available, stored, settings_t::view_splitter_max) : default_width;
	const auto panel_width = fills ? extent.cx : has_panel ? clamp_pane_width(preferred, available, min_pane) : 0;
	const auto content_right = std::max(0, extent.cx - panel_width - splitter_width);
	const auto has_strip = _strip_wanted && content_right > 0;
	const auto strip_splitter_height = has_strip ? core::mul_div(mc.scroll_width, 3, 5) : 0;
	const auto available_y = std::max(0, extent.cy - strip_splitter_height);
	const auto min_strip = core::round(96 * scale_factor);
	const auto min_view_y = core::round(160 * scale_factor);
	const auto default_strip = std::min(core::round(150 * scale_factor), available_y / 3);
	const auto preferred_strip = setting.strip_splitter_pos > 0 ? core::mul_div(available_y, setting.strip_splitter_pos,
	                                                                            settings_t::view_splitter_max)
	                                                            : default_strip;
	const auto strip_height = has_strip ? clamp_strip_height(preferred_strip, available_y, min_strip, min_view_y) : 0;
	const auto view_bottom = std::max(0, extent.cy - strip_height - (strip_height > 0 ? strip_splitter_height : 0));

	_view_bounds = recti(0, 0, content_right, view_bottom);
	_strip_splitter.bounds = strip_height > 0 && strip_splitter_height > 0
	                             ? recti(0, view_bottom, content_right, view_bottom + strip_splitter_height)
	                             : recti{};
	_strip_splitter.width = strip_splitter_height;
	_strip_splitter.min_pane = min_strip;
	_strip_splitter.min_other = min_view_y;
	if (_strip)
	{
		_strip->bounds = recti(0, extent.cy - strip_height, content_right, extent.cy);
		_strip->is_visible(strip_height > 0 && content_right > 0);
	}
	_splitter.bounds = splitter_width > 0 ? recti(content_right, 0, content_right + splitter_width, extent.cy)
	                                      : recti{};
	_splitter.width = splitter_width;
	_splitter.min_pane = min_pane;

	view().layout(mc, _view_bounds.extent());
	if (panel) panel->layout_panel(mc, recti(content_right + splitter_width, 0, extent.cx, extent.cy));
	if (resized && _state.view_mode() == view_type::faces && active_controller())
		_state.invalidate_view(view_invalid::controller | view_invalid::tooltip);
}

void view_frame::on_window_paint(render::draw_context& dc)
{
	dc.time_now = core::now();
	dc.colors.alpha = 1.0;
	dc.colors.overlay_alpha = 1.0;

	if (!_view_bounds.is_empty())
	{
		render::scoped_clip clip(dc, _view_bounds);
		view().render(dc, active_controller());
	}

	if (const auto* const panel = this->panel()) panel->render_panel(dc);

	if (!_splitter.bounds.is_empty())
	{
		// In the panel's colour, so the strip reads as part of it until the user touches it.
		dc.draw_rect(_splitter.bounds, core::color(ui::style::colors.dialog_background, dc.colors.alpha));
	}

	if (!_strip_splitter.bounds.is_empty())
	{
		dc.draw_rect(_strip_splitter.bounds, core::color(ui::style::colors.dialog_background, dc.colors.alpha));
		if (!_strip_splitter.tracking &&
		    (!active_controller() || active_controller()->bounds() != _strip_splitter.bounds))
		{
			draw_splitter_handle(dc, _strip_splitter.bounds, _strip_splitter.width, false, false, true);
		}
	}

	if (auto* const c = active_controller())
	{
		c->draw(dc);
	}

	draw_keyboard_focus(dc);
	draw_status(dc);

	if (setting.show_debug_info && active_controller())
	{
		const auto c = core::color(1.0f, 0.0f, 0.0f, 1.0f);
		const auto pad = core::round(2 * dc.scale_factor);
		dc.draw_border(_controller_bounds, _controller_bounds.inflate(pad), c, c);
	}
}

namespace
{
	struct drawn_element
	{
		view_element* element = nullptr;
		// Where the element's own coordinates are drawn in the frame.
		pointi offset;
	};

	drawn_element find_drawn(view_element& e, const pointi offset, const ui::element_id id)
	{
		if (e.id() == id) return {&e, offset};
		drawn_element found;
		const auto below = offset + e.children_offset();
		e.visit_children([&](view_element& child)
		{
			if (!found.element) found = find_drawn(child, below, id);
		});
		return found;
	}
}

// The view draws its own content and works it through the gestures it hands the frame, so none of that content is
// served as a window serves its tree - nothing in it takes the pointer or the keyboard of itself, the selection panel's
// document among it - but the element the gesture under the pointer acts on is offered, for as long as the view shows
// it: the gesture stays while it is there, and goes once it is not.
void view_frame::visit_elements(core::function_ref<void(view_element&, pointi)> visit)
{
	if (_strip) visit(*_strip, {});
	if (auto* const panel = this->panel()) panel->visit_elements(visit);
	if (_gesture_target == 0) return;

	drawn_element target;
	view().visit_elements([&](view_element& root, const pointi offset)
	{
		if (!target.element) target = find_drawn(root, offset, _gesture_target);
	});
	if (target.element) visit(*target.element, target.offset);
}

std::vector<keyboard_region> view_frame::keyboard_regions() const
{
	auto regions = view().keyboard_regions();

	if (auto* const panel = this->panel(); panel && !panel->_bounds.is_empty())
	{
		std::vector<view_element*> roots;
		roots.reserve(panel->_controls.size());
		for (const auto& c : panel->_controls)
			if (c) roots.push_back(c.get());
		regions.push_back({keyboard_area::panel, std::move(roots), panel->elements_offset(), panel->_bounds,
		                   [panel](const recti r) { panel->scroll_into_view(r.offset(-panel->elements_offset())); }});
	}

	return regions;
}

std::optional<keyboard_region> view_frame::keyboard_region_of(const keyboard_area area) const
{
	for (auto& region : keyboard_regions())
	{
		if (region.area == area) return std::move(region);
	}

	return {};
}

std::vector<keyboard_part> view_frame::keyboard_parts(const keyboard_area area) const
{
	const auto region = keyboard_region_of(area);
	return region ? find_keyboard_parts(region->roots, region->offset) : std::vector<keyboard_part>{};
}

std::optional<keyboard_part> view_frame::focused_part()
{
	if (_keyboard.area == keyboard_area::view) return {};

	const auto parts = keyboard_parts(_keyboard.area);
	const auto element = _keyboard.element;
	const auto found = std::ranges::find_if(parts, [&](const keyboard_part& part)
	{ return part.element->id() == element && part.index == _keyboard.index; });

	if (found != parts.end())
	{
		// It outlived its press, so a later rebuild - counts arriving long after - is followed like any other.
		_keyboard.pressed = false;
		_keyboard.bounds = found->bounds;
		return *found;
	}

	// Rebuilt - the sidebar counted again, the pane followed the selection - so the part now nearest where it was
	// takes its place. A part its own press took away at once is not followed: what the press did has moved the
	// user on.
	if (_keyboard.pressed || parts.empty()) return {};

	const auto was = _keyboard.bounds.center();
	const auto nearest = std::ranges::min_element(parts, {}, [was](const keyboard_part& part)
	{
		const auto at = part.bounds.center();
		return std::abs(at.x - was.x) + std::abs(at.y - was.y);
	});

	_keyboard.element = nearest->element->id();
	_keyboard.index = nearest->index;
	_keyboard.bounds = nearest->bounds;
	return *nearest;
}

void view_frame::keyboard_to(const keyboard_area area, const keyboard_part* part)
{
	const auto was_on_view = _keyboard.area == keyboard_area::view;

	if (part && area != keyboard_area::view)
	{
		_keyboard = {area, part->element->id(), part->index, part->bounds, false};
		if (const auto region = keyboard_region_of(area); region && region->reveal) region->reveal(part->bounds);
	}
	else
	{
		_keyboard = {};
	}

	frame().invalidate();

	// The view's own content has just taken the keyboard, or let it go to a part.
	if (was_on_view != (_keyboard.area == keyboard_area::view))
	{
		const auto& f = frame();
		focus_changed(f.has_focus(), f.focused_control());
	}
}

bool view_frame::keyboard_part_key_down(const platform::key key, const platform::key_state keys)
{
	if (_keyboard.area == keyboard_area::view || keys.alt) return false;

	const auto part = focused_part();

	if (!part)
	{
		keyboard_to(keyboard_area::view, nullptr);
		return false;
	}

	if (key == platform::key::escape && _keyboard.area != keyboard_area::panel)
	{
		keyboard_to(keyboard_area::view, nullptr);
		return true;
	}

	if (key == platform::key::enter || key == platform::key::space)
	{
		_keyboard.pressed = true;
		press_keyboard_part(*this, *part);
		return true;
	}

	if (keys.has_command_modifier()) return false;

	// Each link of the panel is a stop of its own, as each of its controls is; elsewhere an area's parts are one.
	auto group = keyboard_parts(_keyboard.area);
	if (_keyboard.area == keyboard_area::panel)
		std::erase_if(group, [&part](const keyboard_part& p) { return p.element != part->element; });

	const auto from = static_cast<int>(
		std::ranges::find_if(group, [&part](const keyboard_part& p) { return p.is(*part); }) - group.begin());
	const auto to = step_keyboard_part(group, from, key);
	if (to < 0) return false;

	_keyboard_cues = true;
	if (to != from) keyboard_to(_keyboard.area, &group[to]);
	return true;
}

// Where the keyboard is, where nothing else shows it: around the part it is on, and around the view's own content
// once the keyboard has moved there.
void view_frame::draw_keyboard_focus(render::draw_context& dc)
{
	const auto& f = frame();
	if (!f.has_focus() || f.focused_control()) return;

	if (const auto part = focused_part())
	{
		const auto region = keyboard_region_of(_keyboard.area);
		const render::scoped_clip clip(dc, region ? region->clip : recti(_extent));
		draw_keyboard_ring(dc, part->bounds);
	}
	else if (_keyboard_cues && _keyboard.area == keyboard_area::view && !_view_bounds.is_empty())
	{
		const auto ring = view().keyboard_bounds();
		const render::scoped_clip clip(dc, _view_bounds);
		draw_keyboard_ring(dc, ring.is_empty() ? _view_bounds : ring, ring.is_empty());
	}
}

// The panel scrolls only up and down; the view takes either axis.
bool view_frame::on_wheel(const platform::wheel_event& e)
{
	const auto vertical = e.axis == platform::wheel_axis::vertical;
	auto handled = false;
	if (vertical && in_panel(e.loc)) handled = panel()->on_wheel(e);
	else if (in_view(e.loc))
		handled = dispatch_wheel(e.loc, e.delta, e.keys, e.axis, vertical ? _wheel_vertical : _wheel_horizontal);
	update_controller(e.loc);
	return handled;
}

void view_frame::focus_changed(const bool has_focus, ui::control* const child)
{
	core::trace(std::format("render_window::focus {}", has_focus));
	// A control that takes the keyboard takes it off any drawn part, as a press does.
	if (has_focus && child) _keyboard = {};
	view().focus(has_focus && !child && _keyboard.area == keyboard_area::view);
	if (auto* const panel = this->panel(); child && panel) panel->focus_changed(has_focus, child);
	if (focus_listener) focus_listener(has_focus, child);
	frame().invalidate();
}

view_controller_ptr view_frame::controller_from_location(const pointi loc, hit_test_context& ctx)
{
	auto gesture = [&]() -> view_controller_ptr
	{
		if (ctx.occluded(_splitter.bounds))
		{
			return std::make_unique<panel_splitter_controller>(*this);
		}

		if (ctx.occluded(_strip_splitter.bounds))
		{
			return std::make_unique<strip_splitter_controller>(*this);
		}

		if (in_panel(loc))
		{
			auto* const panel = this->panel();
			ctx.confine(panel->_bounds);
			return panel->controller_from_location(loc, ctx);
		}

		if (!in_view(loc)) return nullptr;
		ctx.confine(_view_bounds);
		return view().controller_from_location(*this, loc, ctx);
	}();

	// What it acts on is offered among the frame's elements while the view shows it (visit_elements).
	_gesture_target = gesture ? gesture->target() : 0;
	return gesture;
}

void bar_frame::on_window_layout(render::measure_context& mc, const sizei extent, const bool is_minimized)
{
	if (is_minimized) return;
	_extent = extent;

	std::vector<ui::control*> shown;
	if (_kind == kind::title) _app.layout_title_bar(mc, extent, shown);
	else _app.layout_status_bar(mc, extent, shown);
	_controls = std::move(shown);
	frame().invalidate();
}

void bar_frame::on_window_paint(render::draw_context& dc)
{
	if (_kind == kind::title) _app.paint_title_bar(dc);
	else _app.draw_status_bar(dc);

	for (auto* const c : _controls)
	{
		if (!c || !c->is_visible()) continue;
		const auto foreground = dc.colors.foreground;
		if (_kind == kind::status && c->id() == _app._receipt_link) dc.colors.foreground = core::rgba(104, 183, 255);
		c->render(dc, {});
		dc.colors.foreground = foreground;
	}
}

void bar_frame::visit_elements(core::function_ref<void(view_element&, pointi)> visit)
{
	const auto controls = _controls;
	for (auto* const c : controls)
		if (c) visit(*c, {});
}

// The title bar moves the window by any part of it that is neither the title nor a control.
bool bar_frame::is_caption_area(const pointi loc) const
{
	return _kind == kind::title && !_app._title_bounds.contains(loc);
}

void bar_frame::on_pointer_move(const platform::pointer_event& e)
{
	if (_kind == kind::title) _app.title_bar_mouse_move(e.loc);
	else _app.update_status_hover(e.loc);
}

void bar_frame::on_pointer_leave(const platform::pointer_event& /*e*/)
{
	if (_kind == kind::title) _app.title_bar_mouse_leave();
	else _app.update_status_hover({-1, -1});
}

void bar_frame::on_pointer_down(const platform::pointer_event& e)
{
	if (e.button != platform::pointer_button::left) return;
	_title_pressed = _kind == kind::title;
}

// The title is clicked only by a press it saw: the release after a press that closed a menu is not a click.
void bar_frame::on_pointer_up(const platform::pointer_event& e)
{
	if (e.button != platform::pointer_button::left) return;
	if (std::exchange(_title_pressed, false)) _app.title_bar_click(e.loc);
}

void bar_frame::focus_changed(const bool has_focus, ui::control* const child)
{
	_app.focus_changed(has_focus, child);
}

void bar_frame::command_hover(const ui::command_ptr& c, const recti window_bounds)
{
	_app.command_hover(c, window_bounds);
}

bool bar_frame::on_event(const ui::frame_event& event)
{
	return ui::dispatch(event, [this](const ui::pointer_move_event& e) { on_pointer_move(e); },
	                    [this](const ui::pointer_leave_event& e) { on_pointer_leave(e); },
	                    [this](const ui::pointer_down_event& e) { on_pointer_down(e); },
	                    [this](const ui::pointer_up_event& e) { on_pointer_up(e); },
	                    [this](const ui::focus_changed_event& e) { focus_changed(e.has_focus, e.child); },
	                    [this](const ui::command_hover_event& e) { command_hover(e.command, e.window_bounds); });
}

// The frame's own menu: the title and status bars offer it, and so does anywhere the view under the pointer
// names none of its own.
static const view_menu s_frame_menu = {
	.list =
		{
			commands::refresh,
			commands::tool_eject,
			commands::none,
			commands::options,
			commands::favorite_tags,
			commands::none,
			commands::view_show_sidebar,
			commands::view_favorite_tags,
			commands::none,
			commands::large_font,
		},
};

std::vector<ui::command_ptr> bar_frame::menu(const pointi loc)
{
	// As app_frame::menu: the keyboard's menu has been opened already.
	if (loc == pointi{-1, -1}) return {};
	return _app.context_menu(s_frame_menu);
}

app_frame::app_frame() :
	_item_index(*this, _locations),
	_player(std::make_shared<av_player>(*this, [&index = _item_index](const core::file_path path, const double position)
{ index.save_media_position(path, position); })),
	_state(*this, *this, _item_index, _player), _edit_view_state(_state), _db(_state.item_index)
{
	// The window's three panes, and the strip under the main view, a pane of the main view's frame, which owns it.
	// Each shows the view the application names now: the views are made below, each with the pane it is drawn in.
	_title_pane = std::make_unique<bar_pane>(bar_frame::style(), *this, bar_frame::kind::title);
	_body_pane = std::make_unique<view_pane>(view_frame::view_style(), *this, _state,
	                                         [this]() -> view_base& { return *_view; });
	_status_pane = std::make_unique<bar_pane>(bar_frame::style(), *this, bar_frame::kind::status);
	body()._strip = std::make_unique<view_pane>(view_frame::view_style(), *this, _state,
	                                            [this]() -> view_base& { return *_view_selector; });
	// A press on the strip picks an item and leaves the keyboard where it was.
	strip()._press_takes_keyboard = false;
	_app_logo = std::make_unique<app_logo_element>(_state);

	auto& body = this->body();
	_view_sync = std::make_unique<sync_view>(_state, body);
	_view_tags = std::make_unique<tags_view>(_state, body);
	_view_tag_review = std::make_unique<tag_review_view>(_state, body);
	_view_options = std::make_unique<options_view>(_state, body,
	                                               options_view_actions{[this](const std::string_view code)
	{ select_language(code); }, [this] { index_maintenance_invoke(_state, window()); }, [this] {
		return std::static_pointer_cast<void>(std::make_shared<pause_media>(_state));
	}, [this] { return ask_to_save_options(window()); }});
	_view_import = std::make_unique<import_view>(_state, body);
	_view_locate = std::make_unique<locate_view>(_state, body);
	_view_explore = std::make_unique<explore_view>(_state, body);
	_view_faces = std::make_unique<faces_view>(_state, body);
	_view_rename = std::make_unique<rename_view>(_state, body);
	_view_batch = std::make_unique<batch_tool_view>(_state, body);
	_view_items = std::make_unique<items_view>(_state, body);
	_view_selector = std::make_unique<selector_view>(_state, strip(),
	                                                 [this](const df::item_element_ptr& item,
	                                                        const platform::key_state keys)
	{ select_from_selector(item, keys); });
	_view_edit = std::make_unique<edit_view>(_state, body, _edit_view_state);
	_view_movie = std::make_unique<movie_view>(_state, body, _movie_view_state);
	_view_media = std::make_unique<media_view>(_state, body);

	// The main frame shows a view from construction: Items, which view_mode(view_type::items) selects moments later.
	_view = _view_items.get();
}

app_frame::~app_frame()
{
	stop_workers();
	// Order matters: workers drop what their queues hold as they stop, and a dropped task holding the last
	// reference to UI-owned state hands it to _ui_queue rather than destroying it on the worker (see
	// ui_owned_ptr). Stopping first and draining second is what makes those hand-backs land here, on the
	// UI thread, while the objects they reference are still alive.
	(void)_ui_queue.take_all();
	_state.close();

	// The views go before the panes they are drawn in, and a pane's gesture, or its panel's, can be on what a view
	// made, so the panes let go of their gestures first.
	body().reset_controller();
	strip().reset_controller();
	if (_other_screen) _other_screen->pane().reset_controller();

	core::log(__FUNCTION__, "destruct");
}

void app_frame::frame_tick()
{
	core::assert_true(platform::is_ui_thread());
	core::bump(render::ui_perf.frame_prepares);

	auto& vf = body();

	// _view is only assigned by view_changed, which init() reaches after the frame exists.
	if (!platform::is_closing() && _view)
	{
		const auto time_now = core::now();
		const auto display_frequency = platform::display_frequency();
		const auto animation_delay_ms = 1000 / display_frequency;
		constexpr auto idle_delay_ms = 1000 / render::default_ticks_per_second;

		// The library steps the registered animations, at the display's rate, whatever this frame delay is.
		auto is_animating = false;
		const auto animations = ui::animation_count();
		core::record_peak(render::ui_perf.animations_peak, static_cast<uint32_t>(animations));
		if (animations != 0) core::bump(render::ui_perf.prepares_registered_anim);

		// The picture's fades step here instead, each frame closing the part its own length gives - held as the
		// library holds its frames, so a stall, a breakpoint or a first frame cannot snap a fade to its target.
		const auto prepare_us = core::now_us();
		const auto elapsed_s = _last_prepare_us == 0
		                           ? 1.0 / display_frequency
		                           : std::clamp((prepare_us - _last_prepare_us) / 1'000'000.0, 1.0 / 240.0, 1.0 / 15.0);
		_last_prepare_us = prepare_us;

		const auto display = _state.display_state();
		auto frame_delay = idle_delay_ms;

		if (display)
		{
			is_animating |= display->step(ui::animation_step(elapsed_s));
			if (is_animating) core::bump(render::ui_perf.prepares_display_anim);

			// If a cloud-only item was hydrated by viewing it, rescan so its items-view
			// thumbnail and index state refresh.
			_state.rescan_hydrated_display_item();

			const auto prepare_result = display->update_for_present(time_now);

			if (prepare_result == render_valid::invalid || is_animating)
			{
				if (prepare_result == render_valid::invalid) core::bump(render::ui_perf.prepares_display_invalid);
				invalidate_status();
				const auto dirty = is_animating || setting.show_debug_info ? recti{} : display->invalid_bounds();
				vf.frame().invalidate(dirty);
				if (_other_screen) _other_screen->pane().frame().invalidate();
			}
			else if (prepare_result == render_valid::present)
			{
				// Only what changed in place is shown again: the software renderer replays that region alone.
				vf.frame().redraw(display->present_bounds());
				// Another screen shows the same picture, all of it.
				if (_other_screen) _other_screen->pane().frame().redraw();
			}

			if (is_animating || display->is_playing_media() || display->is_running_c64())
			{
				frame_delay = std::min(frame_delay, animation_delay_ms);
			}
		}

		const auto progress = _view->progress();

		if (_app_logo && _show_bars && !_title_bounds.is_empty())
		{
			// Only the logo's texture changed, so redraw that rectangle in place without rebuilding the scene
			// when the texture is already live; fall back to invalidate before the first paint.
			if (_app_logo->step_plasma(time_now, render::animations_enabled() && !vf.is_occluded()))
			{
				const auto logo_rect = _app_logo->invalidate_bounds();
				if (_app_logo->can_redraw_plasma() && !logo_rect.is_empty()) title_bar().frame().redraw(logo_rect);
				else title_bar().frame().invalidate(logo_rect);
			}
		}

		if (_app_logo && _app_logo->plasma_is_active())
		{
			frame_delay = std::min(frame_delay, 1000 / plasma::frames_per_second);
		}

		// A playing movie needs the cadence video playback gets: left on the idle timer the preview
		// advanced five times a second, which reads as the picture stepping rather than playing. The view
		// repaints itself only when its picture can have changed - a frame of the movie, not of the display.
		if (_state.view_mode() == view_type::movie && _view_movie && _view_movie->is_playing())
		{
			_view_movie->tick();
			frame_delay = std::min(frame_delay, animation_delay_ms);
		}

		if (command_progress_needs_animation(progress.active, progress.total))
		{
			frame_delay = std::min(frame_delay, animation_delay_ms);
		}

		// A tutorial's steps and its pointer move at the display's rate; once it has finished it goes.
		if (_tutorial)
		{
			_tutorial->tick();
			if (_tutorial->is_finished()) _tutorial.reset();
			frame_delay = std::min(frame_delay, animation_delay_ms);
		}

		if (vf.is_occluded() && !(_other_screen && !_other_screen->pane().is_occluded()))
		{
			frame_delay = 200;
		}

		_frame_delay = frame_delay;
		platform::set_frame_delay(std::chrono::milliseconds{frame_delay});
	}
}

void app_frame::invalidate_status() const
{
	if (setting.show_debug_info)
	{
		body().frame().invalidate();
	}
}

void app_frame::update_overlay()
{
	{
		const bool show_overlays = _state.should_show_overlays();

		if (show_overlays != body().show_cursor())
		{
			body().show_cursor(show_overlays);
			_view_media->overlay_alpha_target = show_overlays ? 1.0f : 0.0f;
			const auto display = _state.display_state();
			const auto overlay_target = show_overlays ? 1.0f : 0.0f;

			ui::animate(this, [this, display, overlay_target]
			{
				// Gated and timed as animate_alpha is: under the CPU renderer the overlay takes its
				// new state at once, and elsewhere the fade lasts as long at any refresh rate.
				const auto approach = [this](float& value, const float target)
				{
					const auto dd = target - value;
					if (fabs(dd) <= 0.001f) return false;
					value = render::animations_enabled() ? value + dd * ui::animation_step() : target;
					body().invalidate_view(view_invalid::view_redraw);
					return true;
				};

				auto invalidate = approach(_view_media->overlay_alpha, _view_media->overlay_alpha_target);
				if (display && approach(display->_zoom_overlay_alpha, overlay_target)) invalidate = true;
				return invalidate;
			});

			if (!show_overlays && _bubble)
			{
				_bubble->hide();
			}

			invalidate_view(view_invalid::animations);
		}
	}
}

void app_frame::tick()
{
	const auto display = _state.display_state();

	if (display && display->_session)
	{
		display->_session->mute(display->_mute_preview);
		display->_session->adjust_volume();
	}

	// A running Commodore 64 follows the volume as the player does, up to the device's own full scale.
	if (display && display->_c64)
	{
		display->_c64->volume(std::clamp(setting.media_volume, 0, 1000) / 1000.0);
	}

	// _view is assigned by the first view_changed, which init() reaches after the window - and its
	// timer - already exist, so a tick can land in between.
	if (_app_frame && _app_frame->is_visible() && _view)
	{
		const auto time_now = core::now();

		_state.tick(&body(), time_now);
		_view_items->retry_visible_thumbnails(time_now);
		_view_items->follow_first_read(time_now);
		// The window can move to the screen the other one is on, and screens come and go: listed once for both.
		const auto monitors = platform::monitors();
		if (setting.show_other_screen) update_other_screen(monitors);
		if (_other_screen) _other_screen->view().tick(time_now);
		update_other_screen_side(monitors);
		// The sidebar is embedded in the items view and shares its frame, so nothing else ticks it.
		if (_view_items->sidebar_visible()) _view_items->sidebar().tick();
		body().tick();
		strip().tick();

		if (_state.view_mode() == view_type::movie) _view_movie->tick();
		if (_state.view_mode() == view_type::explore) _view_explore->tick_model();

		const auto progress = _view->progress();
		const auto repaint = status_repaints(progress.active, progress.total, setting.show_debug_info);

		if (repaint.status_bar && _show_bars)
		{
			status_bar().frame().invalidate();
		}

		if (repaint.view)
		{
			body().frame().invalidate();
		}

		_search_color_lerp.target = _state.item_index.searching > 0 ? 255 : 0;
		if (_search_edit && _search_color_lerp.step())
		{
			_search_edit->set_background(
				_search_color_lerp.lerp(ui::style::colors.edit_background, ui::style::colors.important_background));
		}

		const auto logical_bounds = _view_items->calc_logical_items_bounds();
		const auto eviction_guard = _last_texture_eviction_bounds
		                                ? _last_texture_eviction_bounds->inflate(0, logical_bounds.height() / 2)
		                                : recti{};
		const auto outside_eviction_guard = !_last_texture_eviction_bounds ||
		                                    logical_bounds.left < eviction_guard.left ||
		                                    logical_bounds.right > eviction_guard.right ||
		                                    logical_bounds.top < eviction_guard.top ||
		                                    logical_bounds.bottom > eviction_guard.bottom;

		if (outside_eviction_guard)
		{
			_last_texture_eviction_bounds = logical_bounds;
			free_graphics_resources(true, true);
			df::trim_thumbnail_blobs(_state.search_items().items(), logical_bounds, df::max_thumbnail_bytes);
		}

		update_overlay();
	}

	if (_search_predictions_frame)
	{
		if (!_search_has_focus && _search_predictions_frame->frame().is_visible())
		{
			hide_search_predictions();
		}
	}

	if (_folder_change_time != 0.0)
	{
		constexpr auto folder_change_settle_seconds = 1.0;

		if ((core::now() - _folder_change_time) > folder_change_settle_seconds)
		{
			_folder_change_time = 0.0;
			// The notification only says something touched the folder. Refreshing re-opens the whole
			// search, so let the index decide whether anything actually differs first.
			_item_index.queue_validate_changed_folders(_folders_changed);
			_folders_changed.clear();
		}
	}

	if (_instance_claim_retry && _instance_ready && !_instance_receiver && setting.reuse_existing_window &&
	    core::now() >= _next_instance_claim)
	{
		constexpr auto instance_claim_seconds = 2.0;
		_next_instance_claim = core::now() + instance_claim_seconds;
		reuse_running_instance(false);
	}

	// docs/faces.md#64-the-face-database: a window that only reads the face book takes it over within a few seconds of
	// the window writing it closing, and a book whose change could not be written is written again.
	if (_state.item_index.faces().book_needs_polling() && core::now() >= _next_face_book_poll)
	{
		constexpr auto face_book_poll_seconds = 2.0;
		_next_face_book_poll = core::now() + face_book_poll_seconds;
		queue_database([](database& db) { db.poll_faces(); });
	}

	if (_invalids != view_invalid::none)
	{
		idle();
	}

	// A recording that has written its length, or failed, is finished here and said so.
	if (_recording && _recording->is_finished())
	{
		const auto summary = finish_recording();
		if (_recording_ended) _recording_ended(summary);
	}
}

// A run with a profile of its own - a tutorial or a test - reports nothing to diffractor.com: a fresh profile would
// count as a new install, and its crashes are the developer's to see. Nor does an agent session, unless it was
// started to reach the network, and one whose window is not on the desktop plays nothing aloud. -collection makes
// that folder the whole collection, and opens the window on it. Applied over the settings each time they are read,
// so nothing a profile saved on an earlier run outlasts what this one was started with.
void app_frame::apply_run_settings()
{
#ifndef WINSTORE
	if (!df::run_reports_to_diffractor())
	{
#ifndef DIFFRACTOR_PACKAGE_UPDATES
		setting.check_for_updates = false;
#endif
		setting.send_crash_dumps = false;
	}
#endif

	if (_mcp && !_mcp->is_console() && _mcp->options().presence != ui::agent_presence::visible)
	{
		setting.media_volume = 0;
	}

	if (!command_line.collection_folder.empty())
	{
		setting.collection = {};
		setting.collection.more_folders = command_line.collection_folder;
		if (command_line.folder_path.is_empty())
			command_line.folder_path = core::item_selector(command_line.collection_folder);

		// The collection is all such a run has been to: a new profile offers the user's own folders - their name,
		// and where they keep things - and a film of the run would show them.
		_state.recent_folders._items = {command_line.collection_folder};
		_state.recent_searches._items = {command_line.collection_folder};
	}
}

std::string app_frame::start_recording(const screen_recording_request& request)
{
	if (_recording) return "the window is already being recorded";
	if (!core::is_path(request.path.str()))
		return std::format("give the full path of the movie to write: {}", request.path);

	// A platform that records the window's own pixels cannot ask the desktop where the window is, nor where the
	// pointer is over it: the frame is asked, on the UI thread, as each frame of the movie is captured. One that
	// records the desktop asks it instead, and does not look at these.
	auto launch = request;
	// By id: the recording can outlast the window.
	const auto window = this->window().id();

	if (!launch.client_origin)
	{
		launch.client_origin = [window]
		{
			const auto* const frame = ui::find_frame(window);
			return frame ? frame->client_to_screen({}) : pointi{};
		};
	}

	if (!launch.window_pointer)
	{
		launch.window_pointer = [window]() -> std::optional<pointi>
		{
			auto* const frame = ui::find_frame(window);
			if (!frame) return {};
			return frame->cursor_location();
		};
	}

	_recording = start_screen_recording(launch);
	if (!_recording) return "this platform cannot record its window";

	core::log(__FUNCTION__, std::format("Recording {}", request.path));
	return {};
}

std::string app_frame::finish_recording()
{
	if (!_recording) return {};

	_recording->stop();
	auto summary = _recording->summary();
	_recording.reset();
	core::log(__FUNCTION__, summary);
	return summary;
}

static constexpr auto s_recent_folders = "recent_folders";
static constexpr auto s_recent_searches = "recent_searches";
static constexpr auto s_recent_apps = "recent_apps";
static constexpr auto s_recent_tags = "recent_tags";
static constexpr auto s_recent_locations = "recent_locations";
static constexpr auto s_group_order = "group_order";
static constexpr auto s_sort_order = "sort_order";
static constexpr auto s_media_filter = "media_filter";
static constexpr auto s_unsettled_starts = "unsettled_starts";
static constexpr auto s_options_version = "options_version";

// Bump when a release changes what a stored option means, so a value written by an older build can
// be translated once. 1: "date created" used to resolve the capture time, which is now its own
// order. Migrating on every start instead would make the order it migrates away from unreachable.
static constexpr uint32_t options_version = 1;

// Rolling a release back is ordinary, and both settings and the cache are shared with whatever
// version the user goes back to. The long-standing keys therefore keep a value every build
// understands, and the true order lives beside them under its own key. The rules are
// `group_order_older_builds_understand` and `resolve_stored_order` in model_items.h.
static constexpr auto s_group_order_ex = "group_order_ex";
static constexpr auto s_sort_order_ex = "sort_order_ex";

void app_frame::load_options(const platform::setting_file_ptr& store)
{
	if (store->root_created())
	{
		const core::cached default_folders[] = {
			known_path(platform::known_folder::pictures).text(),  known_path(platform::known_folder::video).text(),
			known_path(platform::known_folder::music).text(),     known_path(platform::known_folder::desktop).text(),
			known_path(platform::known_folder::downloads).text(),
		};

		for (const auto& f : default_folders)
		{
			_state.recent_folders.add(f);
			_state.recent_searches.add(f);
		}

		saved_current_search = known_path(platform::known_folder::pictures).text();
	}
	else
	{
		_state.recent_folders.read({}, s_recent_folders, store);
		_state.recent_searches.read({}, s_recent_searches, store);
		_state.recent_apps.read({}, s_recent_apps, store);
		_state.recent_tags.read({}, s_recent_tags, store);
		_state.recent_locations.read({}, s_recent_locations, store);

		auto group_order = static_cast<uint32_t>(group_by::file_type);
		auto sort_order = static_cast<uint32_t>(sort_by::name);
		store->read({}, s_group_order, group_order);
		store->read({}, s_sort_order, sort_order);

		auto group_order_ex = group_order;
		auto sort_order_ex = sort_order;
		const auto has_group_ex = store->read({}, s_group_order_ex, group_order_ex);
		const auto has_sort_ex = store->read({}, s_sort_order_ex, sort_order_ex);

		_starting_group_order = resolve_stored_order<group_by>(group_order, group_order_ex, has_group_ex,
		                                                       group_order_older_builds_understand);
		_starting_sort_order = resolve_stored_order<sort_by>(sort_order, sort_order_ex, has_sort_ex,
		                                                     sort_order_older_builds_understand);

		uint32_t stored_options_version = 0;
		store->read({}, s_options_version, stored_options_version);

		// Someone who chose "date created" wanted when the picture was taken, so keep giving them that
		// (#184). Once only: after this the two orders are separate choices and both must stick.
		if (stored_options_version < 1)
		{
			if (_starting_group_order == group_by::date_created) _starting_group_order = group_by::date_original;
			if (_starting_sort_order == sort_by::date_created) _starting_sort_order = sort_by::date_original;
		}

		std::string media_filter;
		store->read({}, s_media_filter, media_filter);
		const auto parsed_filter = media_filter_from_string(media_filter);
		_starting_media_filter.assign(parsed_filter.groups().begin(), parsed_filter.groups().end());

		setting.read();
		store->read({}, s_search, saved_current_search);
	}
}

void app_frame::save_options(const bool search_only)
{
	auto& store = _settings;
	store->write({}, s_search, _state.search().text());
	store->write({}, s_group_order, static_cast<uint32_t>(group_order_older_builds_understand(_state.group_order())));
	store->write({}, s_sort_order, static_cast<uint32_t>(sort_order_older_builds_understand(_state.sort_order())));
	store->write({}, s_group_order_ex, static_cast<uint32_t>(_state.group_order()));
	store->write({}, s_sort_order_ex, static_cast<uint32_t>(_state.sort_order()));
	store->write({}, s_options_version, options_version);

	store->write({}, s_media_filter, media_filter_to_string(_state.filter()));

	if (_app_frame)
	{
		_app_frame->save_placement(store);
	}

	if (!search_only)
	{
		_state.recent_folders.write({}, s_recent_folders, store);
		_state.recent_searches.write({}, s_recent_searches, store);
		_state.recent_apps.write({}, s_recent_apps, store);
		_state.recent_tags.write({}, s_recent_tags, store);
		_state.recent_locations.write({}, s_recent_locations, store);
		setting.write();
		// An agent session takes no file from Explorer: the user's next launch must not land in its window.
		if (_instance_ready && !_mcp)
		{
			if (!setting.reuse_existing_window) _instance_receiver.reset();
			// Enabling another window must not forward that window's original startup file again.
			else if (!_instance_receiver) reuse_running_instance(false);
		}
	}
}

void app_frame::search_complete(const df::search_t& search, const bool path_changed)
{
	if (path_changed)
	{
		save_options(true);
		invalidate_view(view_invalid::address);

		std::vector<platform::watched_folder> folders;

		for (const auto& s : search.selectors())
		{
			if (platform::exists(s.folder()))
			{
				// A folder shown with its subfolders is watched with them, so a file moved out of one
				// leaves the listing as it does from the folder itself (#266).
				folders.push_back({s.folder(), s.is_recursive()});
			}
		}

		platform::monitor_folders(folders);
	}

	_view->items_changed(path_changed);
	_view_selector->items_changed(path_changed);

	auto& sidebar = _view_items->sidebar();
	sidebar.update_current_search();
	sidebar.invalidate();

	// No group_layout here. view_state::append_items has just rebuilt the groups, re-selected and
	// raised group_layout_complete in the same UI task, so asking for group_layout as well made the
	// next drain regroup, re-sort and relayout the entire listing a second time for every search.
	invalidate_view(view_invalid::item_scan | view_invalid::media_elements | view_invalid::tooltip |
	                view_invalid::command_state | view_invalid::app_layout | view_invalid::presence);

	if (path_changed)
	{
		invalidate_view(view_invalid::focus_item_visible);
	}
}

// Every bar's toolbars share one style, so measuring all of them gives the command rows a common height.
static int bars_toolbar_height(render::measure_context& mc,
                               const std::map<std::vector<bar_entry>, app_frame::frame_bar>& bars, const int cx)
{
	auto result = 0;

	for (const auto& [entries, parts] : bars)
	{
		for (const auto& part : parts)
		{
			if (part.toolbar) result = std::max(result, part.toolbar->measure_toolbar(mc, cx).cy);
		}
	}

	return result;
}

int app_frame::title_bar_height(render::measure_context& mc)
{
	return ui::title_bar_height(mc, std::max({_navigate1->measure_toolbar(mc, _extent.cx).cy,
	                                          _navigate2->measure_toolbar(mc, _extent.cx).cy,
	                                          _navigate3->measure_toolbar(mc, _extent.cx).cy,
	                                          bars_toolbar_height(mc, _bars, _extent.cx)}));
}

int app_frame::status_bar_height(render::measure_context& mc, const int width)
{
	const auto line_height = mc.text_line_height(render::font_face::dialog);
	const auto height = ui::status_bar_height(mc, bars_toolbar_height(mc, _bars, _extent.cx));
	_status_text_row_height = 0;
	if (!_view || _view != _view_faces.get()) return height;

	// Leave the commands where they fit; on a narrow bar the text gets the full width below them.
	const auto declared = _view->bars();
	const auto bar_width = [&](const std::vector<bar_entry>& entries)
	{
		auto used = 0;
		for (const auto& slot : measure_bar(mc, bar(entries), line_height + mc.padding2))
			if (slot.extent.cx > 0) used += slot.extent.cx + mc.padding1;
		return used;
	};
	const auto text_width = width - mc.padding2 - mc.padding1 - mc.handle_cxy - bar_width(declared.bottom) -
	                        bar_width(declared.bottom_leading);
	const auto text_height = line_height + mc.padding2;
	if (text_width >= core::round(180 * mc.scale_factor)) return std::max(height, text_height);
	_status_text_row_height = text_height;
	return height + text_height;
}

// The window holds three regions, each with a surface of its own: the title bar, the view - with its panel
// and strip - and the status bar. Full screen and a zoomed picture give the view the whole window; otherwise
// a line of the window's background is left round the edge, which is its border.
void app_frame::layout(render::measure_context& mc)
{
	if (platform::is_closing() || !_app_frame || !_view || !_navigate1 || !_search_edit || !_navigate2 || !_navigate3 ||
	    !_filter_edit || !_item_size || _extent.is_empty())
	{
		return;
	}

	update_button_state(true);

	// Zoom is the picture's only in the views that show it: a task opened while a photo was zoomed keeps
	// its bars, and with them its Save, Run and Cancel.
	const auto display = _state.display_state();
	const auto picture_zoomed = _state.is_items_or_media_view() && display && display->is_zoom_mode();
	_show_bars = !_state.is_full_screen && !picture_zoomed;

	const auto scale1 = core::round(1 * mc.scale_factor);
	const auto client = recti(_extent).inflate(_state.is_full_screen ? 0 : -scale1);
	const auto body_top = _show_bars ? client.top + title_bar_height(mc) : client.top;
	const auto body_bottom = _show_bars ? std::max(body_top, client.bottom - status_bar_height(mc, client.width()))
	                                    : client.bottom;

	_title_pane->bounds = recti(client.left, client.top, client.right, body_top);
	_body_pane->bounds = recti(client.left, body_top, client.right, body_bottom);
	_status_pane->bounds = recti(client.left, body_bottom, client.right, client.bottom);
	_title_pane->is_visible(_show_bars);
	_body_pane->is_visible(true);
	_status_pane->is_visible(_show_bars);

	// A running task's panel and strip take no input: what the run works on stays what they showed when it began.
	const auto task_running = _view->progress().active;
	if (auto* const panel = body().panel()) panel->enable(!task_running);
	_view_selector->enable(!task_running);
	body()._strip_wanted = selector_strip_for_view(_state.view_mode()) != selector_strip::none;

	// Placing a region lays it out only when its size changes, and what it shows may have changed anyway.
	title_bar().frame().layout();
	body().frame().layout();
	status_bar().frame().layout();

	if (_search_predictions_frame && _search_predictions_frame->frame().is_visible())
	{
		_search_predictions_frame->frame().window_bounds(calc_search_popup_bounds(), true);
	}
}

// The window's tree is its three panes.
void app_frame::visit_elements(core::function_ref<void(view_element&, pointi)> visit)
{
	visit(*_title_pane, {});
	visit(*_body_pane, {});
	visit(*_status_pane, {});
}

// The title bar, in its own coordinates: the logo and title at the left; the address box between the history
// and folder buttons, centred in the window, where the view navigates; or the view's own commands, placed
// before the title so a long title yields to Close; and the window's buttons at the right.
void app_frame::layout_title_bar(render::measure_context& mc, const sizei extent, std::vector<ui::control*>& shown)
{
	if (!_view || !_navigate1) return;

	const auto declared = _view->bars();
	const auto show_navigation = declared.navigation;
	const auto area = recti(extent);

	// Bound to an lvalue, not a temporary: each bar lives in _bars, but a reference returned from a call
	// that was handed a temporary reads as dangling to GCC.
	static const std::vector<bar_entry> no_entries;
	const auto& top_entries = declared.navigation ? no_entries : declared.top;
	const auto& top_bar = bar(top_entries);
	const auto cy_control = mc.text_line_height(render::font_face::dialog) + mc.padding2;
	const auto top_slots = measure_bar(mc, top_bar, cy_control);
	const auto center_y = [&area](const int height)
	{
		return area.top + (area.height() - height) / 2;
	};

	// The address box and the toolbars round it are placed by the rules ImageWalker and Potato share; short of room the
	// main menu keeps the destinations whose buttons no longer fit, and Back the history.
	ui::title_bar_parts parts;
	parts.leading = _navigate1.get();
	parts.leading_compact = bar({commands::browse_back}).front().toolbar.get();
	parts.trailing = _navigate2.get();
	parts.trailing_compact = bar({commands::menu_main}).front().toolbar.get();
	parts.caption = _navigate3.get();
	if (_app_frame) parts.native_insets = _app_frame->native_titlebar_insets();
	const auto placed = ui::arrange_title_bar(mc, area, parts);

	_app_logo->text(declared.navigation ? core::app_name() : _view->title());
	const auto bar_left = area.left + std::max(0, parts.native_insets.left) + mc.padding2;
	const auto bar_right = area.right - std::max(0, parts.native_insets.right) - mc.padding2;
	const auto top_arrangement = arrange_bar(recti(bar_left, area.top, bar_right, area.bottom), top_slots, mc.padding1);
	const auto title_limit = declared.navigation ? placed.title.right : top_arrangement.remainder.right;
	const auto title_extent = _app_logo->measure(mc, std::max(0, title_limit - bar_left));
	const auto title_top = center_y(title_extent.cy);
	_title_bounds = recti(bar_left, title_top, bar_left + title_extent.cx, title_top + title_extent.cy);
	_app_logo->bounds = _title_bounds;

	const auto place = [&mc, &shown](ui::control* const c, const recti bounds, const bool visible)
	{
		if (!c || !visible) return;
		c->is_visible(true);
		c->layout(mc, bounds);
		shown.emplace_back(c);
	};

	place(placed.leading.get(), placed.leading_bounds, show_navigation);
	place(_search_edit.get(), placed.address, show_navigation && !placed.address.is_empty());
	place(placed.trailing.get(), placed.trailing_bounds, show_navigation);

	for (auto i = 0u; i < top_bar.size(); ++i)
	{
		if (top_bar[i].toolbar)
			place(top_bar[i].toolbar.get(), top_arrangement.slots[i], !top_arrangement.slots[i].is_empty());
	}

	// A task view's own bar carries its window buttons, beside its Close.
	place(_navigate3.get(), placed.caption, show_navigation && !placed.caption.is_empty());

	// Focus left in a box the bar no longer shows would route every key somewhere the user cannot see,
	// so the keyboard goes back to the view.
	if (_search_has_focus && std::ranges::find(shown, _search_edit.get()) == shown.end())
	{
		queue_ui([this] { focus_view(); });
	}
}

// The status bar, in its own coordinates: the view's own controls at the trailing end, kept clear of the
// corner the window is resized by, then whatever the view starts the bar with at the leading end; the
// view's status takes the room between them. The trailing controls are placed first, so a short bar gives up
// the leading ones before them, and a run of the view's own commands short of room gives way from its leading
// end into a More menu, so the command that ends it - a task's Run, Save or Render - stays.
void app_frame::layout_status_bar(render::measure_context& mc, const sizei extent, std::vector<ui::control*>& shown)
{
	if (!_view || !_filter_edit) return;

	const auto declared = _view->bars();
	const auto view_processing = _view->progress().active;
	static const std::vector<bar_entry> no_entries;
	const auto& bottom_bar = bar(view_processing ? running_task_bar() : declared.bottom);
	const auto& leading_bar = bar(view_processing ? no_entries : declared.bottom_leading);
	const auto cy_control = mc.text_line_height(render::font_face::dialog) + mc.padding2;
	auto bottom_slots = measure_bar(mc, bottom_bar, cy_control);
	const auto leading_slots = measure_bar(mc, leading_bar, cy_control);

	for (auto i = 0u; i < bottom_bar.size(); ++i)
	{
		const auto& part = bottom_bar[i];
		if (part.toolbar && part.run.size() > 1)
			bottom_slots[i].min_width = trimmed_run(part.run, 1)->measure_toolbar(mc, extent.cx).cx;
	}

	const recti inner(mc.padding2, 0, extent.cx - mc.padding1 - mc.handle_cxy,
	                  std::max(0, extent.cy - _status_text_row_height));
	auto commands_area = inner;
	if (_view == _view_faces.get() && !bottom_slots.empty())
	{
		// In Faces, make room for the filter and slider before putting the rest of the commands into More.
		auto controls_width = 0;
		for (const auto& slot : leading_slots) controls_width += slot.extent.cx + mc.padding1;
		commands_area.left += std::clamp(inner.width() - bottom_slots.back().min_width, 0, controls_width);
	}
	const auto bottom_arrangement = arrange_bar(commands_area, bottom_slots, mc.padding1);
	auto leading_area = bottom_arrangement.remainder;
	leading_area.left = inner.left;
	const auto leading_arrangement = arrange_bar(leading_area, leading_slots, mc.padding1, bar_alignment::leading);
	_status_text_bounds = _status_text_row_height > 0 ? recti(inner.left, inner.bottom, inner.right, extent.cy)
	                                                  : leading_arrangement.remainder;
	_totals_bounds = {};
	_bar_overflow.clear();

	// A run given less than its width shows the most of its last commands that fit after the More button, which
	// lists the rest.
	const auto fitted_run = [this, &mc, &extent](const frame_bar_part& part, recti& bounds) -> ui::toolbar*
	{
		if (!part.toolbar || part.run.size() < 2) return part.toolbar.get();
		if (bounds.width() >= part.toolbar->measure_toolbar(mc, extent.cx).cx) return part.toolbar.get();

		for (auto keep = part.run.size() - 1; keep > 0; --keep)
		{
			const auto& trimmed = trimmed_run(part.run, keep);
			const auto width = trimmed->measure_toolbar(mc, extent.cx).cx;
			if (keep > 1 && width > bounds.width()) continue;

			for (auto i = 0u; i < part.run.size() - keep; ++i)
			{
				if (auto command = find_command(part.run[i]); command && command->visible)
					_bar_overflow.emplace_back(std::move(command));
			}

			bounds.left = std::max(bounds.left, bounds.right - width);
			return trimmed.get();
		}

		return part.toolbar.get();
	};

	const auto place =
		[this, &mc, &shown, &extent, &fitted_run](const frame_bar& b, const bar_arrangement& a, const bool trims)
	{
		for (auto i = 0u; i < b.size(); ++i)
		{
			auto bounds = a.slots[i];
			if (bounds.is_empty()) continue;

			ui::control* c = nullptr;
			if (b[i].toolbar)
			{
				c = trims ? fitted_run(b[i], bounds) : b[i].toolbar.get();
				if (!trims && b[i].toolbar->measure_toolbar(mc, extent.cx).cx > bounds.width())
				{
					// A clipped leading toolbar used to leave half an icon against the filter box.
					std::vector<bar_entry> entries(b[i].run.begin(), b[i].run.end());
					for (size_t keep = entries.size(); keep-- > 0;)
					{
						entries.resize(keep);
						entries.emplace_back(commands::menu_bar_more);
						auto* const compact = bar(entries).front().toolbar.get();
						const auto width = compact->measure_toolbar(mc, extent.cx).cx;
						if (width > bounds.width() && keep != 0) continue;
						for (size_t k = keep; k < b[i].run.size(); ++k)
							if (auto cmd = find_command(b[i].run[k]); cmd && cmd->visible) _bar_overflow.push_back(cmd);
						if (width > bounds.width()) c = nullptr;
						else
						{
							c = compact;
							bounds.right = bounds.left + width;
						}
						break;
					}
				}
			}
			else if (b[i].control == bar_control::item_filter) c = _filter_edit.get();
			else if (b[i].control == bar_control::item_size) c = _item_size.get();
			else if (b[i].control == bar_control::face_filter) c = _face_filter_edit.get();
			else if (b[i].control == bar_control::face_size) c = _face_size.get();
			else _totals_bounds = bounds;

			if (c)
			{
				c->is_visible(true);
				c->layout(mc, bounds);
				shown.emplace_back(c);
			}
		}
	};

	place(leading_bar, leading_arrangement, false);
	place(bottom_bar, bottom_arrangement, true);

	_receipt_prefix_bounds = {};
	_receipt_link = 0;
	_receipt_suffix_bounds = {};
	if (_view == _view_faces.get() && !_status_text_bounds.is_empty())
	{
		const auto dest = _view_faces->can_undo_placement() ? _view_faces->placement_destination() : std::string{};
		const auto status = _view_faces->status();
		const auto line = status.substr(0, status.find('\n'));
		const auto at = dest.empty() ? line.npos : line.rfind(dest);
		const auto undo = _view_faces->can_undo_placement() ? commands::face_undo_placement : commands::none;
		if (at != line.npos || undo != commands::none)
		{
			auto row = _status_text_bounds;
			const auto height = std::min(row.height(), cy_control);
			row.top += (row.height() - height) / 2;
			row.bottom = row.top + height;
			_receipt_prefix = line.substr(0, at);
			_receipt_suffix = at == line.npos ? "" : std::string(line.substr(at + dest.size()));
			constexpr auto font = render::font_face::dialog;
			constexpr auto style = render::text_style::single_line;
			auto* const link = at != line.npos ? bar({commands::face_follow_placement}).front().toolbar.get() : nullptr;
			_receipt_link = link ? link->id() : 0;
			auto* const revert = undo != commands::none ? bar({undo}).front().toolbar.get() : nullptr;
			const int undo_width = revert ? std::min(row.width(), revert->measure_toolbar(mc, extent.cx).cx) : 0;
			const int link_width = link ? std::min((row.width() - undo_width) * 2 / 3,
			                                       link->measure_toolbar(mc, extent.cx).cx)
			                            : 0;
			const int prefix_width = std::min(row.width() - undo_width - link_width,
			                                  mc.measure_text(_receipt_prefix, font, style, extent.cx).cx +
			                                      mc.padding1);
			_receipt_prefix_bounds = {row.left, row.top, row.left + prefix_width, row.bottom};
			row.left += prefix_width;
			const auto add_action = [&](ui::toolbar* const button, const int w)
			{
				if (!button || w <= 0) return;
				button->is_visible(true);
				button->layout(mc, {row.left, row.top, row.left + w, row.bottom});
				shown.push_back(button);
				row.left += w;
			};
			add_action(link, link_width);
			add_action(revert, undo_width);
			_receipt_suffix_bounds = row;
		}
	}

	if (auto* const edit = focused_filter_edit(); edit && std::ranges::find(shown, edit) == shown.end())
	{
		queue_ui([this] { focus_view(); });
	}
}

void app_frame::paint_title_bar(render::draw_context& dc)
{
	if (_show_bars && !_title_bounds.is_empty())
	{
		_app_logo->render(dc, {});
	}
}

void parse_more_folders(df::index_roots& result, const std::string_view more_folders, const platform::drives& drives)
{
	core::hash_set<std::string, core::ihash, core::ieq> drive_label_includes;

	for (auto line : split_collection_folders(more_folders))
	{
		if (!core::is_empty(line))
		{
			if (core::is_exclude(line))
			{
				while (!line.empty() && (core::is_white_space(line.front()) || line.front() == '-'))
				{
					line = line.substr(1);
				}

				const auto exclude = core::trim(line);

				if (core::is_path(exclude))
				{
					// A syntactic full path is always recorded as an exclude, even
					// when it is not currently present (offline/removable drive or
					// a not-yet-created folder). Requiring existence here silently
					// dropped such excludes, making full-path exclusion unreliable.
					result.excludes.emplace(core::folder_path(exclude));
				}
				else
				{
					result.exclude_wildcards.emplace(core::cache(line));
				}
			}
			else
			{
				const auto path = core::folder_path(line);

				if (platform::exists(path))
				{
					result.folders.emplace(path);
				}
				else
				{
					// Could be a device/volume label or a server name - resolved below.
					drive_label_includes.emplace(line);
				}
			}
		}
	}

	// Resolve device/volume labels to the matching drive(s) by volume name.
	core::hash_set<std::string, core::ihash, core::ieq> resolved_labels;

	for (const auto& d : drives)
	{
		if (drive_label_includes.contains(d.vol_name))
		{
			result.folders.emplace(core::folder_path(d.name));
			resolved_labels.emplace(d.vol_name);
		}
	}

	// Remaining bare names that look like a server are added directly. This allows
	// network shares or removable devices whose mapped drive letter can change.
	for (const auto& label : drive_label_includes)
	{
		if (!resolved_labels.contains(label) && core::is_server(label))
		{
			result.folders.emplace(core::folder_path(label));
		}
	}

	for (const auto& exclude : result.excludes)
	{
		result.folders.erase(exclude);
	}
}

void parse_more_folders(df::index_roots& result, const std::string_view more_folders)
{
	parse_more_folders(result, more_folders, platform::scan_drives());
}

static bool pop_invalid_flag(std::atomic<view_invalid>& invalids, const view_invalid flag)
{
	auto expected = invalids.load();
	auto updated = static_cast<view_invalid>(static_cast<uint32_t>(expected) & ~static_cast<uint32_t>(flag));

	while (!invalids.compare_exchange_weak(expected, updated))
	{
		updated = static_cast<view_invalid>(static_cast<uint32_t>(expected) & ~static_cast<uint32_t>(flag));
	}

	return (static_cast<uint32_t>(expected) & static_cast<uint32_t>(flag)) != 0;
}

void app_frame::complete_pending_events()
{
	// Reentrancy guard: a UI-thread wait (ui_wait_for_signal) pumps messages and re-runs the idle
	// action, so this drain can be re-entered while an outer drain is still on the stack. Shallow
	// nesting is legitimate and preserved (e.g. a modal wait started from a queued task still wants
	// its live updates applied), but each level runs queued callbacks that may wait again, so cap the
	// depth to stop unbounded stack growth. Beyond the cap the queued work is left for the next idle
	// pass (queued work re-signals the idle event), which drains it once the stack unwinds.
	constexpr int max_reentrancy_depth = 8;
	core::scope_locked_inc depth(_completing_pending_events);

	if (_completing_pending_events > max_reentrancy_depth)
	{
		_pending_events_deferred = true;
		return;
	}

	try
	{
		if (!platform::is_closing() && _app_frame)
		{
			// Only the outermost pass is timed; a nested drain runs inside its parent's measurement.
			std::optional<core::perf_timer> ui_busy;
			if (_completing_pending_events == 1) ui_busy.emplace(render::ui_perf.idle_us, &render::ui_perf.idle_max_us);

			const auto tasks = _ui_queue.take_all();
			core::bump(render::ui_perf.idle_drains);
			core::bump(render::ui_perf.idle_tasks, tasks.size());
			core::record_peak(render::ui_perf.idle_batch_peak, static_cast<uint32_t>(tasks.size()));

			for (const auto& t : tasks)
			{
				try
				{
					const auto wait_us = static_cast<uint64_t>(std::max<int64_t>(0, core::now_us() - t.queued_us));
					core::bump(render::ui_perf.idle_wait_us, wait_us);
					core::record_peak(render::ui_perf.idle_wait_max_us,
					                  static_cast<uint32_t>(std::min<uint64_t>(wait_us, UINT32_MAX)));
					t.run();
				}
				catch (const std::exception& e)
				{
					// Per task, as a worker does: the batch has already been taken, so letting one
					// failure reach the outer handler would silently discard every task queued behind it.
					core::log(__FUNCTION__, e.what());
				}
			}

			// A task may have closed the window - a Debug build's screenshot scene or recording closes it from
			// one - and on_window_destroy has then let go of the views the invalidations below reach.
			if (platform::is_closing()) return;

			if (pop_invalid_flag(_invalids, view_invalid::font_size))
			{
				update_font_size();

				// The font faces keep their identity but their pixel size changed. Cached text
				// layouts (e.g. sidebar element labels) are only rebuilt on a text/face change or
				// a DPI change, so reuse the DPI-change reset here to drop the stale layouts. The
				// sidebar/view relayout queued by the same options invalidation then rebuilds them
				// at the new size.
				_view_items->sidebar().dpi_changed();
				const view_element_event font_changed_event{view_element_event_type::dpi_changed, nullptr};
				element_broadcast(font_changed_event);
			}

			if (pop_invalid_flag(_invalids, view_invalid::status))
			{
				// The status is painted in the frame's status bar, and an open-ended run with no rows yet
				// also says it across the empty list.
				if (_show_bars)
				{
					if (_view == _view_faces.get()) status_bar().frame().layout();
					status_bar().frame().invalidate();
				}
				body().frame().invalidate();

				// The task view on screen reports under one key, so switching to a view that is not
				// running ends what the previous one showed.
				const auto progress = _view->progress();
				if (progress.active) work_progress(&_view, progress.position, progress.total);
				else work_finished(&_view);
			}

			if (pop_invalid_flag(_invalids, view_invalid::animations))
			{
				frame_tick();
			}

			if (pop_invalid_flag(_invalids, view_invalid::options_save))
			{
				update_command_text();
				// That resets labels the command state derives - Run's names the task - so the state is
				// derived again later in this pass, before anything paints.
				invalidate_view(view_invalid::command_state);
				save_options();

				body().frame().options_changed();
				strip().frame().options_changed();
				_view_edit->options_changed();
				_view_movie->options_changed();
				_navigate1->options_changed();
				_search_edit->options_changed();
				_navigate2->options_changed();
				_navigate3->options_changed();
				_filter_edit->options_changed();
				_item_size->options_changed();
				_face_filter_edit->options_changed();
				_face_size->options_changed();

				for (const auto& [entries, parts] : _bars)
				{
					for (const auto& part : parts)
					{
						if (part.toolbar) part.toolbar->options_changed();
					}
				}

				_state.update_search_is_favorite_or_collection_root();

				if (_search_predictions_frame)
				{
					_search_predictions_frame->frame().options_changed();
				}
			}

			// A collection's listing of copies is the index's answer, so a file that has lost its last copy leaves it
			// rather than staying listed as a copy someone might delete (#265). Only the collection's: an item from a
			// folder outside it is listed with no count and handed one by presence, so re-listing it would undo
			// the count presence gave it and ask again, without end.
			if (pop_invalid_flag(_invalids, view_invalid::duplicate_counts) && _state.search().is_duplicates() &&
			    !_state.search().has_selector())
			{
				invalidate_view(view_invalid::refresh_items);
			}

			if (pop_invalid_flag(_invalids, view_invalid::refresh_items))
			{
				if (df::file_handles_detached == 0 && !ui::is_command_active())
				{
					_view->refresh_from_source();
				}
				else
				{
					// re-invalidate for later
					invalidate_view(view_invalid::refresh_items);
				}
			}

			if (pop_invalid_flag(_invalids, view_invalid::selector_filter))
			{
				// Layout clamps the scroll against the new content width, so nothing is needed here
				// beyond rebuilding the strip.
				_view_selector->refresh();
			}

			if (pop_invalid_flag(_invalids, view_invalid::selection_list))
			{
				const auto selection_changed = _state.update_selection();

				// The strip marks the selection on its scroll bar, an item scrolled out of its sight included, so it
				// is drawn again whichever view changed the selection.
				if (selection_changed) strip().frame().invalidate();

				// Tags reviewing a tag across the collection, or an undo, has a target of its own.
				if (selection_changed && _state.view_mode() == view_type::tags && _view == _view_tags.get())
				{
					_view_tags->refresh();
					view_changed(view_type::tags);
				}
				else if (selection_changed && _state.view_mode() == view_type::batch &&
				         _view_batch->mode() == batch_tool_mode::metadata)
				{
					_view_batch->refresh();
					view_changed(view_type::batch);
				}
			}

			if (pop_invalid_flag(_invalids, view_invalid::image_compare))
			{
				_state.update_pixel_difference();
			}

			if (pop_invalid_flag(_invalids, view_invalid::screen_saver))
			{
				const auto display = _state.display_state();
				const auto is_playing = display && (display->is_playing() || display->is_running_c64());
				platform::enable_screen_saver(!_state.is_full_screen && !is_playing);
			}

			if (pop_invalid_flag(_invalids, view_invalid::sidebar))
			{
				auto& sidebar = _view_items->sidebar();
				sidebar.populate();
				sidebar.layout();
				_view_explore->collection_changed();
				auto search = _state.search();
				// Finding an area can take items away from what is listed - one searched without - and so waits for
				// a view that gives way without asking, rather than asking each time the sidebar is drawn again.
				if (_state.item_index.thumbnailing_items.load() == 0 && _state.resolve_area_search(search) &&
				    (view_gives_way() || view_state::finding_areas_only_adds(_state.search())))
				{
					_state.history.replace_current_search(_state.search(), search);
					_state.open(&body(), search, {});
				}
			}

			if (pop_invalid_flag(_invalids, view_invalid::sidebar_file_types_and_dates))
			{
				auto& sidebar = _view_items->sidebar();
				sidebar.populate_file_types_and_dates();
				sidebar.layout();
				_view_explore->collection_changed();
			}

			if (pop_invalid_flag(_invalids, view_invalid::sidebar_drives))
			{
				_view_items->sidebar().populate_drives();
			}

			if (pop_invalid_flag(_invalids, view_invalid::sidebar_counts))
			{
				_view_items->sidebar().queue_update_predictions();
			}

			if (pop_invalid_flag(_invalids, view_invalid::index_summary))
			{
				_state.invalidate_day_counts();
				_state.item_index.queue_update_predictions();
				_state.item_index.queue_update_summary();
				// Pictures the index has found or seen change since are read for faces.
				_state.item_index.faces().start_scan();

				// The names the collection holds may be new: the Faces view and the suggestions made against them
				// are made again while it is shown, and as it is shown otherwise.
				_state.item_index.faces().names_may_have_changed();
				if (_state.view_mode() == view_type::faces)
				{
					_state.item_index.faces().queue_overview();
					_view_faces->model_changed();
				}
			}

			if (pop_invalid_flag(_invalids, view_invalid::faces))
			{
				_view_faces->faces_changed();
				_view_items->sidebar().faces_changed();

				// docs/design.md#system-states-and-consistency: what person:, face: and @face list, and the sidebar's
				// counts of people, follow each grouping face search publishes - once a minute while it scans, and
				// after each change the user makes - rather than each picture it reads.
				const auto overview = _state.item_index.faces().current_overview();
				if (_faces_listed.owner_before(overview) || overview.owner_before(_faces_listed))
				{
					_faces_listed = overview;
					if (_state.is_items_or_media_view() && _state.search().reads_faces())
						invalidate_view(view_invalid::refresh_items);
					invalidate_view(view_invalid::sidebar_counts);
					// A person's years count what their searches list.
					_view_explore->faces_changed();
				}
			}

			if (pop_invalid_flag(_invalids, view_invalid::media_elements))
			{
				_view->update_media_elements();
				if (_other_screen) _other_screen->view().update_media_elements();
				invalidate_view(view_invalid::view_layout | view_invalid::view_redraw | view_invalid::controller);
			}

			if (pop_invalid_flag(_invalids, view_invalid::command_state))
			{
				update_button_state(false);
			}

			if (pop_invalid_flag(_invalids, view_invalid::item_scan))
			{
				_item_index.queue_scan_listed_items(_state.display_items());
			}

			if (pop_invalid_flag(_invalids, view_invalid::presence))
			{
				// Nothing to match against until the cache has merged and the folders are indexed: the
				// pass would resolve every item to unknown and then decline to conclude anything, having
				// contended for the index locks with the thread still building it. Each index phase that
				// completes raises this flag again.
				if (_item_index.is_init_complete())
				{
					_item_index.queue_update_presence(_state.display_items());
				}
			}

			const auto update_groups = pop_invalid_flag(_invalids, view_invalid::group_layout);
			const auto groups_updated = pop_invalid_flag(_invalids, view_invalid::group_layout_complete);
			if (update_groups || groups_updated)
			{
				if (update_groups)
				{
					_state.update_item_groups();
					_state.update_selection();

					// docs/locations.md#visits: the timeline is derived from the result set, so it is
					// re-derived exactly when the result set changes and never during paint.
					_state.refresh_visits();
				}
				_view->items_changed(false);
				_view_selector->items_changed(false);
				invalidate_view(view_invalid::view_layout | view_invalid::controller);
			}

			if (pop_invalid_flag(_invalids, view_invalid::address))
			{
				_state.update_search_is_favorite_or_collection_root();
				if (_search_edit && !_search_edit->has_focus())
				{
					_search_edit->text(_state.search().text());
				}
				invalidate_view(view_invalid::command_state);
			}

			if (pop_invalid_flag(_invalids, view_invalid::app_layout))
			{
				_app_frame->layout();
				update_other_screen();
			}

			if (pop_invalid_flag(_invalids, view_invalid::view_layout))
			{
				body().layout();
				strip().layout();

				// Rebuilt content needs layout even when the containing window and its pane did not resize.
				if (_other_screen) _other_screen->pane().frame().layout();

				// Every change of thumbnail size relays the view out, whichever control made it.
				update_item_size_slider();
			}

			{
				// A rebuild is a superset of an update, so pop both and run only the stronger one.
				const auto rebuild = pop_invalid_flag(_invalids, view_invalid::index_rebuild);
				const auto update = pop_invalid_flag(_invalids, view_invalid::index);

				if (rebuild) rebuild_index();
				else if (update) update_index();
			}

			if (pop_invalid_flag(_invalids, view_invalid::focus_item_visible))
			{
				if (_state.focus_item())
				{
					make_visible(_state.focus_item());
				}
			}

			if (pop_invalid_flag(_invalids, view_invalid::view_redraw))
			{
				const auto whole_redraw = _view_redraw_whole.exchange(false, std::memory_order_acquire);
				const auto scrubber_redraw = pop_invalid_flag(_invalids, view_invalid::scrubber);
				const auto d = _state.display_state();
				const auto dirty = !whole_redraw && scrubber_redraw && !setting.show_debug_info && d && !d->is_multi()
				                       ? d->_scrubber_bounds
				                       : recti{};
				body().frame().invalidate(dirty);
				if (_other_screen) _other_screen->pane().frame().invalidate();
			}

			if (pop_invalid_flag(_invalids, view_invalid::controller))
			{
				// needs to be last to allow layout
				body().invalidate_controller();

				// The strip scrolls and rebuilds independently, so its controller goes stale on the same
				// events; without this a click after a scroll still targets the item that was under the
				// pointer before it.
				strip().invalidate_controller();
			}

			if (pop_invalid_flag(_invalids, view_invalid::tooltip))
			{
				update_tooltip();
			}
		}
	}
	catch (std::exception& e)
	{
		core::log(__FUNCTION__, e.what());
	}

	if (_completing_pending_events == 1 && _pending_events_deferred.exchange(false))
	{
		platform::queue_idle();
	}
}

void app_frame::idle()
{
	update_overlay();
	complete_pending_events();
	if (_app_frame && _app_frame->is_visible() && !platform::is_closing())
	{
		const auto position = _app_frame->client_to_screen(_app_frame->cursor_location());
		update_tooltip_visibility(core::now_ms(), position, _app_frame->scale_factor());
	}
	else
	{
		_tooltip_dwell.reset();
		if (_bubble && _bubble->is_visible()) _bubble->hide();
	}
	mark_startup_settled();
}

// Idle with the window up means the message loop drained a full cycle including the first paint,
// which is the earliest point at which this launch can be said to have reached the user.
void app_frame::mark_startup_settled()
{
	if (_startup_settled || !_app_frame || !_app_frame->is_visible()) return;

	_startup_settled = true;

	// Cleared by any launch that reached the user, not only by the one that recorded an attempt: a
	// count left raised by a concurrent launch would eventually reset a working install's settings,
	// which is the failure this backstop must not cause. The scope is released either way.
	_settings->write({}, s_unsettled_starts, static_cast<uint32_t>(0));

	if (_owns_startup_scope)
	{
		platform::release_startup_scope();
		_owns_startup_scope = false;
	}

	if (_safe_start) report_safe_start();
}

void app_frame::report_safe_start()
{
	// On the next turn, so the idle pass that detected it finishes first.
	queue_ui([this]
	{ make_dlg(window())->show_message(icon_index::error, tt.safe_start_title, tt.safe_start_message); });
}

bool control_takes_key(const ui::control& c, const platform::key key, const platform::key_state keys)
{
	if (c.traits.typing || keys.has_command_modifier() || keys.alt) return false;
	if (key == platform::key::enter) return c.traits.push_button || c.traits.kind == ui::control_kind::toolbar;
	return key == platform::key::space || key == platform::key::left || key == platform::key::right ||
	       key == platform::key::up || key == platform::key::down || key == platform::key::home ||
	       key == platform::key::end || key == platform::key::page_up || key == platform::key::page_down;
}

commands app_frame::close_shortcut_target() const
{
	if (!_state.is_items_or_media_view()) return commands::view_close;
	if (_state.is_full_screen) return commands::view_fullscreen;
	const auto display = _state.display_state();
	if (display && (display->is_zoom_mode() || display->is_playing_slideshow())) return commands::none;
	return commands::exit;
}

bool app_frame::handle_search_key_down(const platform::key key, const platform::key_state keys)
{
	if (key == platform::key::enter)
	{
		search_enter();
		return true;
	}
	if (key == platform::key::escape)
	{
		cancel_search_edit();
		return true;
	}
	if (key == platform::key::up || key == platform::key::down)
	{
		if (_search_predictions_frame)
			_search_predictions_frame->step_selection(key == platform::key::up ? -1 : 1);
		return true;
	}
	// Tab takes a completion the arrows have previewed into the draft; with none previewed it moves on, as
	// from any field, rather than putting whichever completion the list starts on into the box.
	if (key == platform::key::tab && !keys.primary() && !keys.shift && _search_session.is_previewing() &&
	    search_accept_selected())
		return true;
	return false;
}

bool app_frame::handle_zoom_pan_key_down(const platform::key key, const platform::key_state keys)
{
	const auto display = _state.display_state();
	if (!_view_has_focus || !display || !display->is_zoom_mode() || keys.has_command_modifier() || keys.shift)
		return false;

	constexpr double arrow_step = 48.0;
	switch (key)
	{
	case platform::key::left: display->pan_zoom_by({-arrow_step, 0.0}); return true;
	case platform::key::right: display->pan_zoom_by({arrow_step, 0.0}); return true;
	case platform::key::up: display->pan_zoom_by({0.0, -arrow_step}); return true;
	case platform::key::down: display->pan_zoom_by({0.0, arrow_step}); return true;
	case platform::key::page_up: _state.select_next_media(&body(), false); return true;
	case platform::key::page_down: _state.select_next_media(&body(), true); return true;
	case platform::key::home: display->pan_zoom_to_horizontal_edge(false); return true;
	case platform::key::end: display->pan_zoom_to_horizontal_edge(true); return true;
	default: return false;
	}
}

bool app_frame::handle_items_navigation_key_down(const platform::key key, const platform::key_state keys)
{
	if (key == platform::key::space && body().key_down_controller(key, keys)) return true;
	if (handle_zoom_pan_key_down(key, keys)) return true;

	switch (key)
	{
	case platform::key::browser_back: _state.browse_back(&body()); return true;
	case platform::key::browser_forward: _state.browse_forward(&body()); return true;
	case platform::key::browser_refresh: reload(); return true;
	case platform::key::browser_home: invoke(commands::view_fullscreen); return true;
	case platform::key::browser_stop:
	case platform::key::media_stop:
		if (const auto current_display = _state.display_state(); current_display && current_display->is_playing_media())
			_state.pause();
		return true;
	case platform::key::media_play_pause: _state.play(&body()); return true;
	case platform::key::media_prev_track: _state.select_next(&body(), false, keys.primary(), keys.shift); return true;
	case platform::key::media_next_track: _state.select_next(&body(), true, keys.primary(), keys.shift); return true;
	case platform::key::enter:
		if (!keys.primary() && !keys.shift && _state.enter(&body())) return true;
		break;
	default: break;
	}

	if (!_view_has_focus || keys.alt) return false;

	// In Items the keys move through the items as through any list: alone they select what they
	// reach, Shift extends from the anchor and Ctrl with Shift adds the run, Ctrl alone moves the
	// focus, and Ctrl+Space puts the focused item in the selection or takes it out. The media view,
	// which shows no list, steps through the items with Ctrl putting each one reached in or out.
	const auto in_items = _state.view_mode() == view_type::items;
	const auto focus_only = in_items && keys.primary() && !keys.shift;

	if (key == platform::key::left)
	{
		if (focus_only) _state.focus_next(false);
		else _state.select_next(&body(), false, keys.primary(), keys.shift);
		return true;
	}
	if (key == platform::key::right)
	{
		if (focus_only) _state.focus_next(true);
		else _state.select_next(&body(), true, keys.primary(), keys.shift);
		return true;
	}
	if (key == platform::key::home)
	{
		if (focus_only) _state.focus_end(false);
		else _state.select_end(&body(), false, keys.primary(), keys.shift);
		return true;
	}
	if (key == platform::key::end)
	{
		if (focus_only) _state.focus_end(true);
		else _state.select_end(&body(), true, keys.primary(), keys.shift);
		return true;
	}

	if (!in_items) return false;
	if (key == platform::key::space && keys.primary() && !keys.shift)
	{
		_state.toggle_focus(&body());
		return true;
	}
	if (key == platform::key::up)
	{
		_state.stop_slideshow();
		_view_items->line_up(keys.primary(), keys.shift);
		_state.make_visible(_state.focus_item());
		return true;
	}
	if (key == platform::key::down)
	{
		_state.stop_slideshow();
		_view_items->line_down(keys.primary(), keys.shift);
		_state.make_visible(_state.focus_item());
		return true;
	}
	return false;
}

bool app_frame::handle_zoom_scale_key_down(const platform::key key, const platform::key_state keys)
{
	const auto normalized_key = platform::normalize_numpad(key);
	const auto display = _state.display_state();
	// As for the bars: a task view opened over a zoomed photo keeps its own shortcuts.
	const auto zoom_mode = _state.is_items_or_media_view() && display && display->is_zoom_mode();

	if (zoom_mode && !keys.has_command_modifier())
	{
		if (!keys.shift && normalized_key == platform::key::d0)
		{
			display->toggle_zoom_fit();
			return true;
		}
		if (normalized_key == platform::key::equal)
		{
			display->adjust_zoom_scale(1);
			return true;
		}
		if (!keys.shift && normalized_key == platform::key::minus)
		{
			display->adjust_zoom_scale(-1);
			return true;
		}
	}

	// A zoomed picture keeps the keys but for those of its own commands and the grades.
	const auto may_run = [this, zoom_mode](const ui::command& c)
	{
		if (!zoom_mode) return true;
		const auto id = command_from_name(c.id);
		return id && runs_in_zoom_mode(*id);
	};

	if (_command_set.key(key, keys, may_run)) return true;
	return zoom_mode;
}

bool app_frame::key_down(const platform::key key, const platform::key_state keys)
{
	// Ctrl is itself a key press, so this is where the modifier that arms drawing a region first
	// becomes known - and the pointer may not move again before the user acts on it.
	body().sync_modifier_cursor();

	if (ui::is_command_active()) return false;

	// The filter box is an edit, so it reaches here first only for the keys an edit hands up; the
	// rest it handles itself.
	if (_focused_filter != filter_box::none && filter_key_down(key, keys)) return true;
	if (_search_has_focus && handle_search_key_down(key, keys)) return true;

	// Apps and Shift+F10 open the menu a right-click on what has the keyboard opens.
	if ((key == platform::key::menu || (key == platform::key::f10 && keys.shift)) && !keys.has_command_modifier())
	{
		open_keyboard_menu();
		return true;
	}

	if (const auto control = keyboard_control())
	{
		if (control_takes_key(*control, key, keys)) return false;

		// Escape takes the keyboard back to the view from the title and status bars. In a task's panel it keeps
		// its meaning for the task.
		if (key == platform::key::escape && !keys.alt && !_view_controls_have_focus)
		{
			focus_view();
			return true;
		}
	}

	// The drawn part the keyboard is on, or the strip, has its keys before the view does.
	if (body().frame().has_focus() && body().keyboard_part_key_down(key, keys)) return true;

	if (strip().frame().has_focus())
	{
		if (key == platform::key::escape && !keys.alt)
		{
			focus_view();
			return true;
		}
		if (_view_selector->key_down(key, keys)) return true;
	}

	// Enter submits the task view the user is in, so a task can be completed without leaving the
	// keyboard. Routed through the run command so a run the toolbar refuses stays refused, and
	// so a single-line entry field does not just beep.
	if (key == platform::key::enter && !keys.has_command_modifier() && !keys.shift)
	{
		const auto run_command = task_view_run_command();
		if (run_command != commands::none)
		{
			const auto found = _commands.find(run_command);
			if (found != _commands.end() && found->second->enable) invoke(run_command);
			return true;
		}
	}

	// Text being edited in the view has every key, but for a Tab it does not use, which moves on as it does from
	// any field.
	const auto close_shortcut = key == close_view_shortcut().key && keys.primary() && !keys.shift && !keys.alt;
	if (!close_shortcut && _view_has_focus && _view->focus_mode() == ui::focus_mode::text_edit)
	{
		const auto taken = _view->key_down(key, keys);
		if (taken || key != platform::key::tab) return taken;
	}

	// A running Commodore 64 has the keyboard while the view does: the arrows and Space are its joystick,
	// and Escape leaves it before Escape's other meanings are reached.
	if (_view_has_focus && _state.c64_key_down(key, keys)) return true;

	if (close_shortcut && _state.is_items_or_media_view())
	{
		const auto target = close_shortcut_target();
		if (target == commands::none) _state.escape(&body());
		else if (target == commands::exit && _mcp)
			core::log("key_down", _mcp->command_refusal(agent_command_of(*this, target)));
		else invoke(target);
		return true;
	}

	// Tab moves the keyboard on round the window, through every frame of it, and Shift+Tab back.
	if (key == platform::key::tab && !keys.has_command_modifier())
	{
		move_keyboard(!keys.shift);
		return true;
	}

	if (key == platform::key::escape)
	{
		if (strip().escape_controller()) return true;
		if (body().escape_controller()) return true;
		if (_view->escape()) return true;

		const auto view_mode = _state.view_mode();
		if (view_mode != view_type::items && view_mode != view_type::media)
		{
			_view->exit();
			return true;
		}
		if (_state.escape(&body())) return true;
	}

	if (_view_has_focus && _view->key_down(key, keys)) return true;
	// Clicking a button or checkbox on a task view's panel leaves focus on the panel; still let
	// Ctrl+Z reach the view's own undo (e.g. Video Edit or Movie) when no text field took it.
	if (!_view_has_focus && _view_controls_have_focus && key == platform::key::z && keys.primary() && !keys.alt &&
	    !keys.shift && (_state.view_mode() == view_type::edit || _state.view_mode() == view_type::movie) &&
	    _view->key_down(key, keys))
		return true;

	if (!_view_controls_have_focus && _state.is_items_or_media_view() && handle_items_navigation_key_down(key, keys))
		return true;

	return handle_zoom_scale_key_down(key, keys);
}

bool app_frame::text_input(const std::string_view text)
{
	return _view_has_focus && _view && _view->text_input(text);
}

ui::focus_mode app_frame::focus_mode() const
{
	if (_search_has_focus || _focused_filter != filter_box::none) return ui::focus_mode::text_edit;
	if (_view_has_focus && _view) return _view->focus_mode();
	return ui::focus_mode::none;
}

void app_frame::toggle_full_screen()
{
	_state.is_full_screen = !_state.is_full_screen;

	if (_state.is_full_screen)
	{
		if (!_state.has_selection() && _state.has_display_items())
		{
			// Media view needs something to show. Remember what full screen had to pick so it is
			// not left behind afterwards as a target the user never chose.
			_state.select_next(&body(), true, false, false);
			_full_screen_auto_selected = _state.focus_item();
		}

		_state.view_mode(view_type::media);
		body().tick();
	}
	else
	{
		// Leaving full screen returns to browsing only when full screen was the media view. A task
		// view entered from full screen keeps its own mode and the selection it is working on.
		const auto was_media = _state.view_mode() == view_type::media;

		if (_full_screen_auto_selected)
		{
			const auto& selected = _state.selected_items();

			if (was_media && selected.size() == 1 && selected.items().front() == _full_screen_auto_selected)
			{
				_state.select_nothing(&body());
			}

			_full_screen_auto_selected.reset();
		}

		if (was_media)
		{
			_state.view_mode(view_type::items);
		}
	}

	// Full screen swaps to the media view and hides both bars, so release text focus first.
	if (_search_has_focus || _focused_filter != filter_box::none)
	{
		focus_view();
	}

	// A tutorial's window stays the size it is recorded at, and looks as full screen does on a screen that size.
	if (_tutorial)
	{
		invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::screen_saver |
		                view_invalid::command_state);
		return;
	}

	_app_frame->full_screen(_state.is_full_screen);
	invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::screen_saver |
	                view_invalid::command_state);
}

void app_frame::open_default_folder()
{
	bool success = false;

	if (!command_line.selection.is_empty())
	{
		success = _state.open_external_file(&body(), command_line.selection);
	}
	else if (!command_line.folder_path.is_empty())
	{
		// An empty entry is not "no selection": append_items reads a non-empty set as an explicit
		// list of paths to select, so a folder-only command line must pass an empty set.
		df::unique_paths selection;
		if (!command_line.selection.is_empty()) selection.emplace(command_line.selection);
		success = _state.open(&body(), df::search_t().add_selector(command_line.folder_path), selection);
	}

	if (!success)
	{
		if (!saved_current_search.empty())
		{
			const auto search = df::search_t::parse(saved_current_search);

			if (!search.is_empty())
			{
				if (search.has_related())
				{
					// Opening related needs loading of related fields
					_state.open(&body(), search.related().path);
					success = true;
				}
				else
				{
					success = _state.open(&body(), search, {});
				}
			}
		}
	}

	if (!success)
	{
		_state.open(&body(),
		            df::search_t().add_selector(core::item_selector(known_path(platform::known_folder::pictures))), {});
	}
}

inline void app_frame::make_visible(const df::item_element_ptr& i)
{
	_view_items->make_visible(i);
}

void app_frame::element_broadcast(const view_element_event& event)
{
	_view_items->broadcast_event(event);
	_view_selector->broadcast_event(event);
	_view_edit->broadcast_event(event);
	_view_movie->broadcast_event(event);
	_view_media->broadcast_event(event);
	if (_other_screen) _other_screen->view().broadcast_event(event);
	_view_rename->broadcast_event(event);
	_view_sync->broadcast_event(event);
	_view_import->broadcast_event(event);
	_view_locate->broadcast_event(event);
	_view_tags->broadcast_event(event);
	_view_tag_review->broadcast_event(event);
	_view_explore->broadcast_event(event);
	_view_faces->broadcast_event(event);
}

void app_frame::focus_changed(const bool has_focus, ui::control* const child)
{
	core::trace(std::format("app_frame::focus {}", has_focus));

	if (child == _search_edit.get())
	{
		focus_search(has_focus);
	}
	else if (child && (child == _filter_edit.get() || child == _face_filter_edit.get()))
	{
		focus_filter(child, has_focus);
	}

	// The view frame holds the keyboard for the view, for a drawn part around it and for its panel's controls alike.
	const auto panel_focus = body().frame().focused_control();
	_view_has_focus = body().frame().has_focus() && !panel_focus && body()._keyboard.area == keyboard_area::view;
	_view_controls_have_focus = panel_focus != nullptr;

	invalidate_view(view_invalid::view_redraw | view_invalid::command_state);
}

void app_frame::item_focus_changed(const df::item_element_ptr& focus, const df::item_element_ptr& previous)
{
	core::trace("app_frame::focus_changed");

	if (_view_items->is_visible(previous))
	{
		_view_items->make_visible(focus);
	}

	_view_selector->make_visible(focus);
}

app_frame::selector_strip app_frame::selector_strip_for_view(const view_type m) const
{
	switch (m)
	{
	case view_type::edit: return selector_strip::edit;
	// Places from nearby photos keeps the items it was opened on, which the strip would change.
	case view_type::locate:
		return _view_locate && _view_locate->reviews_nearby() ? selector_strip::none : selector_strip::metadata;
	// The strip picks the selection, which Tags reviewing a tag across the collection, or an undo, does not act on.
	case view_type::tags:
		return _view_tag_review && _view_tag_review->is_open() ? selector_strip::none : selector_strip::metadata;
	case view_type::batch:
		return _view_batch->mode() == batch_tool_mode::metadata ? selector_strip::metadata : selector_strip::none;
	// Movie draws its own strip. That strip is the document -- ordered, duplicable, and removing a
	// tile removes it from the movie -- so sharing the selector would make one click mean "select"
	// in every other view and "seek" here.
	case view_type::movie: return selector_strip::none;
	default: return selector_strip::none;
	}
}

void app_frame::reset_selector_selection_anchor()
{
	_view_selector->reset_selection_anchor();
}

void app_frame::select_from_selector(const df::item_element_ptr& item, const platform::key_state keys)
{
	if (!item || !_view_selector->is_enabled()) return;

	switch (selector_strip_for_view(_state.view_mode()))
	{
	case selector_strip::edit:
		// Edit works on one item, so the strip navigates rather than selects.
		if (can_edit_in_edit_view(item)) _view_edit->select_item(item);
		break;

	case selector_strip::metadata:
		if (!can_edit_metadata_of(item)) break;

		if (keys.shift)
		{
			// The range is measured across the strip, so Shift can never reach an item the strip
			// filtered out and add it to what the task will write.
			_state.select(&strip(), _view_selector->selection_range(item), keys.primary());
		}
		else
		{
			_view_selector->selection_anchor(item);

			if (keys.primary() && item->is_selected())
			{
				_state.unselect(&strip(), item);
			}
			else
			{
				_state.select(&strip(), item, keys.primary(), false, false);
			}
		}
		break;

	case selector_strip::none: break;
	}
}

void app_frame::display_changed()
{
	core::assert_true(platform::is_ui_thread());

	if (!platform::is_closing())
	{
		_view->display_changed();
		_view_selector->display_changed();

		// The picture on screen is read for faces next: docs/faces.md#32-the-scan.
		if (const auto d = _state.display_state(); d && d->_item1)
			_state.item_index.faces().prioritize(d->_item1->path());

		invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::command_state |
		                view_invalid::screen_saver | view_invalid::media_elements | view_invalid::controller |
		                view_invalid::tooltip);
	}
};

void app_frame::reload()
{
	_view->reload();

	// Refresh is the user's recovery from anything stale, so it re-reads what is otherwise only
	// refreshed by an event: volume free space and labels change without notifying us at all, and
	// the cached optical-drive answer is refreshed on the same grounds.
	_has_burner.reset();
	invalidate_view(view_invalid::view_layout | view_invalid::group_layout | view_invalid::index |
	                view_invalid::refresh_items | view_invalid::item_scan | view_invalid::sidebar_drives |
	                view_invalid::command_state);
}

void app_frame::view_changed(const view_type m)
{
	core::assert_true(platform::is_ui_thread());
	core::assert_true(m != view_type::media || _state.is_full_screen);

	// Opening Locate on items that already carry a location must not hide them. A selector strip
	// that cannot show the item being placed reads as "nothing here" rather than as a live filter.
	// Places from nearby photos shows no strip.
	if (m == view_type::locate && setting.locate_only_without_location &&
	    !(_view_locate && _view_locate->reviews_nearby()))
	{
		const auto& selected = _state.selected_items().items();
		const auto focus = _state.focus_item();

		if ((focus && focus->has_gps()) ||
		    std::any_of(selected.begin(), selected.end(), [](const df::item_element_ptr& i) { return i->has_gps(); }))
		{
			setting.locate_only_without_location = false;
			invalidate_view(view_invalid::options_save);
		}
	}

	switch (selector_strip_for_view(m))
	{
	case selector_strip::edit:
		_view_selector->filter(can_edit_in_edit_view);
		_view_selector->activate(strip().extent());
		break;

	case selector_strip::metadata:
		if (m == view_type::locate) _view_selector->filter(locate_offers);
		else _view_selector->filter(can_edit_metadata_of);
		_view_selector->activate(strip().extent());
		break;

	case selector_strip::none:
		// A hidden strip holds no items: item visibility and the thumbnail queue belong to the view
		// that is actually on screen.
		_view_selector->deactivate();
		_view_selector->filter({});
		break;
	}

	// The view to show, and the panel of its controls, which the view owns and makes again here: a panel is also made
	// again without the view changing - a new selection in Tags or Batch, or a language change. The gesture under the
	// pointer can be on the panel being made again, so it goes first.
	auto* const old_panel = body().panel();
	view_controls_host* new_panel = nullptr;
	const auto with_panel = [this, &new_panel](auto& view) -> view_base*
	{
		body().reset_controller();
		new_panel = &view.controls(body().frame());
		return &view;
	};

	auto* v = _view;

	switch (m)
	{
	case view_type::items: v = _view_items.get(); break;
	case view_type::media: v = _view_media.get(); break;
	case view_type::edit: v = with_panel(*_view_edit); break;
	case view_type::movie: v = with_panel(*_view_movie); break;
	case view_type::rename: v = with_panel(*_view_rename); break;
	case view_type::batch: v = with_panel(*_view_batch); break;
	case view_type::import: v = with_panel(*_view_import); break;
	case view_type::sync: v = with_panel(*_view_sync); break;
	case view_type::locate: v = with_panel(*_view_locate); break;
	case view_type::tags:
		// Tags reviewing a tag across the collection, or an undo, shows that review in place of the selection's.
		v = _view_tag_review->is_open() ? with_panel(*_view_tag_review) : with_panel(*_view_tags);
		break;
	case view_type::explore: v = _view_explore.get(); break;
	case view_type::faces: v = with_panel(*_view_faces); break;
	case view_type::options: v = with_panel(*_view_options); break;
	default: break;
	}

	if (new_panel || old_panel)
	{
		// The panel is drawn in the view's frame, which the app layout lays out again with it. A part of the panel it
		// replaces can have the keyboard no longer.
		if (body()._keyboard.area == keyboard_area::panel) body().keyboard_to(keyboard_area::view, nullptr);
		body().panel_changed(m == view_type::options);
		invalidate_view(view_invalid::app_layout);
	}

	if (v != _view)
	{
		if (_view)
		{
			_view->deactivate();
		}

		_view = v;
		body().reset_controller();
		_view->activate(body()._view_bounds.extent());
		// Offscreen only. The items the user was just looking at are the ones the media view is about to
		// step through, and their thumbnail surfaces are what stands in for each image while it loads.
		free_graphics_resources(true, true);
		focus_view();

		invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::group_layout |
		                view_invalid::command_state | view_invalid::media_elements | view_invalid::tooltip |
		                view_invalid::controller | view_invalid::address);
	}
}

void app_frame::language_changed(const std::string_view lang_code)
{
	_state.display_language_changed();
	view_changed(_state.view_mode());
	queue_location([this, lang_code = std::string(lang_code)](location_cache& lc)
	{
		lc.set_display_language(lang_code);
		invalidate_view(view_invalid::sidebar);
	});
	// Explicit, because visual_options no longer carries the sidebar: every sidebar label is translated,
	// so a language change is one of the few option changes that really does rebuild it.
	invalidate_view(view_invalid::visual_options | view_invalid::sidebar);
}

void app_frame::select_language(const std::string_view lang_code)
{
	setting.language = lang_code;

	if (core::icmp(lang_code, "en") == 0)
	{
		tt.clear();
	}
	else
	{
		const auto lang_folder = known_path(platform::known_folder::running_app_folder).combine("languages");
		const auto lang_path = lang_folder.combine_file_ext(lang_code, ".po");
		tt.load_lang(lang_path.name(), load_po(lang_path));
		register_file_group_spellings();
	}

	language_changed(lang_code);
}

void app_frame::command_starting(const ui::command& c)
{
	core::log(__FUNCTION__, c.text.empty() ? c.id : c.text);
}

void app_frame::command_ran(const ui::command& /*c*/)
{
	invalidate_view(view_invalid::command_state);
}

bool app_frame::runs_in_zoom_mode(const commands id) const
{
	if (const auto group = _command_groups.find(id);
	    group != _command_groups.end() && group->second == command_group::rate_flag)
		return true;

	return id == commands::view_zoom || id == commands::view_zoom_toggle_fit || id == commands::view_zoom_100 ||
	       id == commands::view_zoom_in || id == commands::view_zoom_out || id == commands::view_zoom_pane_flip ||
	       id == commands::view_fullscreen;
}

void app_frame::track_menu(ui::frame& parent, const recti bounds, const std::vector<ui::command_ptr>& commands)
{
	// What is playing goes on under a menu, which only holds the sequence where it is (view_state::tick). A
	// command chosen from it pauses, or lets go of, the playing file as it needs to.
	complete_pending_events(); // process any menu updates
	parent.track_menu(bounds, commands);
}

void app_frame::invoke(const commands id)
{
	ui::run_command(find_command(id));
}

void app_frame::report_scope_unavailable(const df::search_t& path)
{
	// Shown on the next UI turn so the failed open() call can unwind first.
	queue_ui([this, path]
	{
		const auto dlg = make_dlg(window());

		// Whatever was playing belongs to the scope that just failed, so it stops while the
		// question is on screen, like every other modal.
		pause_media pause(_state);

		enum class choice
		{
			none,
			retry,
			parent
		};
		auto selected = std::make_shared<choice>(choice::none);

		// The parent of the scope that failed, not of the scope still on screen.
		const auto parent = find_parent_search(path);

		std::vector<view_element_ptr> controls;
		controls.emplace_back(
			set_margin(std::make_unique<ui::title_control2>(dlg->frame(), icon_index::error, tt.scope_unavailable_title,
		                                                    str_format(tt.scope_unavailable_fmt.sv(), path.text()))));
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(
			set_margin(std::make_unique<link_element>(tt.scope_unavailable_retry, [&d = *dlg, selected]
		{
			*selected = choice::retry;
			d.close(false);
		})));

		if (!parent.parent.is_empty())
		{
			controls.emplace_back(
				set_margin(std::make_unique<link_element>(tt.scope_unavailable_parent, [&d = *dlg, selected]
			{
				*selected = choice::parent;
				d.close(false);
			})));
		}

		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::make_unique<ui::close_control>(dlg->frame()));

		dlg->show_modal(std::move(controls), {44}, {44});

		if (*selected == choice::retry)
		{
			_state.open(&body(), path, {});
		}
		else if (*selected == choice::parent)
		{
			_state.open(&body(), parent.parent, make_unique_paths(parent.selection));
		}
	});
}

bool app_frame::can_open_search(const df::search_t& /*link*/)
{
	if (_view->can_exit()) return true;

	// Say why the new scope was refused rather than appearing to do nothing.
	const auto name = _view->operation_name();

	if (!name.empty())
	{
		make_dlg(window())->show_message(icon_index::question, tt.cancel_operation_title,
		                                 str_format(tt.scope_busy_fmt.sv(), name));
	}

	return false;
}

void app_frame::folder_changed(const core::folder_path folder)
{
	// A watched tree also reports folders no listing walked into - hidden ones, a sync tool's working
	// folders - and validating one would index it and query the listing again for nothing shown. A folder
	// made since is found by validating its parent, whose change its creation reports.
	const auto& selectors = _state.search().selectors();
	const auto is_watched_folder = std::ranges::any_of(selectors,
	                                                   [folder](const auto& s) { return s.folder() == folder; });
	if (!is_watched_folder && !_item_index.knows_folder(folder)) return;

	// Sync clients and batch tools report many changes in quick succession, so collect the folders and
	// let tick compare them once the burst has settled.
	_folder_change_time = core::now();
	_folders_changed.emplace(folder);
}

void app_frame::dpi_changed()
{
	_view_items->sidebar().dpi_changed();

	const view_element_event e{view_element_event_type::dpi_changed, nullptr};
	element_broadcast(e);

	invalidate_view(view_invalid::app_layout);
}

void app_frame::on_window_layout(render::measure_context& mc, const sizei extent, const bool is_minimized)
{
	if (!is_minimized)
	{
		_extent = extent;
		layout(mc);
	}
}

// A container: what it shows is its regions'.
void app_frame::on_window_paint(render::draw_context& /*dc*/)
{
}

// The frame paints the parts of the status bar that are not controls: the totals among them, and the
// view's status in the room they leave, which says what the view is doing. A run shows it in a pill: one
// that fills as the count rises, or that pulses while the run cannot yet say how much is left.
void app_frame::draw_status_bar(render::draw_context& dc)
{
	_status_text_clipped = false;
	if (!_show_bars || !_view) return;

	constexpr auto font = render::font_face::dialog;
	const auto text_color = core::color(dc.colors.foreground, dc.colors.alpha);

	if (!_totals_bounds.is_empty())
	{
		dc.draw_text(_totals_text, _totals_bounds, font, render::text_style::single_line_center, text_color, {});
	}

	const auto status = _view->status();
	const auto progress = _view->progress();
	const auto counted = progress.active && progress.total > 0;
	const auto position = std::clamp(progress.position, int64_t{}, std::max(progress.total, int64_t{}));

	std::string text(status);
	if (counted) text = std::format("{}{}{} / {}", status, status.empty() ? "" : "  ", position, progress.total);
	if (text.empty() || _status_text_bounds.is_empty()) return;

	auto text_bounds = _status_text_bounds;

	if (_view == _view_faces.get() && !_receipt_prefix_bounds.is_empty())
	{
		dc.draw_text(_receipt_prefix, _receipt_prefix_bounds, font, render::text_style::single_line, text_color, {});
		dc.draw_text(_receipt_suffix, _receipt_suffix_bounds, font, render::text_style::single_line, text_color, {});
		return;
	}

	if (progress.active)
	{
		// Measured at the final count, so the pill does not twitch every time a digit is added.
		const auto widest = counted ? std::format("{}{}{} / {}", status, status.empty() ? "" : "  ", progress.total,
		                                          progress.total)
		                            : text;
		const auto extent = dc.measure_text(widest, font, render::text_style::single_line, _status_text_bounds.width());
		const auto height = std::min(_status_text_bounds.height(), extent.cy + dc.padding1 * 2);
		const auto top = _status_text_bounds.top + (_status_text_bounds.height() - height) / 2;
		const recti pill(_status_text_bounds.left, top,
		                 std::min(_status_text_bounds.right, _status_text_bounds.left + extent.cx + dc.padding2 * 2),
		                 top + height);

		if (counted)
		{
			dc.draw_rounded_rect(pill, core::color(ui::style::colors.important_background, dc.colors.alpha * 0.3f),
			                     dc.padding1);
			auto done = pill;
			done.right = pill.left + core::mul_div(pill.width(), static_cast<int>(std::min<int64_t>(position, INT_MAX)),
			                                       static_cast<int>(std::min<int64_t>(progress.total, INT_MAX)));
			if (!done.is_empty())
			{
				dc.draw_rounded_rect(done, core::color(ui::style::colors.important_background, dc.colors.alpha),
				                     dc.padding1);
			}
		}
		else
		{
			const auto alpha = command_progress_alpha(progress.active, progress.total, core::now_ms());
			dc.draw_rounded_rect(pill, core::color(ui::style::colors.important_background, dc.colors.alpha * alpha),
			                     dc.padding1);
		}

		text_bounds = pill.inflate(-dc.padding2, 0);
	}

	constexpr auto style = render::text_style::single_line;
	const auto extent = dc.measure_text(text, font, style, 100000);
	_status_text_clipped = extent.cx > text_bounds.width() || extent.cy > text_bounds.height();
	dc.draw_text(text, text_bounds, font, style, text_color, {});
}

void app_frame::title_bar_mouse_move(const pointi loc)
{
	if (!_app_logo) return;

	const auto logo_hover = _title_bounds.contains(loc);

	if (_app_logo->hover(logo_hover))
	{
		if (render::animations_enabled())
		{
			ui::animate(_app_logo.get(), _scope.guard([this]
			{
				if (!_app_logo) return false;
				const auto animating = _app_logo->step_background();
				if (animating) title_bar().frame().invalidate(_app_logo->invalidate_bounds());
				return animating;
			}));
			invalidate_view(view_invalid::animations);
		}
		else
		{
			if (_app_logo->step_background_if_animations_disabled())
			{
				title_bar().frame().invalidate(_app_logo->invalidate_bounds());
			}
		}
	}

	if (_app_logo_hover != logo_hover)
	{
		_app_logo_hover = logo_hover;
		invalidate_view(view_invalid::tooltip);
	}
}

void app_frame::title_bar_mouse_leave()
{
	if (!_app_logo_hover) return;

	_app_logo_hover = false;

	if (_app_logo->hover(false))
	{
		if (render::animations_enabled())
		{
			ui::animate(_app_logo.get(), _scope.guard([this]
			{
				if (!_app_logo) return false;
				const auto animating = _app_logo->step_background();
				if (animating) title_bar().frame().invalidate(_app_logo->invalidate_bounds());
				return animating;
			}));
			invalidate_view(view_invalid::animations);
		}
		else
		{
			if (_app_logo->step_background_if_animations_disabled())
			{
				title_bar().frame().invalidate(_app_logo->invalidate_bounds());
			}
		}
	}

	invalidate_view(view_invalid::tooltip);
}

void app_frame::title_bar_click(const pointi loc)
{
	if (_app_logo && _title_bounds.contains(loc))
	{
		invoke(commands::view_help);
	}
}

void app_frame::activate(const bool is_active)
{
	if (_is_active != is_active)
	{
		_is_active = is_active;
		_view_items->sidebar()._is_active = is_active;
	}

	invalidate_view(view_invalid::view_redraw);
}

void app_frame::web_service_cache(std::string key, std::function<void(const std::string&)> f)
{
	queue_database([this, key = std::move(key), f = std::move(f)](const database& db)
	{
		auto result = db.web_service_cache(key);

		queue_async(async_queue::cloud, [result, f] { f(result); });
	});
}

void app_frame::web_service_cache(std::string key, std::string value)
{
	queue_database([key = std::move(key), value = std::move(value)](const database& db)
	{ db.web_service_cache(key, value); });
}

void app_frame::work_progress(const void* source, const int64_t done, const int64_t total)
{
	core::assert_true(platform::is_ui_thread());
	_work_reports.update(source, done, total);
	platform::show_progress(done, total);
}

void app_frame::work_finished(const void* source)
{
	core::assert_true(platform::is_ui_thread());
	if (!_work_reports.finish(source)) return;

	if (const auto latest = _work_reports.latest())
	{
		platform::show_progress(latest->done, latest->total);
	}
	else
	{
		platform::end_progress();
	}
}

void app_frame::search_text_changed(const std::string_view text)
{
	if (_search_predictions_frame && _search_has_focus)
	{
		_search_session.typed(text);
		_search_predictions_frame->selected(nullptr, ui::complete_strategy_t::select_type::init);
		_search_predictions_frame->search(std::string(text));
	}
}

// docs/design.md#a-tag-everywhere: a tag's row opens Tags on that tag across the collection, rather than the selection.
void app_frame::open_tag_review(const std::string_view tag, const bool rename)
{
	if (_view && _view->progress().active) return;
	_view_tag_review->review_tag(std::string(tag), rename);
	if (_state.view_mode() != view_type::tags) _state.view_mode(view_type::tags);
	else view_changed(view_type::tags);
}

// docs/design.md#undoing-a-bulk-change: the last bulk change opened again in the view that made it, with Undo ready.
void app_frame::open_bulk_change()
{
	const auto& change = _state.last_bulk_change();

	// docs/locations.md#places-from-nearby-photos: places written from nearby photos reopen in Locate's review.
	if (change && change->view == view_type::locate && !(_view && _view->progress().active))
	{
		_view_locate->review_nearby_undo();
		if (_state.view_mode() != view_type::locate) _state.view_mode(view_type::locate);
		else view_changed(view_type::locate);
		return;
	}

	if (!change || change->view != view_type::tags || (_view && _view->progress().active)) return;
	_view_tag_review->review_undo();
	if (_state.view_mode() != view_type::tags) _state.view_mode(view_type::tags);
	else view_changed(view_type::tags);
}

void app_frame::delete_items(const df::item_set& items)
{
	const auto title = tt.command_delete;
	auto dlg = make_dlg(window());
	// Held to the set it was given. A per-item Delete names one item that need not be selected, and
	// validating the selection instead answered about files the command was never going to touch.
	const auto can_process = _state.can_process_items_and_mark_errors(&body(), items,
	                                                                  df::process_items_type::local_file_or_folder);

	pause_media pause(_state);

	if (can_process.fail())
	{
		dlg->show_message(icon_index::error, title, can_process.to_string());
	}
	else
	{
		const auto will_recycle = platform::can_recycle(items.file_paths(), items.folder_paths());
		const auto summary = items.summary();
		const auto item_count = (summary.total_items() + summary.total_folders()).count;
		constexpr int64_t many_files_threshold = 50;

		const auto& info_fmt = will_recycle ? wastebasket_text(tt.delete_info_fmt, tt.delete_info_trash_fmt)
		                                    : tt.delete_info_permanent_fmt;

		std::vector<view_element_ptr> controls;
		auto title_control = std::make_unique<ui::title_control2>(dlg->frame(), icon_index::cancel, title,
		                                                          format_plural_text(info_fmt, items),
		                                                          std::vector<core::const_surface_ptr>{}, items.size());
		title_control->selection_async(items.thumbs(), items.size(), _state._async);
		controls.emplace_back(set_margin(std::move(title_control)));

		const auto add_warning = [&controls](const std::string_view text)
		{
			auto warning = std::make_unique<text_element>(text, flex_item::stretch | view_element_style::important);
			warning->margin = {10, 10};
			warning->padding = {10, 10};
			warning->update_background_color();
			controls.emplace_back(std::move(warning));
		};

		if (item_count > many_files_threshold)
		{
			add_warning(format_plural_text(tt.delete_many_warning_fmt, items));
		}

		if (!will_recycle)
		{
			add_warning(wastebasket_text(tt.delete_no_recycle_warning, tt.delete_no_trash_warning));
		}

		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::make_unique<ui::ok_cancel_control>(dlg->frame(), tt.button_delete));

		// Skipping the application confirmation is a convenience for deletions that should recycle. Windows
		// still asks for its own consent if a requested recycle would become permanent; Linux asks nothing,
		// and leaves what it cannot trash where it is.
		const auto needs_confirmation = setting.confirm_deletions || !will_recycle;

		if (!needs_confirmation || dlg->show_modal(std::move(controls)) == ui::close_result::ok)
		{
			// Navigation follows the selection, so it only applies when the selection is what is
			// leaving. Deleting one item from its own row must not move the cursor off a selection
			// that is still there.
			const auto deleting_the_selection = !items.empty() && items == _state.selected_items();
			const auto next = deleting_the_selection ? _state.next_unselected_item() : df::item_element_ptr{};

			// Only selector folders are live-watched, so a search that names no folder - related
			// items, duplicates, a tag or a date - has nothing watching it and would keep listing
			// what was just deleted. This is noted before the operation and reported after it
			// whatever the result, because a cancelled or partly failed delete still removes files.
			core::unique_folders touched;
			for (const auto& path : items.file_paths()) touched.emplace(path.folder());
			for (const auto& path : items.folder_paths()) touched.emplace(path.parent());

			auto deleted = false;

			{
				detach_file_handles detach(_state);
				shell_file_operation_ui processing(body(), window());

				// Where the platform cannot recycle everything, the dialog above said so and was agreed to: it
				// recycles what it can and is not asked to confirm the rest again (Windows would otherwise ask a
				// second time), so a network delete is one question, not two.
				const auto mode = will_recycle ? platform::delete_mode::recycle
				                               : platform::delete_mode::recycle_where_possible;
				const auto res = platform::delete_items(items.file_paths(), items.folder_paths(), mode);

				if (res.success())
				{
					deleted = true;
					// The display moves on with the cursor below rather than reopening a file that has gone.
					if (_state.displays_one_of(items)) detach.keep_display_closed();
				}
				else if (res.code != platform::file_op_result_code::cancelled)
				{
					dlg->show_message(icon_index::error, title, res.format_error(tt.delete_error));
				}

				_state.invalidate_view(view_invalid::view_layout | view_invalid::group_layout |
				                       view_invalid::command_state | view_invalid::app_layout);
			}

			if (deleted) _state.remove_items(&body(), items, next);
			_state.item_index.queue_validate_changed_folders(touched);
		}
	}
}

void app_frame::focus_view()
{
	body().keyboard_to(keyboard_area::view, nullptr);
	body().frame().focus();
}

std::vector<app_frame::keyboard_stop> app_frame::keyboard_stops() const
{
	std::vector<keyboard_stop> stops;

	const auto add_controls = [&stops](const std::vector<ui::control*>& controls)
	{
		for (auto* const c : controls)
		{
			if (c && ui::is_tab_stop(*c, controls)) stops.push_back({c});
		}
	};

	const auto add_parts = [this, &stops](const keyboard_area area)
	{
		if (auto parts = body().keyboard_parts(area); !parts.empty())
			stops.push_back({nullptr, std::move(parts), area});
	};

	if (_show_bars) add_controls(title_bar()._controls);

	add_parts(keyboard_area::sidebar);
	if (!body()._view_bounds.is_empty()) stops.emplace_back();
	add_parts(keyboard_area::listing);
	add_parts(keyboard_area::media);
	if (body()._strip->is_visible() && _view_selector->is_enabled() && _view_selector->has_items())
		stops.push_back({.strip = true});

	// The panel's controls and links in its order; the parts of one element - the stars of a rating - are one stop.
	if (const auto panel = body().keyboard_region_of(keyboard_area::panel))
	{
		const auto targets = find_keyboard_targets(panel->roots, panel->offset);
		std::vector<ui::control*> controls;

		for (const auto& target : targets)
		{
			if (auto* const* const c = std::get_if<ui::control*>(&target)) controls.push_back(*c);
		}

		for (const auto& target : targets)
		{
			if (auto* const* const c = std::get_if<ui::control*>(&target))
			{
				if (*c && ui::is_tab_stop(**c, controls)) stops.push_back({*c});
			}
			else if (const auto& part = std::get<keyboard_part>(target);
			         !stops.empty() && !stops.back().parts.empty() &&
			         stops.back().parts.front().element == part.element)
			{
				stops.back().parts.push_back(part);
			}
			else
			{
				stops.push_back({nullptr, {part}, keyboard_area::panel});
			}
		}
	}

	if (_show_bars) add_controls(status_bar()._controls);
	return stops;
}

int app_frame::current_keyboard_stop(const std::vector<keyboard_stop>& stops)
{
	const auto index_of = [&stops](const auto& is_it)
	{
		const auto found = std::ranges::find_if(stops, is_it);
		return found == stops.end() ? -1 : static_cast<int>(found - stops.begin());
	};

	if (auto* const control = keyboard_control())
	{
		const auto group = control->traits.radio_group;
		return index_of([control, group](const keyboard_stop& stop) {
			return stop.control == control || (group >= 0 && stop.control && stop.control->traits.radio_group == group);
		});
	}

	if (strip().frame().has_focus()) return index_of([](const keyboard_stop& stop) { return stop.strip; });
	if (!body().frame().has_focus()) return -1;

	if (const auto part = body().focused_part())
	{
		return index_of([&part](const keyboard_stop& stop)
		{ return std::ranges::any_of(stop.parts, [&part](const keyboard_part& p) { return p.is(*part); }); });
	}

	return index_of([](const keyboard_stop& stop) { return !stop.control && stop.parts.empty() && !stop.strip; });
}

void app_frame::move_keyboard(const bool forward)
{
	const auto stops = keyboard_stops();
	if (stops.empty()) return;

	const auto count = static_cast<int>(stops.size());
	const auto current = current_keyboard_stop(stops);
	const auto next = current < 0 ? (forward ? 0 : count - 1) : (current + (forward ? 1 : count - 1)) % count;
	keyboard_to(stops[next]);
}

void app_frame::keyboard_to(const keyboard_stop& stop)
{
	body()._keyboard_cues = true;

	if (stop.control)
	{
		stop.control->focus();
		// As Tab within one frame enters it: an edit with its text selected, so typing replaces it.
		if (stop.control->traits.kind == ui::control_kind::edit) static_cast<ui::edit*>(stop.control)->select_all();
	}
	else if (stop.strip)
	{
		strip().frame().focus();
	}
	else
	{
		focus_view();

		if (!stop.parts.empty())
		{
			// A group is entered at its checked part - the sidebar's row for what the listing shows - or else its first.
			const auto checked = std::ranges::find_if(stop.parts, [](const keyboard_part& part)
			{ return part.element->is_style_bit_set(view_element_style::checked); });
			body().keyboard_to(stop.area, &*(checked != stop.parts.end() ? checked : stop.parts.begin()));
		}
	}
}

ui::control* app_frame::keyboard_control() const
{
	for (const auto* const frame : {&title_bar().frame(), &body().frame(), &status_bar().frame()})
	{
		if (auto* const control = frame->focused_control()) return control;
	}

	return nullptr;
}

// What has the keyboard is where the menu is asked for: a control, the part the keyboard is on, or what the view
// acts on, at its middle where the view names nothing. The strip offers none, as a right-click on it does not.
void app_frame::open_keyboard_menu()
{
	recti bounds;

	if (const auto control = keyboard_control())
	{
		bounds = control->window_bounds();
	}
	else if (body().frame().has_focus())
	{
		const auto part = body().focused_part();
		auto local = part ? part->bounds : _view->keyboard_bounds();
		if (local.is_empty()) local = recti(body()._view_bounds.center(), sizei{});
		bounds = local.offset(body().frame().client_to_screen({}));
	}
	else
	{
		return;
	}

	if (const auto commands = menu(bounds.center()); !commands.empty()) track_menu(window(), bounds, commands);
}

bool app_frame::can_exit()
{
	// Closing the application while a task is running is a decision for the user to make,
	// not something to silently refuse.
	if (!_view->confirm_exit()) return false;
	return !_view_movie || _view == _view_movie.get() || _view_movie->confirm_exit();
}

bool app_frame::edit_has_changes() const
{
	return _view_edit && _view_edit->has_changes();
}

bool app_frame::pre_init()
{
	register_diffractor_icon_font();
	core::log("main", df::format_version(false));

	// Written before anything can fail, so a truncated or crash-terminated log still says which
	// machine shape produced it. Perf numbers are only readable against the core count.
	core::log("main",
	          std::format("windows {} {} {} | {} cores", platform::OS(), sizeof(void*) == 8 ? "64-bit" : "32-bit",
#ifdef _DEBUG
	                      "debug",
#else
	                      "release",
#endif
	                      std::thread::hardware_concurrency()));

	std::setlocale(LC_ALL, "en_US.UTF-8");

	// Built here so the crash handler, which flushes the open-file list, never has to construct it
	// (and read from disk) inside a faulting process.
	(void)crash_files();

#ifndef WINSTORE
	// What a crash report says of this run, in case it is the one a fatal signal ends (a run that crashes in process
	// has the whole of it in front of it, and needs none of this).
	df::keep_crash_report_text();
#endif

	// The renderers scale and convert pictures with FFmpeg's swscale, as the decoder does.
	render::make_surface_scaler = []() -> std::unique_ptr<render::surface_scaler>
	{
		return std::make_unique<av_scaler>();
	};

	return true;
}

int run_console_tests(std::string_view test_filter);
int validate_po_files();

void load_setting_language()
{
	if (setting.language == "en") return;

	const auto lang_folder = known_path(platform::known_folder::running_app_folder).combine("languages");
	const auto lang_path = lang_folder.combine_file_ext(setting.language, ".po");

	const auto po_entries = load_po(lang_path);
	tt.load_lang(lang_path.name(), po_entries);
	register_file_group_spellings();
}

bool app_frame::parse_command_line(const std::string_view command_line_text)
{
	command_line.parse(command_line_text);

	// A collection of its own never shares the user's settings: saving them would replace the user's own
	// collection folders with it. Given no -profile, it keeps them beside itself.
	if (!command_line.collection_folder.empty() && command_line.profile_folder.empty())
	{
		auto folder = command_line.collection_folder;
		while (!folder.empty() && core::is_path_sep(folder.back())) folder.pop_back();
		command_line.profile_folder = folder + "-profile";
	}

	// A profile named relative to where the program was started is the folder there
	if (const auto& profile = command_line.profile_folder; !profile.empty())
		use_profile_folder(core::is_path(profile) ? core::folder_path(profile)
		                                          : platform::current_directory().combine(profile));

	// A tool called once, or an agent session: each answers from the same tools (app_mcp.h).
	if (command_line.agent.wanted())
	{
		const auto options = command_line.agent.options();
		df::network_allowed = options.allow.network;
		_agent_hooks = std::make_unique<diffractor_agent>(*this);
		_mcp = std::make_unique<ui::agent_host>(*_agent_hooks, options, !command_line.agent.tool.empty());
		add_diffractor_tools(*_mcp, *this);
	}

#ifndef WINSTORE
	// The run's profile and its session's network are known now, so what a crash report says of whether it reports.
	df::keep_crash_report_text();
#endif

	return command_line.console_test || command_line.validate_po || !command_line.agent.tool.empty();
}

int app_frame::run_console_mode()
{
	// /test runs the suite; /validate-po checks the translations against the strings app_text registers;
	// -tool calls one tool and prints what it answers.
	if (command_line.console_test) return run_console_tests(command_line.test_filter);
	if (command_line.validate_po) return validate_po_files();
	return _mcp->run_tool_once(command_line.agent.tool, command_line.agent.tool_arguments);
}

std::shared_ptr<core::mcp::server> app_frame::agent_server()
{
	return ui::agent_server(_mcp);
}

bool app_frame::wants_gpu() const
{
	// A window nobody sees is drawn by the software renderer: its pictures are the same, it never fades, and it
	// leaves the graphics crash guards the user's next start reads alone.
	if (_mcp && _mcp->options().presence != ui::agent_presence::visible) return false;
	return setting.use_gpu && !command_line.no_gpu;
}

void app_frame::update_font_size() const
{
	// The Large text option scales the whole interface with it.
	constexpr int large_font_size = 21;

	render::set_base_font_size(setting.large_font ? large_font_size : render::default_font_size);
}

bool app_frame::init(const std::string_view command_line_text)
{
	if (_forwarded_launch) return false;
	log_func lf(__FUNCTION__);
	core::log(__FUNCTION__, std::format("is_app_installed {}", is_app_installed()));

#ifndef WINSTORE
	// A run that was ended by a fatal signal left a report, which says what it had open: those files are skipped
	// from here on, before anything scans, and the report is dealt with once the window is up (the settings it is
	// dealt with by are this run's own, and are final by now). Linux's runs leave them; Windows reports in process.
	df::collect_crash_reports(crash_files(), df::read_pending_crash_reports(),
	                          {.run_may_report = df::run_reports_to_diffractor(),
	                           .user_allows = setting.send_crash_dumps});
#endif

	// These files are skipped by the indexer for the rest of the session, so they are stated once
	// rather than left as an unexplained absence of metadata and thumbnails.
	if (const auto skipped = crash_files().skipped_file_count(); skipped > 0)
	{
		core::log(__FUNCTION__, std::format("skipping {} file(s) that crashed a previous run of this release{}",
		                                    skipped, crash_files().is_full() ? " - the crash list is full" : ""));
	}

	command_line.parse(command_line_text);
	load_file_types();

	// An agent session makes its window when a tool first needs one, unless it was started with it.
	if (_mcp && _mcp->options().presence == ui::agent_presence::none)
	{
		// Until then its tools speak the user's language, and name what they make in it, as the window does.
		load_setting_language();
		_mcp->started();
		return true;
	}

	std::string why;
	const auto started = start_window(why);
	if (_mcp) _mcp->started();
	return started;
}

bool app_frame::start_window(std::string& why)
{
	if (_window_started) return true;

	// Two processes writing one index would each undo the other's work, so an agent session refuses a profile another
	// Diffractor has open. An ordinary run holds its profile so that a session can tell, and runs whatever it finds.
	{
		const auto profile = crypto::to_sha256(core::to_lower(app_cache_folder().text().sv()));
		auto locked = platform::try_lock_instance(std::format("Diffractor.Profile.{}", profile));

		if (_mcp && !locked.lock)
		{
			why = locked.already_running
			          ? "Diffractor is already open with this profile. Close it, or start the session with "
			            "-profile:<folder> to keep one of its own."s
			          : std::format("The profile could not be claimed: {}", locked.error);
			return false;
		}

		_profile_lock = std::move(locked.lock);
	}

	_item_index.init_item_index();

	const auto& store = _settings;
	load_options(store);

	// load_options re-runs setting.read(), which puts the persisted values back, so the safe
	// start decided in load_settings has to be re-applied over them. reset_presentation is
	// idempotent, so this is the same answer, not a second decision.
	if (_safe_start) setting.reset_presentation();
	// And so has a run's own -profile and -collection, and an agent session's, over what an earlier run saved.
	apply_run_settings();

	load_setting_language();

	update_font_size();
	// Issue #227: only seed the default favorite tags on first run. After the user has
	// configured favorites once (flag set below, persisted on save) an empty list is
	// respected instead of resurrecting the removed defaults on every launch.
	if (should_seed_default_favorite_tags(setting.favorite_tags_initialized, core::is_empty(setting.favorite_tags),
	                                      store->root_created()))
	{
		setting.favorite_tags = tt.default_favorite_tags;
	}
	setting.favorite_tags_initialized = true;

	initialise_commands();

	// The window holds the title bar, the view and the status bar, each a pane drawn on the window's one surface.
	ui::frame_style window_style;
	window_style.container = true;
	window_style.hardware_accelerated = true;
	window_style.colors = {ui::style::colors.view_background, ui::style::colors.view_text,
	                       ui::style::colors.view_selected_background};
	// An agent session's window paints where nobody sees it, unless the session was started to show it.
	window_style.offscreen = _mcp && _mcp->options().presence != ui::agent_presence::visible;
	_app_frame = ui::create_app_frame(*this, store, *this, window_style);

	if (!_app_frame)
	{
		why = std::string(tt.error_create_window_failed.sv());
		if (!_mcp) fail(tt.error_create_window_failed, {});
		return false;
	}

	// Each command the window runs - from a menu, a toolbar, a link, a key or an agent - runs through ui::run_command,
	// which tells the frame as it starts and once it has, until the window goes (on_window_destroy).
	ui::on_command_start([](const ui::command& c) { command_starting(c); });
	ui::on_command_run([this](const ui::command& c) { command_ran(c); });

	body().focus_listener = [this](const bool has_focus, ui::control* const child)
	{
		focus_changed(has_focus, child);
	};
	create_toolbars();
	if (platform::has_global_menu_bar())
	{
		if (const auto menu = find_command(commands::menu_main))
		{
			const std::array<ui::command_ptr, 1> menus{menu};
			ui::publish_app_menu_bar(menus);
		}
	}

	init_search();

	_bubble = _app_frame->create_bubble();
	_state.view_mode(view_type::items);
	for (const auto* const group : _starting_media_filter)
	{
		_state.filter().add_group(group);
	}
	serve_queue(work_task_queue, "work", true, platform::task_priority::normal, platform::thread_purpose::shell);

	open_default_folder();
	invalidate_view(view_invalid::address | view_invalid::sidebar_drives);

	// The application stops its workers before it goes, so they may refer to it.
	work_task_queue.post([this]
	{
		start_workers();
		check_for_updates_and_location(*this, _state);

		// Scanning the tool folders is file i/o; the result is published to the file type and
		// group tables on the UI thread, which owns them.
		auto tools = scan_tools();
		queue_ui([t = std::move(tools)]() mutable { apply_tools(std::move(t)); });

		// Render is offered only where the machine can encode, and finding out is platform work the
		// UI thread does not do. Asked once here; the answer is the platform's to cache.
		const auto can_write_movies = df::can_write_movies();
		queue_ui([this, can_write_movies]
		{
			_can_write_movies = can_write_movies;
			invalidate_view(view_invalid::command_state);
		});
	});

	if (!setting.sound_device.empty())
	{
		_state.change_audio_device(setting.sound_device);
	}

	_state.group_order(_starting_group_order, _starting_sort_order);
	focus_view();

	_window_started = true;
	_instance_ready = true;
	if (!_pending_instance_file.is_empty()) open_pending_instance_file();
	return true;
}

void app_frame::on_window_destroy()
{
	log_func lf(__FUNCTION__);
	_instance_ready = false;
	_instance_receiver.reset();
	ui::on_command_start({});
	ui::on_command_run({});

	// Before the window goes: the recording reads it until it stops, and its file is finished on the way out.
	_tutorial.reset();
	finish_recording();

	if (_app_logo) _app_logo->free_graphics_resources();
	_bubble.reset();
	_search_predictions_frame.reset();
	_other_screen.reset();
	// The panes stay until the application goes, with the views drawn in them; the gestures they hold go with the
	// window.
	body().reset_controller();
	strip().reset_controller();
	_item_index.reset();
	_state.reset();
	save_options();

	// Clean shutdown: clear the graphics crash guards so this run is not mistaken for a
	// crash on the next launch. (_state.reset above closes any decoders, releasing the
	// hardware-decode guard; clear both here to cover the GPU-render guard as well.)
	if (!platform::crash_guard_failed(platform::crash_guard::gpu_render))
	{
		platform::set_crash_guard(platform::crash_guard::gpu_render, false);
	}
	platform::set_crash_guard(platform::crash_guard::hw_video_decode, false);
}

void app_frame::command_hover(const ui::command_ptr& c, const recti window_bounds)
{
	if (_hover_command != c)
	{
		_hover_command = c;
		_hover_command_bounds = window_bounds;
		invalidate_view(view_invalid::tooltip);
	}
}

bool app_frame::on_event(const ui::frame_event& event)
{
	return ui::dispatch(event, [this](const ui::dpi_changed_event&) { dpi_changed(); },
	                    [this](const ui::activate_event& e) { activate(e.is_active); }, [this](const ui::tick_event&)
	{ tick(); }, [this](const ui::focus_changed_event& e) { focus_changed(e.has_focus, e.child); },
	                    [this](const ui::destroy_event&) { on_window_destroy(); },
	                    [this](const ui::command_hover_event& e) { command_hover(e.command, e.window_bounds); },
	                    [this](const ui::key_event& e) -> bool { return key_down(e.key, e.keys); });
}

// A view names its menu's commands, as it does its bars', and the frame builds them: the row of buttons
// first, set apart from the list, in which commands::none is a separator.
std::vector<ui::command_ptr> app_frame::context_menu(const view_menu& menu) const
{
	std::vector<ui::command_ptr> result;
	result.reserve(menu.list.size() + menu.own.size() + 3);

	if (!menu.row.empty())
	{
		const auto buttons = std::make_shared<ui::command>();
		for (const auto id : menu.row) buttons->buttons.emplace_back(find_command(id));
		result.emplace_back(buttons);
		result.emplace_back(nullptr);
	}

	if (!menu.own.empty())
	{
		result.insert(result.end(), menu.own.begin(), menu.own.end());
		if (!menu.list.empty()) result.emplace_back(nullptr);
	}

	for (const auto id : menu.list)
	{
		result.emplace_back(id == commands::none ? nullptr : find_command(id));
	}

	return result;
}

// The menu of the view under a screen point: the frame's own outside the view or where the view names none,
// and none over the panel beside it or the strip below it, whose controls have their own. The view's surface
// is a child window on Windows, and a child window's bounds are its parent's coordinates rather than the
// screen's, so the point reaches the view through the surface's own place on the screen.
view_menu app_frame::menu_at(const pointi screen)
{
	const auto loc = screen - body().frame().client_to_screen({});
	if (!recti(body().extent()).contains(loc)) return s_frame_menu;
	if (!body().in_view(loc)) return {};
	auto menu = _view->context_menu(loc);
	return menu.empty() ? s_frame_menu : menu;
}

std::vector<ui::command_ptr> app_frame::menu(const pointi loc)
{
	// The menu the platform asks for after Apps or Shift+F10 is already open beside what has the keyboard
	// (open_keyboard_menu), so the request it makes at no point is not answered with a second.
	if (loc == pointi{-1, -1}) return {};
	// The view may select what is under the pointer as it names its menu, so the commands' states follow that.
	const auto at = menu_at(loc);
	update_button_state(false);
	return context_menu(at);
}
void app_frame::exit()
{
	log_func lf(__FUNCTION__);
	_instance_ready = false;
	_instance_receiver.reset();
	stop_workers();
}

void app_frame::system_event(const platform::os_event_type ost)
{
	core::assert_true(platform::is_ui_thread());

	if (ost == platform::os_event_type::system_device_change)
	{
		_has_burner.reset();
		invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::sidebar_drives |
		                view_invalid::index);
	}
	else if (ost == platform::os_event_type::options_changed)
	{
		invalidate_view(view_invalid::options);
	}
	else if (ost == platform::os_event_type::dpi_changed)
	{
		invalidate_view(view_invalid::visual_options);
	}
	else if (ost == platform::os_event_type::screen_locked)
	{
		_state.stop();
	}
	else if (ost == platform::os_event_type::system_suspending)
	{
		// The machine may never come back (hibernate failure, flat battery), so treat suspend as
		// the last chance to persist. Stopping also releases the sleep block we are about to lose.
		_state.stop();
		save_options();
	}
	else if (ost == platform::os_event_type::system_resumed)
	{
		invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::sidebar |
		                view_invalid::index | view_invalid::screen_saver);
	}
	else if (ost == platform::os_event_type::session_ending)
	{
		// No prompting and no teardown: this runs before any shutdown question is asked, and again
		// once the session is really ending, and the process is terminated regardless of what it
		// does next.
		save_options();
	}
	else if (ost == platform::os_event_type::graphics_device_lost)
	{
		// Every texture and surface belongs to the device that has just gone away. Release
		// them here - the platform layer then rebuilds each window's draw context on the CPU
		// software backend, and the resources are staged again on the next paint.
		free_graphics_resources(false, false);
		invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw);
	}
}

void app_frame::final_exit()
{
	spell().flush_pending_custom_words();
	spell().configure_async(nullptr);

	// One aggregate block for the whole session - per-event tracing would swamp the log.
	df::log_perf_summary();
	log_file_op_summary();

	core::log("main", "exit");
	platform::close_log();
}

static void register_diffractor_chrome_icons()
{
	ui::set_chrome_icons({
		.check = icon_index::check,
		.checkbox_off = icon_index::checkbox_off,
		.checkbox_on = icon_index::checkbox_on,
		.radio_off = icon_index::radio_off,
		.radio_on = icon_index::radio_on,
		.close = icon_index::close,
		.maximize = icon_index::maximize,
		.minimize = icon_index::minimize,
		.restore = icon_index::restore,
	});
}

// What a Linux desktop knows Diffractor by: the window's application ID, which the desktop file's name, the AppStream
// metadata and the Flatpak in packaging/ repeat.
static constexpr auto diffractor_app_id = "com.diffractor.Diffractor";

// The one entry point: on Windows platform::run reads the command line as the system gives it, in UTF-16, and the
// arguments here are not used.
int main(int argc, char** argv)
{
	// app_frame builds its views here, before platform::run, and they belong to this thread.
	platform::set_ui_thread();
	core::set_app_name("Diffractor");
	core::set_app_id(diffractor_app_id);
	register_diffractor_chrome_icons();
	// Diffractor puts data - programs, devices, tracks, spelling suggestions - into its menus as it is, so only a marker
	// that starts a word is a mnemonic.
	ui::set_mnemonic_rule(ui::mnemonic_rule::word_start);
	app_frame app;
	return platform::run(app, argc, argv);
}

void app_frame::crash([[maybe_unused]] const core::file_path dump_file_path)
{
	// Claimed atomically: a test-then-increment let a second thread faulting inside this handler
	// start its own report and post a duplicate.
	auto unclaimed = 0;

	if (df::handling_crash.compare_exchange_strong(unclaimed, 1))
	{
		const core::scope_exit release_claim([] { --df::handling_crash; });

		if (_app_frame)
		{
			_app_frame->show(false);
		}

		flush_open_files_to_crash_files_list();

#ifndef WINSTORE
		// Asked here too: an agent session's Options page can tick crash reports back on.
		if (setting.send_crash_dumps && df::network_allowed)
		{
			core::log(__FUNCTION__, "*** CRASH ***");

			if (const auto last_loaded = df::last_loaded_path.load(std::memory_order_relaxed); !last_loaded.is_empty())
			{
				core::log(__FUNCTION__, std::format("Last file type opened: {}", last_loaded.extension()));
			}

			const auto* const render_func = render::rendering_func.load(std::memory_order_relaxed);

			if (!core::is_empty(render_func))
			{
				core::log(__FUNCTION__, std::format("Rendering function: {}", core::utf8_cast(render_func)));
			}

			if (dump_file_path.is_empty())
			{
				// Reported anyway: the logs carry the timeline, the configuration and the last file opened,
				// which is often enough to attribute the fault without a dump.
				core::log(__FUNCTION__, "no minidump was written - reporting logs only");
			}

			const auto log_file_path = platform::close_log();
			const auto previous_log_path = platform::previous_log_path;

			const auto now = core::utc_now();
			const auto date = now.date();

			const auto name = std::format("Diffractor-{}-{}-{:04}{:02}{:02}-{:02}{:02}{:02}.dmp", s_app_version,
			                              g_app_build, date.year, date.month, date.day, date.hour, date.minute,
			                              date.second);

			df::crash_submission submission;
			submission.version = s_app_version;
			submission.build = g_app_build;

			if (!dump_file_path.is_empty()) submission.files.emplace_back(dump_file_path, name);
			if (platform::exists(log_file_path))
				submission.files.emplace_back(log_file_path, std::string(log_file_path.name().sv()));
			if (platform::exists(previous_log_path))
				submission.files.emplace_back(previous_log_path, std::string(previous_log_path.name().sv()));

			std::ostringstream message;

			for (const auto& i : calc_app_info(_state.item_index, true))
			{
				message << i.first << " " << i.second << '\n';
			}

			submission.message = message.str();
			df::post_crash_report(submission);
		}
#endif
	}
}

// Inspect the graphics crash-guard flags left by the previous run and fall back if it
// crashed while a graphics subsystem was active. A HW-decode crash disables only hardware
// video decoding (narrowest attribution); a crash with the GPU active but no decode in
// progress disables GPU rendering. GPU device loss is handled as a one-session software
// recovery: the user's preference is preserved and retried after that session exits cleanly.
// Escalation is graceful: a decode crash drops decode first; GPU is dropped only if a later
// run still crashes with decode already off (so only gpu_render remains set).
static void apply_gpu_crash_guard()
{
	const auto decode_crashed = platform::read_crash_guard(platform::crash_guard::hw_video_decode);
	const auto gpu_crashed = platform::read_crash_guard(platform::crash_guard::gpu_render);

	if (!decode_crashed && !gpu_crashed)
	{
		return;
	}

	// Attribute to the narrowest subsystem: a hardware-decode crash disables only HW video
	// decode (never the GPU), even if HW decode happens to already be off; only a crash with
	// no decode in progress disables GPU rendering.
	if (decode_crashed)
	{
		if (setting.use_d3d11va)
		{
			setting.use_d3d11va = false;
			core::log(
				__FUNCTION__,
				"Previous run crashed during hardware video decode - disabling HW video decode (GPU rendering kept)");
		}
	}
	else if (gpu_crashed)
	{
		if (setting.use_gpu)
		{
			platform::suppress_crash_guard(platform::crash_guard::gpu_render, true);
			core::log(__FUNCTION__,
			          "Previous run lost the GPU device - using software rendering for this recovery session");
		}
		return;
	}

	// Hardware-decode failures retain the existing persistent fallback policy.
	setting.write();
	platform::set_crash_guard(platform::crash_guard::hw_video_decode, false);
	platform::set_crash_guard(platform::crash_guard::gpu_render, false);
}

bool app_frame::load_settings(const platform::setting_file_ptr& store)
{
	// Called early in startup (before the graphics factories and UI are created) so the
	// persisted preferences - notably use_gpu / use_d3d11va - are available in time to
	// initialise rendering. The store is the process's one, platform::settings() - a -profile's folder keeps a run's
	// settings apart from the user's, and an agent session's keeps what it changes to itself - and it is retained for
	// later load_options / save_options.
	_settings = store;

	setting.read();
	apply_run_settings();

	// An agent session is its own: it neither hands a file to a running window nor takes one from Explorer, and is no
	// start of the user's, so it records no startup history and leaves the graphics crash guards alone.
	if (_mcp)
	{
		connect_yuv_latch();
		return true;
	}

	// A forwarding launch never writes startup/crash history or creates the index and window.
	_forwarded_launch = reuse_running_instance();
	if (_forwarded_launch) return true;

	// A crash before the first frame repeats on every relaunch, and nothing the user did caused
	// it, so nothing they can stop doing avoids it. The count of starts that never settled is
	// raised here - the earliest point that has a store - and cleared once this one settles.
	_owns_startup_scope = platform::claim_startup_scope();

	uint32_t unsettled_starts = 0;
	_settings->read({}, s_unsettled_starts, unsettled_starts);
	const auto history = decide_startup(_owns_startup_scope, unsettled_starts);
	_safe_start = history.safe_start;
	if (history.record) _settings->write({}, s_unsettled_starts, history.next_unsettled);

	// Must happen here rather than in init(): the caller creates the graphics factories from
	// setting.use_gpu before init() runs, so a safe start decided later would leave the very
	// device creation it exists to avoid already done.
	if (_safe_start)
	{
		core::log(__FUNCTION__,
		          std::format("{} starts did not settle - reverting to safe presentation", unsettled_starts));
		setting.reset_presentation();
	}

	apply_gpu_crash_guard();
	connect_yuv_latch();

	return true;
}

bool app_frame::reuse_running_instance(const bool forward_file)
{
	if (!platform::can_receive_instance_requests() || !setting.reuse_existing_window) return false;
	const auto profile = crypto::to_sha256(core::to_lower(app_cache_folder().text().sv()));
	const auto name = std::format("Diffractor.{}.{}",
#ifdef _DEBUG
	                              "Debug",
#else
	                              "Release",
#endif
	                              profile);
	const auto forward = forward_file && command_line.can_forward_file();
	for (int attempt = 0; attempt < 2; ++attempt)
	{
		auto received = platform::receive_instance_requests(name, [this](std::vector<core::file_path> files)
		{ return accept_instance_files(std::move(files)); });
		_instance_claim_retry = received.already_running;
		if (received.receiver)
		{
			_instance_receiver = std::move(received.receiver);
			return false;
		}
		if (!received.already_running)
		{
			core::log(__FUNCTION__, received.error);
			return false;
		}
		if (!forward) return false;
		const std::array files{command_line.selection};
		const auto sent = platform::send_instance_request(name, files);
		if (sent.status == platform::instance_request_status::accepted)
		{
			core::log(__FUNCTION__, "File accepted by the running instance");
			return true;
		}
		core::log(__FUNCTION__, std::format("Opening a separate window: instance request {} {}",
		                                    static_cast<int>(sent.status), sent.error));
		if (sent.status != platform::instance_request_status::not_running) break;
	}
	return false;
}

bool app_frame::accept_instance_files(std::vector<core::file_path> files)
{
	if (!setting.reuse_existing_window || files.empty() || platform::is_closing() ||
	    (_instance_ready && (!_app_frame->is_enabled() || ui::is_command_active() || !view_gives_way())))
		return false;
	_pending_instance_file = files.back();
	if (_instance_ready) open_pending_instance_file();
	return true;
}

bool app_frame::view_gives_way() const
{
	if (_view->progress().active) return false;
	if (_view == _view_edit.get()) return !_view_edit->has_changes();
	if (_view == _view_options.get()) return !_view_options->has_changes();
	return true;
}

void app_frame::open_pending_instance_file()
{
	if (_instance_open_queued) return;
	_instance_open_queued = true;
	queue_ui([this]
	{
		_instance_open_queued = false;
		if (!_instance_ready || platform::is_closing() || _pending_instance_file.is_empty()) return;
		const auto file = std::exchange(_pending_instance_file, {});
		_app_frame->sys_command(platform::sys_command_type::activate);
		if (_state.open_external_file(&body(), file)) focus_view();
	});
}

std::string app_frame::restart_command_line()
{
	return command_line.format_restart_cmd_line();
}

void app_frame::save_recovery_state()
{
	// First, so the files open when Windows terminated the process are skipped on the next start.
	log_open_files_to_crash_files_list();
	flush_open_files_to_crash_files_list();
	save_options();
}

void app_frame::invalidate_view(const view_invalid invalid)
{
	if ((invalid && view_invalid::view_redraw) && !(invalid && view_invalid::scrubber))
	{
		_view_redraw_whole.store(true, std::memory_order_release);
	}

	auto expected = _invalids.load();
	auto updated = expected | invalid;

	while (!_invalids.compare_exchange_weak(expected, updated))
	{
		updated = expected | invalid;
	}
}

void app_frame::free_graphics_resources(const bool items_only, const bool offscreen_only)
{
	if (!items_only)
	{
		const auto d = _state._display;

		if (d)
		{
			if (d->_selected_texture1) d->_selected_texture1->free_graphics_resources();
			if (d->_selected_texture2) d->_selected_texture2->free_graphics_resources();

			// The audio visualizer vertices belong to the device being torn down. They are only
			// ever rebuilt when null, so leaving the stale buffer here leaves the visualizer blank
			// for the rest of the session after a device loss or a hardware/software downgrade.
			d->_audio_verts.reset();
			d->_other_audio_verts.reset();
			// So do the SID monitor's, which it makes again when it next draws.
			d->_sid_motion.reset();
			d->_other_sid_motion.reset();
			d->_tracker_motion.reset();

			if (d->_session)
			{
				_player->close(d->_session, {});
			}
		}

		// Nothing above kept these reachable, so they would otherwise hold full-size images and their
		// textures past the device, theme or DPI change that just dropped everything on screen.
		_state.release_retained_textures();

		const view_element_event e{view_element_event_type::free_graphics_resources, nullptr};
		element_broadcast(e);
	}

	const auto logical_bounds = _view_items->calc_logical_items_bounds();
	const auto expanded_logical_bounds = logical_bounds.inflate(0, logical_bounds.height());

	// The selection panel draws cover art from the displayed item's staged surface, and nothing
	// restages an item the listing has scrolled past, so the two items a panel can be showing keep
	// theirs. A full release still takes them: the texture belongs to the device that is going, and
	// the restage below puts the surfaces back.
	const auto displayed = _state._display;
	const auto displayed1 = displayed ? displayed->_item1 : nullptr;
	const auto displayed2 = displayed ? displayed->_item2 : nullptr;

	for (const auto& i : _state.search_items().items())
	{
		if (offscreen_only && (i == displayed1 || i == displayed2)) continue;

		if (!offscreen_only || !i->bounds.intersects(expanded_logical_bounds))
		{
			i->clear_cached_surface();
		}
	}

	if (!offscreen_only && _view == _view_items.get())
	{
		_view_items->stage_visible_thumbnails();
	}

	if (_app_logo) _app_logo->free_graphics_resources();
}
