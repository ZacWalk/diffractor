// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's own tools over the window (app_mcp.h): where it is and what is selected, input acted out as a
// tutorial script's steps, tutorials played and filmed, recordings, and the task views' panels and reviews. The host
// (libdesktop/ui/agent.h) answers what any window answers - what it shows, its controls, commands, dialogs, menus and
// screenshots. Input that can change files needs -mcp-allow:write; pictures need capture.

#include "pch.h"

#include "app_mcp.h"
#include "files.h"
#include "model_db.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model.h"
#include "model_display.h"
#include "model_search.h"
#include "ui_dialog.h"
#include "view_list.h"
#include "app_command_line.h"
#include "app.h"

namespace
{
	constexpr std::string_view wait_property =
		R"("wait_s":{"type":"number","minimum":0,"maximum":600,"description":"How long to wait for the answer before replying with a job to wait on; 50 by default."})";

	constexpr std::string_view list_property =
		R"("list":{"type":"integer","minimum":0,"maximum":500,"description":"How many items to name; 20 by default"})";

	// A selection, a command's effect and a layout reach what the window reports on its next frame: what a tool reads
	// back once nothing is waiting for one.
	constexpr double caught_up_quiet_s = 0.05;
	constexpr double caught_up_timeout_s = 5.0;

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// What the window shows
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// A view with a panel of its own beside it, which task_state reads and task_set fills in.
	bool is_task_view(const view_type v)
	{
		switch (v)
		{
		case view_type::edit:
		case view_type::movie:
		case view_type::rename:
		case view_type::batch:
		case view_type::import:
		case view_type::sync:
		case view_type::locate:
		case view_type::tags:
		case view_type::options: return true;
		default: return false;
		}
	}

	std::vector<std::string> shown_paths(const app_frame& app, const size_t most)
	{
		std::vector<std::string> result;

		for (const auto& group : app._state.groups())
		{
			for (const auto& item : group->items())
			{
				if (result.size() >= most) return result;
				result.push_back(item->path().str());
			}
		}

		return result;
	}

	// The view, the search and the items shown, naming the first `listed` of them and of the selection, into an open
	// object.
	void write_view(core::json::writer& json, const app_frame& app, const size_t listed)
	{
		const auto& state = app._state;
		json.text("view", agent_view_name(state.view_mode())).boolean("full_screen", state.is_full_screen);
		json.boolean("task", is_task_view(state.view_mode()));
		json.text("search", state.search().text()).boolean("opening", state.is_opening());
		json.integer("found", static_cast<int64_t>(state.search_items().size()));
		json.integer("shown", static_cast<int64_t>(state.display_items().size()));
		json.integer("groups", static_cast<int64_t>(state.groups().size()));
		json.integer("selected", static_cast<int64_t>(state.selected_count()));
		json.key("items").array();
		for (const auto& path : shown_paths(app, listed)) json.text(path);
		json.end_array();
		json.key("selection").array();
		size_t named = 0;

		for (const auto& item : state.selected_items().items())
		{
			if (named++ >= listed) break;
			json.text(item->path().str());
		}

		json.end_array();

		// The media shown: where it is and whether it plays, and docs/faces.md#8-searching: the parts of a video the faces
		// the search found it by are seen in, which its scrubber marks.
		const auto& display = state._display;
		if (display && display->is_one() && display->_item1 && display->_item1->file_type()->has_trait(file_traits::av))
		{
			json.key("media").object().number("position", std::round(display->media_pos() * 1000.0) / 1000.0);
			json.boolean("playing", display->is_playing_media()).key("found").array();
			for (const auto& s : df::face_spans_found(state.search(), display->_item1->path()))
				json.array().number(s.start / 1000.0).number(s.end / 1000.0).end_array();
			json.end_array().end_object();
		}

		// docs/design.md#another-screen: the window's zoom of a photo and the other screen's, apart, and its Close.
		if (display && display->can_zoom())
		{
			json.key("zoom").object().integer("percent", display->zoom_scale_percent());
			json.boolean("magnified", display->zoom())
				.boolean("frames_other_screen", !display->other_shown_source().is_empty());
			json.end_object();
		}

		if (app.other_screen_shown())
		{
			json.key("other_screen").object().boolean("shown", true);
			if (display && display->other_screen_zooms())
			{
				json.integer("zoom_percent",
				             core::round(display->other_zoom_state().effective_scale(display->other_zoom_fit_scale()) *
				                         100.0));
				json.boolean("magnified", display->other_zoom_magnified());
				json.boolean("frames_window", !display->window_shown_source().is_empty());
			}
			json.number("close", std::round(app.other_screen_close_alpha() * 100.0) / 100.0);
			if (const auto at = app.other_screen_close_at())
			{
				json.key("close_at").array().number(std::round(at->X * 1000.0) / 1000.0);
				json.number(std::round(at->Y * 1000.0) / 1000.0).end_array();
			}
			json.end_object();
		}
	}

	std::string view_text(const app_frame& app, const size_t listed)
	{
		const auto& state = app._state;
		auto text = std::format("{} view{}, '{}': {} items shown, {} selected{}", agent_view_name(state.view_mode()),
		                        state.is_full_screen ? " (full screen)" : "", state.search().text(),
		                        state.display_items().size(), state.selected_count(),
		                        state.is_opening() ? " - still loading" : "");
		if (is_task_view(state.view_mode())) text += " - a task: task_state reads its panel and review";
		for (const auto& path : shown_paths(app, listed)) text += "\n  " + path;
		return text;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Where the window is, and what is selected
	///////////////////////////////////////////////////////////////////////////////////////////////////

	void add_navigate(ui::agent_host& host, app_frame& app)
	{
		core::mcp::tool t;
		t.name = "navigate";
		t.title = "Open a folder or a search";
		t.description = "Shows a folder or a search in the window, as typing it in the address box does - a folder's "
						"full path, one ending in ** for its subfolders too, or a search (help with topic search) - "
						"and answers once it has loaded, with how many items it shows and the first of them.";
		t.input_schema = std::format(
			R"({{"type":"object","properties":{{"to":{{"type":"string","description":"A folder's full path, or a search"}},{},{}}},"required":["to"],"additionalProperties":false}})",
			list_property, wait_property);
		t.annotations.read_only = true;
		t.handler = [&host, &app](const core::mcp::call_ptr& call)
		{
			const auto to = call->text("to");
			const auto listed = static_cast<size_t>(call->number("list").value_or(20));

			if (core::trim(to).empty())
			{
				call->finish(core::mcp::tool_result::error("Say where: a folder's full path, or a search"));
				return;
			}

			if (host.refused_while_modal(call)) return;

			app._state.open(&app.body(), std::string_view(to));

			host.answer_when(call, "navigate",
			                 [&app] { return !app._state.is_opening() && app._item_index.searching == 0; }, 0.3,
			                 ui::agent_host::wait_seconds(*call), true, [&app, listed](const bool settled)
			{
				core::json::writer json;
				json.object();
				write_view(json, app, listed);
				json.boolean("settled", settled).end_object();
				return core::mcp::structured_result(view_text(app, listed), json.str());
			});
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	void add_select(ui::agent_host& host, app_frame& app)
	{
		core::mcp::tool t;
		t.name = "select";
		t.title = "Select items";
		t.description = "Selects items the window shows, by file name or full path - in place of the selection, or "
						"added to it - or all of them, none, or the inverse. What is selected is what commands act on.";
		t.input_schema =
			R"({"type":"object","properties":{"names":{"type":"array","items":{"type":"string"},"description":"File names, as the window shows them, or full paths, which tell apart files of one name in different folders"},"add":{"type":"boolean","description":"Add to the selection rather than replace it"},"all":{"type":"boolean"},"none":{"type":"boolean"},"invert":{"type":"boolean"}},"additionalProperties":false})";
		t.annotations.read_only = true;
		t.handler = [&host, &app](const core::mcp::call_ptr& call)
		{
			auto& state = app._state;
			auto* const view = &app.body();
			std::vector<std::string> missing;

			if (host.refused_while_modal(call)) return;

			if (call->flag("all", false))
			{
				state.select_all(view);
			}
			else if (call->flag("none", false))
			{
				state.select_nothing(view);
			}
			else if (call->flag("invert", false))
			{
				state.select_inverse(view);
			}
			else
			{
				const auto names = call->texts("names");

				if (names.empty())
				{
					call->finish(
						core::mcp::tool_result::error("Name the items to select, or ask for all, none or invert"));
					return;
				}

				auto replace = !call->flag("add", false);
				std::set<std::string> seen;

				for (const auto& name : names)
				{
					if (!seen.insert(name).second) continue;

					// A full path names one item where a name alone can name several in a search across folders.
					const auto item = core::is_path(name) ? state.find_displayed_item_by_path(core::file_path(name))
					                                      : state.find_displayed_item_by_name(name);

					if (!item)
					{
						missing.push_back(name);
					}
					// Asked of the item, not of selected_items(), which catches up only as the view next updates:
					// selecting the first name has just deselected the rest the list still holds, and each after
					// the first is added by toggling it.
					else if (replace || !item->is_selected())
					{
						state.select(view, item, !replace, false, false);
						replace = false;
					}
				}
			}

			host.answer_when(call, "select", [&app] { return agent_window_caught_up(app); }, caught_up_quiet_s,
			                 caught_up_timeout_s, false, [&app, missing](bool)
			{
				const auto& state = app._state;
				core::json::writer json;
				json.object();
				write_view(json, app, 50);
				json.key("not_shown").array();
				for (const auto& name : missing) json.text(name);
				json.end_array().end_object();

				auto text = std::format("{} selected", state.selected_count());
				if (!missing.empty())
					text += std::format("; not shown in the window: {}", core::combine(missing, ", ", false));
				return core::mcp::structured_result(std::move(text), json.str(),
				                                    state.selected_count() == 0 && !missing.empty());
			});
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Input and tutorials
	///////////////////////////////////////////////////////////////////////////////////////////////////

	core::mcp::tool_result player_answer(const app_frame& app, const tutorial_outcome& outcome,
	                                     const ui::agent_job& job)
	{
		core::json::writer json;
		json.object().boolean("ok", outcome.ok).text("summary", outcome.summary).integer("missed", outcome.missed);
		if (!outcome.movie.is_empty()) json.text("movie", outcome.movie.str());
		if (!outcome.markers.is_empty()) json.text("markers", outcome.markers.str());
		if (outcome.film_seconds > 0.0) json.number("film_seconds", outcome.film_seconds);
		json.key("beats").array();
		for (const auto& [id, at] : outcome.beats) json.object().text("id", id).number("at_s", at).end_object();
		json.end_array();
		write_view(json, app, 0);
		json.end_object();

		auto text = std::format("{}\n{}", outcome.summary, view_text(app, 0));
		if (const auto said = job.all_output(); !said.empty()) text += "\n\n" + said;
		return core::mcp::structured_result(std::move(text), json.str(), !outcome.ok);
	}

	// Acts the steps out as the call's job, a step at a time from the frame tick. Steps alone cannot see past a dialog,
	// so a call acting them out is answered once one shows; a tutorial's player waits for a dialog to close itself,
	// and says so.
	void play(ui::agent_host& host, app_frame& app, const core::mcp::call_ptr& call, const std::string_view tool,
	          tutorial_options options)
	{

		const auto job = host.start_job(tool);
		const auto interruptible = options.steps_only;
		// A step reaches the commands command_run does, and is held to the same tiers.
		options.refusal = [&host, &app](const commands id)
		{
			return host.command_refusal(agent_command_of(app, id));
		};
		options.said = [job](const std::string_view line)
		{
			job->output(line);
			// As progress too, which a client that asked for it hears as each beat starts.
			job->progress(-1.0, line);
		};
		options.finished = [&app, job](const tutorial_outcome& outcome)
		{
			job->complete(player_answer(app, outcome, *job));
		};
		app._tutorial = std::make_unique<tutorial_player>(app, std::move(options));
		job->on_cancel([&app]
		{
			if (app._tutorial) app._tutorial->cancel();
		});
		host.wait(call, job, ui::agent_host::wait_seconds(*call), interruptible);
	}

	bool refused_while_acting(const app_frame& app, const core::mcp::call_ptr& call)
	{
		if (!app._tutorial) return false;
		call->finish(
			core::mcp::tool_result::error("Steps are being acted out already: wait for their job, or job_cancel it"));
		return true;
	}

	void add_ui_input(ui::agent_host& host, app_frame& app)
	{
		core::mcp::tool t;
		t.name = "ui_input";
		t.title = "Act out input";
		t.description =
			"Acts out steps in the window as a user would - pointing, clicking, dragging, the wheel, typing, keys "
			"and commands - one step a line, in the language of a tutorial script's scene (help with topic dft): "
			"point tile 'IMG_1.jpg', double-click, right-click, drag at 0.5 0.5, wheel down 3, key escape, type "
			"'beach', text 'a caption', command view_fullscreen. The pointer and keys are given to the window as "
			"its own input, so they reach what a user's would - a control, a toolbar's button, a link, the view - "
			"and the drawn pointer shows where, in a recording too; the user's own pointer and keyboard are not "
			"used. Each call starts with the pointer hidden, so a click follows a point in the same call. Answers "
			"once the steps are done, naming any that found nothing to act on; a dialog or menu that opens ends "
			"them, and ui_state shows it.";
		t.input_schema = std::format(
			R"({{"type":"object","properties":{{"steps":{{"type":"string","description":"One step a line"}},{}}},"required":["steps"],"additionalProperties":false}})",
			wait_property);
		t.annotations.destructive = true;
		t.handler = [&host, &app](const core::mcp::call_ptr& call)
		{
			if (host.refused_while_modal(call) || refused_while_acting(app, call)) return;

			tutorial_options options;
			options.text = call->text("steps");
			options.steps_only = true;
			play(host, app, call, "ui_input", std::move(options));
		};
		host.add(std::move(t), ui::agent_tier::write, true);
	}

	void add_tutorial_run(ui::agent_host& host, app_frame& app)
	{
		core::mcp::tool t;
		t.name = "tutorial_run";
		t.title = "Play a tutorial script";
		t.description = "Plays a tutorial script (.dft) in the window - its scene, then each beat acted out while its "
						"narration would be spoken, timed by the narration's .timing files where they are - given as "
						"the script's full path, or its text. With record, films the window to that MP4 and writes "
						"where each beat starts beside it (<movie>.markers.txt), for the narration to be laid under; "
						"without, it rehearses. Recording needs the window on the desktop (-mcp-ui:visible). help with "
						"topic dft has the language.";
		t.input_schema = std::format(
			R"({{"type":"object","properties":{{"script":{{"type":"string","description":"The .dft script's full path"}},"text":{{"type":"string","description":"The script itself, in place of a file"}},"record":{{"type":"string","description":"The full path of the MP4 to film it to"}},{}}},"additionalProperties":false}})",
			wait_property);
		t.annotations.destructive = true;
		t.handler = [&host, &app](const core::mcp::call_ptr& call)
		{
			const auto script = call->text("script");
			const auto text = call->text("text");
			const auto record = call->text("record");

			const auto refuse = [&call](std::string why)
			{
				call->finish(core::mcp::tool_result::error(std::move(why)));
			};

			if (!host.options().allow.write)
			{
				refuse("tutorial_run acts on the window as a user would, which can change files: it needs "
				       "-mcp-allow:write as well as capture");
				return;
			}

			if (script.empty() == text.empty()) return refuse("Give the script's full path, or its text: one of them");
			if (!script.empty() && !core::is_path(script))
				return refuse(std::format("Give the script's full path, not {}", script));

			if (!record.empty())
			{
				if (!core::is_path(record)) return refuse(std::format("Give the movie's full path, not {}", record));

				if (host.options().presence != ui::agent_presence::visible)
				{
					return refuse("A recording films the window as the screen shows it, so the window must be on the "
					              "desktop: start the session with -mcp-ui:visible, or leave out record to rehearse");
				}
			}

			if (app._recording) return refuse("The window is being recorded already: record_stop ends that first");
			if (host.refused_while_modal(call) || refused_while_acting(app, call)) return;

			tutorial_options options;
			if (!script.empty()) options.script = core::file_path(script);
			options.text = text;
			if (!record.empty()) options.record = core::file_path(record);
			play(host, app, call, "tutorial_run", std::move(options));
		};
		host.add(std::move(t), ui::agent_tier::capture, true);
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Task views
	///////////////////////////////////////////////////////////////////////////////////////////////////

	constexpr std::string_view task_commands = "tool_sync, tool_import, tool_locate, tool_tag, tool_rename, "
											   "tool_convert, tool_edit_metadata, tool_adjust_date, tool_edit, "
											   "tool_movie or options";

	constexpr std::string_view rows_properties =
		R"("contains":{"type":"string","description":"Only the review's rows with a cell holding this"},"column":{"type":"string","description":"The column contains looks in, by its heading; every column by default"},"offset":{"type":"integer","minimum":0,"description":"How many rows to pass over first, to read on"},"limit":{"type":"integer","minimum":0,"maximum":1000,"description":"How many rows to name; 20 by default"})";

	// The task's panel, read as a dialog is read.
	ui::agent_form panel_form(const ui::agent_host& host, const app_frame& app)
	{
		const auto* const panel = app.body().panel();
		if (!panel) return {};
		std::vector<ui::element*> roots;
		roots.reserve(panel->_controls.size());
		for (const auto& c : panel->_controls)
			if (c) roots.push_back(c.get());
		return host.read_form(roots);
	}

	// Which of a review's rows to name: those with a cell holding `contains` - in `column` where it names one - a page
	// of them.
	struct rows_wanted
	{
		std::string contains;
		std::string column;
		size_t offset = 0;
		size_t limit = 20;
	};

	rows_wanted rows_wanted_of(const core::mcp::call& call)
	{
		return {call.text("contains"), call.text("column"), static_cast<size_t>(call.number("offset").value_or(0)),
		        static_cast<size_t>(call.number("limit").value_or(20))};
	}

	std::string join_cells(const std::vector<std::string_view>& cells)
	{
		std::string result;

		for (const auto cell : cells)
		{
			if (!result.empty()) result += " | ";
			result += cell;
		}

		return result;
	}

	// The review of a task that is reviewed before it runs - or, after a run, what it did to each row - into an open
	// object, and as text.
	void write_review(core::json::writer& json, std::string& text, review_list& list, const rows_wanted& wanted)
	{
		const auto titles = list.column_titles();
		std::vector<int> columns;

		// A column without a heading holds only an arrow between the two that have one.
		for (auto c = 0; c < list.column_count(); ++c)
		{
			if (!titles[c].sv().empty()) columns.push_back(c);
		}

		std::vector<std::string_view> headings;
		headings.reserve(columns.size());
		for (const auto c : columns) headings.push_back(titles[c].sv());

		// The columns contains looks in: the one named, or all of them.
		auto searched = columns;

		if (!wanted.column.empty())
		{
			std::erase_if(searched, [&](const int c) { return core::icmp(titles[c].sv(), wanted.column) != 0; });
		}

		std::vector<const review_list::row_element*> matching;

		for (const auto& row : list._rows)
		{
			const auto matches = wanted.contains.empty() ? !searched.empty()
			                                             : std::ranges::any_of(searched, [&](const int c)
			{ return core::ifind(row->_text[c], wanted.contains) != std::string_view::npos; });

			if (matches) matching.push_back(row.get());
		}

		const auto first = std::min(wanted.offset, matching.size());
		const auto last = std::min(matching.size(), first + wanted.limit);

		json.key("review").object().key("columns").array();
		for (const auto heading : headings) json.text(heading);
		json.end_array();
		json.boolean("results", list.showing_results()).integer("rows", static_cast<int64_t>(list._rows.size()));
		json.integer("matching", static_cast<int64_t>(matching.size())).integer("offset", static_cast<int64_t>(first));
		json.boolean("more", last < matching.size()).key("items").array();

		for (auto i = first; i < last; ++i)
		{
			json.array();
			for (const auto c : columns) json.text(matching[i]->_text[c]);
			json.end_array();
		}

		json.end_array().end_object();

		if (list._rows.empty())
		{
			const auto empty = list.empty_message();
			text += "\nReview: nothing yet";
			if (!empty.sv().empty()) text += std::format(" - {}", empty.sv());
			return;
		}

		text += std::format("\n{}: {} rows", list.showing_results() ? "Results" : "Review", list._rows.size());

		if (searched.empty())
		{
			text += std::format("; there is no column '{}' - its columns are {}", wanted.column, join_cells(headings));
		}
		else if (!wanted.contains.empty() || !wanted.column.empty())
		{
			text += std::format(", {} with '{}'{}", matching.size(), wanted.contains,
			                    wanted.column.empty() ? ""s : std::format(" in {}", wanted.column));
		}

		if (first < last) text += std::format("; {} to {} ({}):", first + 1, last, join_cells(headings));

		for (auto i = first; i < last; ++i)
		{
			std::vector<std::string_view> cells;
			cells.reserve(columns.size());
			for (const auto c : columns) cells.emplace_back(matching[i]->_text[c]);
			text += "\n  " + join_cells(cells);
		}

		if (wanted.limit > 0 && last < matching.size())
		{
			text += std::format("\n  ... {} more: offset {} reads on", matching.size() - last, last);
		}
	}

	// The task view the window shows: its commands, status and progress, its panel's text, check boxes and fields,
	// and its review where it has one.
	core::mcp::tool_result task_answer(const ui::agent_host& host, app_frame& app, const rows_wanted& wanted)
	{
		const auto mode = app._state.view_mode();
		const auto view = app._view;
		core::json::writer json;
		json.object().text("view", agent_view_name(mode));

		if (!is_task_view(mode) || !view)
		{
			json.boolean("task", false).end_object();
			return core::mcp::structured_result(
				std::format("The window shows the {} view, which is no task: command_run opens one with {}.",
			                agent_view_name(mode), task_commands),
				json.str());
		}

		const auto progress = view->progress();
		const auto title = std::string(view->title());
		const auto status = std::string(view->status());
		json.boolean("task", true).text("title", title).text("status", status).boolean("running", progress.active);

		if (progress.active)
		{
			json.key("progress").object().integer("done", progress.position).integer("total", progress.total);
			json.end_object();
		}

		auto text = std::format("{} ({} view)", title, agent_view_name(mode));
		if (progress.active)
		{
			text += progress.total > 0 ? std::format(" - running, {} of {} done", progress.position, progress.total)
			                           : " - running"s;
		}
		if (!status.empty()) text += "\nStatus: " + status;

		app.update_button_state(false);
		const auto bars = view->bars();
		std::string command_text;
		json.key("commands").array();

		for (const auto* const entries : {&bars.bottom_leading, &bars.bottom})
		{
			for (const auto& entry : *entries)
			{
				const auto* const id = std::get_if<commands>(&entry);
				const auto command = id ? app.find_command(*id) : nullptr;
				if (!command || !command->visible) continue;

				const auto agent_command = agent_command_of(app, *id);
				const auto need = ui::agent_tier_name(agent_command.need);
				json.object().text("name", agent_command.name).text("text", ui::parse_mnemonic(command->text).text);
				json.boolean("enabled", command->enable);
				if (!command->enable && !command->disabled_reason.empty())
				{
					json.text("why_disabled", command->disabled_reason);
				}
				if (!need.empty()) json.text("needs", need);
				json.end_object();

				command_text += std::format(" {}{}{}", agent_command.name,
				                            need.empty() ? ""s : std::format(" [{}]", need),
				                            command->enable ? "" : " (disabled)");
			}
		}

		json.end_array();
		if (!command_text.empty()) text += "\nCommands:" + command_text;

		const auto form = panel_form(host, app);
		json.key("panel").object().key("text").array();
		for (const auto& t : form.titles) json.text(t);
		for (const auto& t : form.texts) json.text(t);
		json.end_array();
		form.write_checks_and_fields(json);
		json.end_object();

		text += "\nPanel:";
		for (const auto& t : form.titles) text += "\n  " + t;
		for (const auto& t : form.texts) text += "\n  " + t;
		text += form.checks_and_fields_text();

		if (auto* const list = dynamic_cast<review_list*>(view)) write_review(json, text, *list, wanted);

		json.end_object();
		return core::mcp::structured_result(std::move(text), json.str());
	}

	void add_task_state(ui::agent_host& host, app_frame& app)
	{
		core::mcp::tool t;
		t.name = "task_state";
		t.title = "What a task view shows";
		t.description = std::format(
			"The task view the window shows - Sync, Import, Locate, Tags, Rename, Convert, Metadata, Adjust Date, "
			"Edit, Movie or Options, which command_run opens with {}: its commands and whether each can run now, its "
			"status line and progress, its panel's text, check boxes and fields, which task_set fills in, and for a "
			"task reviewed before it runs, the review - each row as its columns show it, a page at a time and "
			"narrowed by contains - or after a run, what the run did to each row.",
			task_commands);
		t.input_schema = std::format(R"({{"type":"object","properties":{{{}}},"additionalProperties":false}})",
		                             rows_properties);
		t.annotations.read_only = true;
		t.annotations.idempotent = true;
		t.handler = [&host, &app](const core::mcp::call_ptr& call)
		{
			call->finish(task_answer(host, app, rows_wanted_of(*call)));
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	// Answers task_set's job with the task as it stands once the window has caught up with what was set. The keyboard
	// goes back to the view first, which closes any suggestions a field offered as it was typed into.
	void answer_task_set(ui::agent_host& host, app_frame& app, const ui::agent_job_ptr& job)
	{
		app.body().keyboard_to(keyboard_area::view, nullptr);

		host.when([&app] { return agent_window_caught_up(app); }, caught_up_quiet_s, caught_up_timeout_s,
		          [&host, &app, job](bool)
		{
			if (!job->is_done()) job->complete(task_answer(host, app, {.limit = 10}));
		});
	}

	// Fills the fields task_set names as the panel shows them now - when every check box that could show or enable one
	// has been set - then answers.
	void fill_task_fields(ui::agent_host& host, app_frame& app, const core::mcp::value& fields, const bool ticked,
	                      const ui::agent_job_ptr& job)
	{
		const auto now = panel_form(host, app);
		std::vector<std::string> problems;
		ui::agent_form_answer filled;
		filled.find_fields(now, fields, ui::agent_form_answer::field_need::enabled, problems);

		if (!problems.empty())
		{
			job->complete(core::mcp::tool_result::error(
				std::format("{}: {}.\nThe panel:{}",
			                ticked ? "The check boxes were set, but no field was filled" : "Nothing was changed",
			                core::combine(problems, "; ", false), now.checks_and_fields_text())));
			return;
		}

		filled.fill();
		answer_task_set(host, app, job);
	}

	void add_task_set(ui::agent_host& host, app_frame& app)
	{
		core::mcp::tool t;
		t.name = "task_set";
		t.title = "Fill in a task's panel";
		t.description =
			"Fills in the panel of the task view shown, as task_state shows it: sets check boxes and radio buttons "
			"by their text first, which can show or enable the fields under them, then fields by their label - a "
			"date as yyyy-mm-dd hh:mm:ss. Changes no files: the task's own commands run it, through command_run - "
			"analyzing needs nothing more, running needs -mcp-allow:write. Answers with the task as it then stands.";
		t.input_schema =
			R"({"type":"object","properties":{"checks":{"type":"object","additionalProperties":{"type":"boolean"},"description":"Check boxes and radio buttons, by their text"},"fields":{"type":"object","additionalProperties":{"type":"string"},"description":"Fields, by their label"}},"additionalProperties":false})";
		t.handler = [&host, &app](const core::mcp::call_ptr& call)
		{
			const auto refuse = [&call](std::string why)
			{
				call->finish(core::mcp::tool_result::error(std::move(why)));
			};

			if (!is_task_view(app._state.view_mode()))
			{
				return refuse(
					std::format("The window shows the {} view, which is no task: command_run opens one with {}",
				                agent_view_name(app._state.view_mode()), task_commands));
			}

			if (host.refused_while_modal(call)) return;

			if (app._view && app._view->progress().active)
			{
				return refuse("The task is running, and its panel takes no input until it ends: wait_until_idle waits "
				              "for it");
			}

			const auto* const checks = ui::agent_named_values(call->arguments(), "checks");
			const auto* const fields = ui::agent_named_values(call->arguments(), "fields");
			if (!checks && !fields) return refuse("Say what to set: check boxes, fields or both");

			const auto form = panel_form(host, app);
			std::vector<std::string> problems;
			ui::agent_form_answer answer;
			if (checks) answer.find_checks(form, *checks, problems);

			// A check box this call changes can show or enable the fields under it, so until it is set a field need
			// only be there - and where one changes, not even that.
			const auto changes_checks = answer.changes_checks();
			if (fields)
			{
				answer.find_fields(form, *fields,
				                   changes_checks ? ui::agent_form_answer::field_need::may_appear
				                                  : ui::agent_form_answer::field_need::present,
				                   problems);
			}

			if (!problems.empty())
			{
				return refuse(std::format("Nothing was changed: {}.\nThe panel:{}",
				                          core::combine(problems, "; ", false), form.checks_and_fields_text()));
			}

			answer.tick();
			const auto job = host.start_job("task_set");

			if (!fields)
			{
				answer_task_set(host, app, job);
			}
			else if (!changes_checks)
			{
				fill_task_fields(host, app, *fields, false, job);
			}
			else
			{
				// What a check box shows or enables takes input once the panel has been laid out again and its frame
				// has found its controls where they now are. The fields are filled after that, as a user types into a
				// field once it can be seen. The call is held for the arguments fields points into.
				app.invalidate_view(view_invalid::view_layout);
				host.when([&app] { return agent_window_caught_up(app); }, caught_up_quiet_s, caught_up_timeout_s,
				          [&host, &app, call, fields, job](bool)
				{
					if (job->is_done()) return;

					if (host.modal_ui_open() || !is_task_view(app._state.view_mode()))
					{
						job->complete(core::mcp::tool_result::error(
							"The check boxes were set, but the panel was gone before any field was filled: ui_state "
							"shows what is in front"));
						return;
					}

					fill_task_fields(host, app, *fields, true, job);
				});
			}

			// Long enough for the window to catch up with the check boxes, then with the fields.
			host.wait(call, job, 2.0 * caught_up_timeout_s + 1.0, false);
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Pictures
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// Capture makes new files; one saved over a file already there changes the user's files, which needs write.
	std::string replace_refusal(const ui::agent_host& host, const std::initializer_list<core::file_path> paths)
	{
		if (host.options().allow.write) return {};

		for (const auto& path : paths)
		{
			if (platform::exists(path))
				return std::format("{} is there already, and replacing it needs -mcp-allow:write", path.str());
		}

		return {};
	}

	// What a recording that ended by itself wrote, for record_stop to say.
	struct recording_notes
	{
		std::string ended;
	};

	void add_recording(ui::agent_host& host, app_frame& app)
	{
		const auto notes = std::make_shared<recording_notes>();

		core::mcp::tool start;
		start.name = "record_start";
		start.title = "Start recording the window";
		start.description = "Films the window to an MP4 at 30 frames a second, as the screen shows it - menus, bubbles "
							"and the pointer with it - until record_stop, or for seconds. record_mark names moments "
							"in it. Needs the window on the desktop: -mcp-ui:visible. While it records, the window is "
							"held above others unless present is false. On Linux it films the window's own pixels, so "
							"a menu or bubble is not in it and the window is not held.";
		start.input_schema =
			R"({"type":"object","properties":{"path":{"type":"string","description":"The full path of the MP4"},"seconds":{"type":"number","minimum":0},"pointer":{"type":"boolean","description":"Draw the system pointer; true by default"},"present":{"type":"boolean"}},"required":["path"],"additionalProperties":false})";
		start.handler = [&host, &app, notes](const core::mcp::call_ptr& call)
		{
			const auto path = call->text("path");
			const auto refuse = [&call](std::string why)
			{
				call->finish(core::mcp::tool_result::error(std::move(why)));
			};

			if (host.options().presence != ui::agent_presence::visible)
			{
				return refuse("A recording films the window as the screen shows it, so the window must be on the "
				              "desktop: start the session with -mcp-ui:visible");
			}

			if (app._tutorial) return refuse("Steps are being acted out, and a tutorial records itself");
			if (!core::is_path(path)) return refuse(std::format("Give the movie's full path, not {}", path));
			// A recording writes where its moments are named beside the movie as well.
			const core::file_path movie(path);
			if (auto why = replace_refusal(host, {movie, screen_recording_markers_path(movie)}); !why.empty())
				return refuse(std::move(why));

			screen_recording_request request;
			request.window = app._app_frame->handle();
			request.path = core::file_path(path);
			request.seconds = call->number("seconds").value_or(0.0);
			request.draw_pointer = call->flag("pointer", true);
			request.present_window = call->flag("present", true);

			notes->ended.clear();
			app._recording_ended = [notes](const std::string_view summary)
			{
				notes->ended = summary;
			};
			if (const auto why = app.start_recording(request); !why.empty())
				return refuse(std::format("Not recording: {}", why));

			call->finish(core::mcp::tool_result::text(
				std::format("Recording {}: record_mark names a moment in it, record_stop ends it", path)));
		};
		host.add(std::move(start), ui::agent_tier::capture, true);

		core::mcp::tool mark;
		mark.name = "record_mark";
		mark.title = "Name a moment in the recording";
		mark.description = "Names this moment of the recording. The names are written beside the movie, one "
						   "\"<seconds><TAB><name>\" a line, in <movie>.markers.txt, once it is finished.";
		mark.input_schema =
			R"({"type":"object","properties":{"name":{"type":"string","minLength":1}},"required":["name"],"additionalProperties":false})";
		mark.handler = [&app](const core::mcp::call_ptr& call)
		{
			if (!app._recording)
			{
				call->finish(core::mcp::tool_result::error("Nothing is being recorded"));
				return;
			}

			const auto name = call->text("name");
			app._recording->mark(name);
			call->finish(core::mcp::tool_result::text(std::format("{} at {:.2f} s", name, app._recording->elapsed())));
		};
		host.add(std::move(mark), ui::agent_tier::capture, true);

		core::mcp::tool stop;
		stop.name = "record_stop";
		stop.title = "Stop recording";
		stop.description = "Ends the recording and finishes its file: says what was written - its length and size - "
						   "or why nothing was.";
		stop.handler = [&app, notes](const core::mcp::call_ptr& call)
		{
			std::string summary;

			if (app._recording) summary = app.finish_recording();
			else if (!notes->ended.empty()) summary = "It had ended already: " + notes->ended;

			if (summary.empty())
			{
				call->finish(core::mcp::tool_result::error("Nothing is being recorded"));
				return;
			}

			notes->ended.clear();
			call->finish(core::mcp::tool_result::text(summary));
		};
		host.add(std::move(stop), ui::agent_tier::capture, true);
	}

#ifdef _DEBUG
	void add_debug_action(ui::agent_host& host, app_frame& app)
	{
		core::mcp::tool t;
		t.name = "debug_action";
		t.title = "Force a rare event";
		t.description = "Debug builds only: forces what is hard to reach by hand - reset-graphics (the graphics "
						"device lost and made again), new-version (the offer of an update shown), send-crash-report (a "
						"crash report made for a test file), crash (the process crashes, ending the session).";
		t.input_schema =
			R"({"type":"object","properties":{"action":{"type":"string","enum":["reset-graphics","new-version","send-crash-report","crash"]}},"required":["action"],"additionalProperties":false})";
		t.annotations.destructive = true;
		t.handler = [&app](const core::mcp::call_ptr& call)
		{
			const auto action = call->text("action");
			platform::run_ui([&app, action] { app.run_test_action(action); });
			call->finish(core::mcp::tool_result::text(std::format("{} is under way", action)));
		};
		host.add(std::move(t), ui::agent_tier::dev, true);
	}
#endif
}

void write_agent_view(core::json::writer& json, const app_frame& app, const size_t listed)
{
	write_view(json, app, listed);
}

std::string agent_view_text(const app_frame& app, const size_t listed)
{
	return view_text(app, listed);
}

void add_ui_tools(ui::agent_host& host, app_frame& app)
{
	add_navigate(host, app);
	add_select(host, app);
	add_task_state(host, app);
	add_task_set(host, app);
	add_ui_input(host, app);
	add_tutorial_run(host, app);
	add_recording(host, app);
#ifdef _DEBUG
	add_debug_action(host, app);
#endif
}
