// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What Diffractor tells libdesktop's agent host of itself (app_mcp.h): its name and guidance and help's topics,
// its window - made when a tool first needs it, with the index - what each command needs of the session, what keeps
// the window busy, what status and diagnostics add, what the window offers - its bars, the view's regions and parts,
// the strip - and what its own elements and dialogs are, and the picture types a screenshot is saved as beside PNG.

#include "pch.h"

#include "app_mcp.h"
#include "app_text.h"
#include "app_perf.h"
#include "files.h"
#include "model_db.h"
#include "model_index.h"
#include "model.h"
#include "ui_view.h"
#include "ui_dialog.h"
#include "ui_controls.h"
#include "app_command_line.h"
#include "app.h"

namespace
{
	constexpr std::string_view instructions =
		"Diffractor organizes the photos, videos and audio on the user's own disks; this session offers its tools. "
		"Start with status: what the session may do, where its window is, and how the index stands. The library "
		"and the window's tools make the window the first time one is called - out of sight unless the session was "
		"started with -mcp-ui:visible - and load the index, which wait_until_idle waits for. Paths are full paths. "
		"Long work answers with a job when it has not finished within wait_s seconds: job_wait waits on, "
		"job_cancel stops it. A dialog that shows or a menu that opens stops input and interrupts the call: "
		"ui_state shows it, dialog_respond answers a dialog and menu_respond chooses from a menu. ui_controls lists "
		"everything the window offers - its buttons, boxes, links and parts, the dialog in front, the open menu's "
		"rows - which ui_act works by id with the input a user gives; coverage says which commands have run and "
		"which controls have been used. The tasks - Sync, Import, Locate, Tags, Rename, Convert, "
		"Metadata, Adjust Date - open with command_run (tool_sync, tool_import and the like); task_set fills in "
		"their panel, their Analyze command plans the work, task_state reads the plan, and their Run command, which "
		"needs -mcp-allow:write, does it. location_suggest finds, for items taken without a place, the item with one "
		"taken nearest in time, which Locate proposes. import_files imports a folder as Import would, without the "
		"window, copying only what no import has taken before. help explains the search language, the .dfv movie and "
		".dft script formats, and what each -mcp-allow tier allows.";

	std::string search_help()
	{
		std::string scopes;

		for (const auto& s : prop::search_scopes())
		{
			if (s.scope == "any") continue;
			scopes += (scopes.empty() ? "" : ", ") + s.scope;
		}

		return std::format(
			"The search language is the address box's. Words, and \"quoted phrases\", match names and metadata; "
			"scope:value narrows a word to one property, as tag:holiday or camera:canon; @photo, @video, @audio "
			"and @commodore ask for a kind of file; @raw, @hdr, @animated, @transparent, @panorama, @wide, "
			"@portrait, @landscape, @square and @slowmo for how a picture or video was made; and @duplicates for "
			"the files the collection holds more than one copy "
			"of; a number or a date after < or > compares, as rating:>3 or created:>2019, and a date alone, as "
			"2019-07-13, asks for that day; original:christmas, original:\"christmas eve\", original:\"new year\" "
			"and original:easter (or original:\"orthodox easter\") ask for the items taken then in any year; ! or - "
			"before a term leaves out what it matches; * in a word stands for any run of characters, the word found "
			"wherever it would be without one; and, or and parentheses combine terms; with:<property> and "
			"without:<property> ask whether an item has one, as without:location. A full folder path searches that "
			"folder, and ending it with ** searches its subfolders too; - before a folder path leaves that folder "
			"out instead, with ** everything under it. search runs a query without changing the window, in order "
			"of path, of when each item was taken, or of its set of copies; navigate shows it there.\n\nScopes: {}",
			scopes);
	}

	constexpr std::string_view dfv_help =
		"A Movie project is a .dfv file: UTF-8 text, one item per line, in the order they play. "
		"# starts a comment line.\n"
		"  t <length> ['<text>']            a screen of text on black for <length> seconds\n"
		"  c <part> <file> ['<caption>'] [!<sound file>]   a clip of the file\n"
		"  s <part> <file> ['<caption>'] [!<sound file>]   the same, marked to be stabilized\n"
		"A part is <from>-<to> in seconds (83.5), minutes and seconds (1:23.5) or hours (1:01:23.5); "
		"either end may be left out, and - alone is the whole file. A photo shows for the part's length: "
		"-6 is six seconds. #<n> after a part plays tune n of a SID file. A file is a full path or one "
		"relative to the project's folder. 'single quotes' read \\n as a new line; \"double quotes\" take "
		"a path as it stands. !sound.wav plays that file in place of the clip's own sound. Check a "
		"project with movie_check, which names each line it cannot read, and make it with movie_render. "
		"docs/movie.md has the whole format.";

	constexpr std::string_view dft_help =
		"A tutorial script is a .dft file, one step a line; # starts a comment. Steps before the first say "
		"set the scene; say <id> '<narration>' starts a beat, whose steps run while it is spoken. "
		"ui_input's steps are a script's steps, with no say.\n"
		"  cue <name> | wait <seconds> | settle | hide | list | tooltips on|off\n"
		"  point <anchor> [<seconds>]   the drawn pointer glides there\n"
		"  click [ctrl] [shift] | double-click | right-click   on what the pointer is on\n"
		"  drag <anchor> [<seconds>]    pressed where the pointer is, let go at the anchor\n"
		"  wheel up|down [<notches>]    turned where the pointer is\n"
		"  type '<text>'                into the address box\n"
		"  text '<text>'                into whatever has the keyboard\n"
		"  key <key>                    ctrl+, shift+, alt+ before a letter, digit or enter, escape, space, "
		"tab, backspace, delete, insert, left, right, up, down, home, end, page-up, page-down, plus, minus, "
		"apps, f1 to f12\n"
		"  command <name>               a command, by the name command_list gives\n"
		"  open ['<folder or search>'] | select '<file name>' [ctrl]\n"
		"Anchors: address, sidebar, types, map, calendar, month <yyyy>-<mm>, items, preview, view, "
		"button <command>, tile '<file name>' [<x> <y>], at <x> <y>, presentation <x> <y> (on another screen) - x "
		"and y are fractions from the top "
		"left. The pointer and keys are given to the window as its own input, reaching what a user's "
		"would. A script cannot work a dialog or a menu: dialog_respond and menu_respond answer them.";

	constexpr std::string_view tiers_help =
		"A session reads by default. The client's configuration starts it with -mcp-allow: to allow more, "
		"comma-separated:\n"
		"  write    change files: movie_render, import_files, ui_input, ui_act, tutorial_run, and commands, dialog "
		"buttons and menu rows that change files\n"
		"  capture  pictures of the screen and of the user's media: screenshot, record_*, tutorial_run\n"
		"  network  work that reaches the network: update checks, crash reports, map tiles\n"
		"  dev      the developer's tools: run_tests, validate_translations, generate_docs, "
		"duplicate_report\n"
		"  launch   opening another program, a folder or a web page on the user's desktop: the help, a "
		"file's folder, a map, Open with. Without it, each is skipped and logged.\n"
		"-mcp-ui:offscreen or visible makes the window at once, out of sight or on the desktop; a "
		"recording needs it visible. -profile:<folder> keeps settings and the index apart from the user's, "
		"and -collection:<folder> makes one folder the whole collection. status says what this session "
		"was started with.";

	// A task that is analyzing or running.
	bool task_running(const app_frame& app)
	{
		return app._view && app._view->progress().active;
	}

	// A task whose review is still being worked out, which its run waits for.
	bool task_reviewing(const app_frame& app)
	{
		return app._view && app._view->reviewing();
	}

	struct command_rule
	{
		ui::agent_tier need = ui::agent_tier::read;
		std::string_view why;
	};

	// What a command needs of the session beyond reading: one that changes files, the clipboard or the system needs
	// write; one that opens another program, a folder or a web page on the user's desktop needs launch; one that ends
	// the session is not run. One that opens a menu needs nothing: what is chosen from it needs what its own command
	// needs.
	command_rule rule_of(const commands id)
	{
		using enum ui::agent_tier;
		constexpr std::string_view changes = "changes files, the clipboard or the system";
		constexpr std::string_view opens = "opens another program, a folder or a web page on the user's desktop";

		switch (id)
		{
		case commands::exit: return {refused, "ends the session: close the session's input instead"};
		case commands::tool_scan: return {refused, "works a scanner through the system's own windows"};
#ifndef DIFFRACTOR_PACKAGE_UPDATES
		case commands::info_new_version: return {refused, "installs another version of Diffractor"};
		case commands::info_check_for_updates: return {network, "asks diffractor.com for a newer version"};
#endif

		case commands::browse_open_containingfolder:
		case commands::browse_open_googlemap:
		case commands::browse_open_in_file_browser:
		case commands::options_help:
		case commands::tool_open_with:
		case commands::view_help: return {launch, opens};

		case commands::edit_copy:
		case commands::edit_copy_item_path:
		case commands::edit_cut:
		case commands::edit_item_save:
		case commands::edit_item_save_and_next:
		case commands::edit_item_save_and_prev:
		case commands::edit_item_save_as:
		case commands::edit_paste:
		case commands::import_run:
		case commands::label_approved:
		case commands::label_none:
		case commands::label_review:
		case commands::label_second:
		case commands::label_select:
		case commands::label_to_do:
		case commands::locate_run:
		case commands::locate_undo:
		case commands::print:
		case commands::rate_1:
		case commands::rate_2:
		case commands::rate_3:
		case commands::rate_4:
		case commands::rate_5:
		case commands::rate_none:
		case commands::rate_rejected:
		case commands::sync_run:
		case commands::tags_run:
		case commands::tags_undo:
		case commands::tool_burn:
		case commands::tool_copy_to_folder:
		case commands::tool_delete:
		case commands::tool_desktop_background:
		case commands::tool_edit_description:
		case commands::tool_eject:
		case commands::tool_file_properties:
		case commands::tool_move_to_folder:
		case commands::tool_movie_render:
		case commands::tool_movie_save:
		case commands::tool_new_folder:
		case commands::tool_rotate_anticlockwise:
		case commands::tool_rotate_clockwise:
		case commands::tool_rotate_reset:
		case commands::tool_run:
		case commands::tool_save_current_video_frame:
		case commands::tool_share: return {write, changes};

		// docs/faces.md#6-the-face-book: what the user tells Diffractor about faces is theirs, as their files are.
		case commands::face_confirm:
		case commands::face_hide:
		case commands::face_import:
		case commands::face_name:
		case commands::face_name_picture:
		case commands::face_not_a_face:
		case commands::face_reject:
		case commands::face_rename_person:
		case commands::face_undo_placement:
		case commands::face_show_again: return {write, "changes the user's face book"};
		case commands::face_delete:
		case commands::face_export:
		case commands::face_save_names: return {write, changes};

		default: return {};
		}
	}

	std::string_view area_name(const keyboard_area area)
	{
		switch (area)
		{
		case keyboard_area::sidebar: return "sidebar";
		case keyboard_area::listing: return "listing";
		case keyboard_area::media: return "media";
		case keyboard_area::panel: return "panel";
		case keyboard_area::view: break;
		}

		return "view";
	}
}

std::string_view agent_view_name(const view_type v)
{
	switch (v)
	{
	case view_type::items: return "items";
	case view_type::media: return "media";
	case view_type::edit: return "edit";
	case view_type::movie: return "movie";
	case view_type::rename: return "rename";
	case view_type::batch: return "batch";
	case view_type::import: return "import";
	case view_type::sync: return "sync";
	case view_type::locate: return "locate";
	case view_type::tags: return "tags";
	case view_type::explore: return "explore";
	case view_type::faces: return "faces";
	case view_type::options: return "options";
	case view_type::none: break;
	}
	return "none";
}

bool agent_window_caught_up(const app_frame& app)
{
	return app._invalids.load() == view_invalid::none && !task_reviewing(app);
}

std::vector<std::string> agent_window_busy(const app_frame& app)
{
	std::vector<std::string> busy;
	if (!app._window_started) return busy;
	const auto& index = app._item_index;
	if (!index.is_init_complete()) busy.emplace_back("loading the index");
	if (index.scanning_items != 0) busy.emplace_back("scanning");
	if (index.searching != 0) busy.emplace_back("searching");
	if (index.indexing != 0) busy.emplace_back("indexing");
	if (index.thumbnailing_items != 0) busy.emplace_back("making thumbnails");
	if (df::loading_media != 0) busy.emplace_back("loading media");
	if (app._invalids.load() != view_invalid::none) busy.emplace_back("updating the window");
	if (app._tutorial) busy.emplace_back("acting out steps");

	if (task_running(app))
	{
		const auto name = app._view->operation_name();
		busy.emplace_back(name.empty() ? "running the task"s : std::format("running {}", name));
	}

	if (task_reviewing(app)) busy.emplace_back("working out the review");
	return busy;
}

ui::agent_command agent_command_of(const app_frame& app, const commands id)
{
	const auto rule = rule_of(id);
	// Exit stays the watching user's way to close the window: the session's own tools refuse it.
	return {.name = std::string(command_name(id)),
	        .command = app.find_command(id),
	        .need = rule.need,
	        .why = std::string(rule.why),
	        .user_may_run = id == commands::exit};
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// What the host asks of Diffractor
///////////////////////////////////////////////////////////////////////////////////////////////////

core::mcp::server_info diffractor_agent::agent_info()
{
	return {.name = "Diffractor", .version = df::format_version(true), .instructions = std::string(instructions)};
}

ui::window_frame& diffractor_agent::agent_window()
{
	return _app._window_started ? _app.window() : ui::no_frame();
}

ui::frame_host* diffractor_agent::agent_window_host()
{
	return &_app;
}

bool diffractor_agent::make_agent_window(std::string& why)
{
	if (!_app.start_window(why)) return false;
	// The platform shows the windows init made; this one comes later, and out of sight, so it is shown here.
	_app.window().show(true);
	return true;
}

std::vector<std::pair<std::string, std::string>> diffractor_agent::agent_help()
{
	return {{"search", search_help()},
	        {"dfv", std::string(dfv_help)},
	        {"dft", std::string(dft_help)},
	        {"tiers", std::string(tiers_help)}};
}

std::vector<ui::agent_command> diffractor_agent::agent_commands()
{
	std::vector<ui::agent_command> result;
	if (_app._commands.empty()) return result;

	const auto& ids = all_commands();
	result.reserve(ids.size());

	for (const auto id : ids)
	{
		auto c = agent_command_of(_app, id);
		if (c.command) result.push_back(std::move(c));
	}

	return result;
}

void diffractor_agent::agent_open_menu(const ui::command_ptr& c)
{
	if (!c || !c->menu) return;
	auto& view = _app.body();
	const auto middle = view.frame().client_to_screen(view._view_bounds.center());
	_app.track_menu(view.frame(), recti(middle, sizei{}), c->menu());
}

std::vector<std::string> diffractor_agent::agent_busy()
{
	return agent_window_busy(_app);
}

bool diffractor_agent::agent_caught_up()
{
	return agent_window_caught_up(_app);
}

void diffractor_agent::agent_update()
{
	_app.update_button_state(false);
}

std::string diffractor_agent::agent_status(core::json::writer& json)
{
	const auto& index = _app._item_index;
	const auto started = _app._window_started;

	json.text("profile", command_line.profile_folder.empty() ? "the user's own" : command_line.profile_folder);
	json.text("cache_folder", app_cache_folder().text().sv());
	json.key("collection").array();
	for (const auto& folder : index_folders(setting.collection).folders) json.text(folder.text().sv());
	json.end_array();
	json.boolean("settings_saved", false);

	json.key("index").object();
	json.boolean("started", started);
	json.boolean("ready", started && index.is_init_complete());
	json.integer("items", static_cast<int64_t>(index.stats.index_item_count));
	json.integer("folders", static_cast<int64_t>(index.stats.index_folder_count));
	json.key("busy").array();
	for (const auto& b : agent_window_busy(_app)) json.text(b);
	json.end_array();
	json.end_object();

	if (!started) return "index not loaded until a tool needs it";
	return index.is_init_complete() ? std::format("index ready, {} items", index.stats.index_item_count)
	                                : "index loading"s;
}

void diffractor_agent::agent_window_status(core::json::writer& json)
{
	json.text("view", agent_view_name(_app._state.view_mode()));
	json.text("search", _app._state.search().text());
}

std::string diffractor_agent::agent_view(core::json::writer& json, const size_t listed)
{
	write_agent_view(json, _app, listed);
	json.boolean("acting", _app._tutorial != nullptr);
	if (_app._recording) json.key("recording").object().number("seconds", _app._recording->elapsed()).end_object();
	return agent_view_text(_app, listed);
}

std::vector<std::pair<std::string, std::string>> diffractor_agent::agent_facts()
{
	std::vector<std::pair<std::string, std::string>> result;
	for (const auto& [name, value] : calc_app_info(_app._item_index, true)) result.emplace_back(name, value);
	return result;
}

std::vector<std::pair<std::string, int64_t>> diffractor_agent::agent_counters()
{
	const auto& q = df::query_perf;
	const auto& f = df::file_perf;
	const auto& d = df::db_perf;
	const auto& th = df::thumbnail_perf;
	const auto count = [](const uint64_t n)
	{
		return static_cast<int64_t>(n);
	};

	return {
		{"queries", count(q.queries.load())},
		{"query_ms", count(q.query_us.load() / 1000)},
		{"query_max_ms", count(q.query_max_us.load() / 1000)},
		{"file_scans", count(f.scans.load())},
		{"file_loads", count(f.loads.load())},
		{"file_load_max_ms", count(f.load_max_us.load() / 1000)},
		{"decodes", count(f.decodes.load())},
		{"metadata_errors", count(f.metadata_errors.load())},
		{"db_items_written", count(d.items_written.load())},
		{"db_thumbs_written", count(d.thumbs_written.load())},
		{"thumbnail_plans", count(th.plans.load())},
		{"thumbnail_load_failures", count(th.load_failures.load())},
	};
}

void diffractor_agent::agent_targets(ui::agent_walk& walk)
{
	auto& app = _app;

	// The bars' controls, the boxes and the slider each called by what it is for.
	const auto walk_bar = [&app, &walk](const bar_frame& bar, const std::string_view scope)
	{
		if (!app._show_bars) return;
		const ui::agent_region region{.scope = std::string(scope), .frame = bar.frame().id()};

		for (auto* const c : bar._controls)
		{
			if (!c) continue;
			const auto* const name = c == app._search_edit.get()        ? "address"
			                         : c == app._filter_edit.get()      ? "filter"
			                         : c == app._item_size.get()        ? "item size"
			                         : c == app._face_filter_edit.get() ? "people filter"
			                         : c == app._face_size.get()        ? "face size"
			                                                            : "";
			walk.control(region, *c, name);
		}
	};

	walk_bar(app.title_bar(), "title");

	// The logo beside the title, which opens the help.
	if (app._show_bars && app._app_logo && !app._title_bounds.is_empty())
	{
		ui::agent_target logo;
		logo.kind = "link";
		logo.label = "logo";
		logo.bounds = app._title_bounds;
		logo.command = app.find_command(commands::view_help);
		walk.target({.scope = "title", .frame = app.title_bar().frame().id()}, std::move(logo));
	}

	{
		auto* const view = &app.body();
		for (auto& region : view->keyboard_regions())
		{
			const auto area = region.area;
			const ui::agent_region walked{.scope = std::string(area_name(area)),
			                              .frame = view->frame().id(),
			                              .visible = region.clip,
			                              .reveal = region.reveal,
			                              .focus = [view, area](ui::element& e, const int part, const recti bounds)
			{
				const keyboard_part focused{&e, part, bounds};
				view->keyboard_to(area, &focused);
			}};

			for (auto* const root : region.roots)
				if (root) walk.elements(walked, *root, region.offset);
		}

		if (!view->_view_bounds.is_empty())
		{
			ui::agent_target content;
			content.kind = "content";
			content.label = agent_view_name(app._state.view_mode());
			content.bounds = view->_view_bounds;
			content.focus = [&app]
			{
				app.focus_view();
			};
			walk.target({.scope = "view", .frame = view->frame().id()}, std::move(content));
		}

		if (view->_strip->is_visible() && !app.strip()._view_bounds.is_empty())
		{
			ui::agent_target strip;
			strip.kind = "content";
			strip.label = "strip";
			strip.bounds = app.strip()._view_bounds;
			walk.target({.scope = "strip", .frame = app.strip().frame().id()}, std::move(strip));
		}
	}

	walk_bar(app.status_bar(), "status");
}

bool diffractor_agent::agent_describe(const ui::element& e, ui::agent_element& description)
{
	auto known = true;

	if (const auto* const title = dynamic_cast<const ui::title_control*>(&e))
	{
		description.title = title->text();
	}
	else if (const auto* const title2 = dynamic_cast<const ui::title_control2*>(&e))
	{
		description.title = title2->title();
		description.text = title2->details();
	}
	else if (const auto* const busy = dynamic_cast<const ui::busy_control*>(&e))
	{
		description.text = busy->text();
	}
	else if (const auto* const labelled = dynamic_cast<const ui::labelled_element*>(&e))
	{
		description.label = labelled->label();
	}
	else if (const auto* const row = dynamic_cast<const ui::labelled_row*>(&e))
	{
		description.label = row->row_label();
	}
	else if (auto* const list = dynamic_cast<ui::results_list*>(const_cast<ui::element*>(&e)))
	{
		// A list a search fills - Copy to folder's folders, the people naming a face offers - each row chosen as a
		// click chooses it.
		for (const auto& r : list->_results)
		{
			if (!r) continue;
			const auto selected = list->_completes.selected() == r.get();
			platform::borrowed<ui::auto_complete_match> borrowed(r.get());
			description.rows.push_back({r->edit_text(), selected,
			                            list->_scope.guard([list, borrowed]
			{
				if (auto* const row = borrowed.get()) list->selected(row, ui::complete_strategy_t::select_type::click);
			})});
		}
	}
	else if (const auto* const link = dynamic_cast<const command_link_element*>(&e))
	{
		description.command = link->command();
	}
	else
	{
		known = false;
	}

	// The parts the keyboard steps through - the stars of a rating, a monitor's buttons - or none, for what is only
	// pointed into.
	if (const auto* const source = dynamic_cast<const keyboard_parts_source*>(&e))
	{
		description.parts = source->keyboard_parts();
		known = true;
	}

	return known;
}

std::vector<ui::agent_dialog> diffractor_agent::agent_dialogs()
{
	std::vector<ui::agent_dialog> result;

	for (const auto id : open_dialogs())
	{
		const auto* const d = find_dialog(id);
		if (!d) continue;

		ui::agent_dialog listed;
		listed.frame = id;
		listed.shows_work = d->_shows_work;
		// A dialog that reports work under way stops the work as its Cancel button does, while it is there.
		listed.cancel = [id]
		{
			const auto* const shown = find_dialog(id);
			if (!shown) return;
			if (const auto stop = shown->_close_cb) stop();
			else shown->close(true);
		};
		result.push_back(std::move(listed));
	}

	return result;
}

std::vector<std::string> diffractor_agent::agent_image_types()
{
	return {".jpg", ".jpeg", ".jpe", ".webp", ".jxl", ".avif"};
}

std::vector<uint8_t> diffractor_agent::agent_encode(const core::const_surface_ptr& image,
                                                    const std::string_view extension)
{
	files ff;
	const auto encoded = ff.surface_to_image(image, libfiles::metadata_blocks{}, file_encode_params{},
	                                         extension_to_format(extension));
	if (!encoded) return {};
	const auto& data = encoded->data();
	return {data.begin(), data.end()};
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Diffractor's own tools
///////////////////////////////////////////////////////////////////////////////////////////////////

void add_diffractor_tools(ui::agent_host& host, app_frame& app)
{
	add_engine_tools(host, app);
	add_library_tools(host, app);
	add_ui_tools(host, app);
	add_face_tools(host, app);
}
