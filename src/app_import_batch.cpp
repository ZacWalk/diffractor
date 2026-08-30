// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Imports a folder without the window (app_import_batch.h): the index's scan reads it, import_analysis plans it
// with Import's settings and the history of what earlier imports took, and import_copy does what the plan says, as
// Import's Run does. Where the window would ask before it ran - a file to be replaced - or would not run - Block run
// finding a name taken - nothing is copied, and the report says why. What is imported is added to the history. Reports
// what was imported and where to, what was left alone, and each failure with why. docs/design.md owns the rules.

#include "pch.h"
#include "app_import_batch.h"
#include "files.h"
#include "model_db.h"
#include "model_index.h"
#include "libdesktop/core/json_writer.h"

namespace
{
	// Past a screenful a list stops being feedback, so a longer one is counted rather than listed.
	constexpr size_t max_listed = 25;

	// A card's worth takes long enough to copy that silence would read as a hang.
	constexpr size_t copy_report_interval = 100;

	std::string counted(const size_t n, const std::string_view one, const std::string_view many)
	{
		return std::format("{} {}", n, n == 1 ? one : many);
	}

	// The system's words for a failure can run to several lines, where a report gives each failure one.
	std::string one_line(const std::string_view text)
	{
		std::string result;

		for (const auto part : core::split(text, false, [](const char c) { return c == '\r' || c == '\n'; }))
		{
			const auto trimmed = core::trim(part);
			if (trimmed.empty()) continue;
			if (!result.empty()) result += ' ';
			result += trimmed;
		}

		return result;
	}

	// What import_copy says as it goes: how far it has got, now and then, and why it stopped, where it did.
	class batch_status final : public df::status_i
	{
		const core::cancel_token& _cancel;
		const std::function<void(std::string_view)>& _print;
		const std::function<void(double)>& _progress;
		const size_t _total;
		const std::string_view _verb;
		size_t _done = 0;
		bool _failed = false;

	public:
		std::string stopped;

		batch_status(const core::cancel_token& cancel, const std::function<void(std::string_view)>& print,
		             const std::function<void(double)>& progress, const size_t total, const std::string_view verb) :
			_cancel(cancel), _print(print), _progress(progress), _total(total), _verb(verb)
		{
		}

		void start_item(std::string_view) override {}

		void end_item(std::string_view, const item_status status) override
		{
			// Every row of the plan ends, those it leaves alone as ignored: only those it imports are counted.
			if (status == item_status::ignore) return;
			if (status == item_status::fail) _failed = true;
			++_done;

			if (_progress) _progress(static_cast<double>(_done) / static_cast<double>(_total));
			if (_done % copy_report_interval == 0 && _done < _total)
				_print(std::format("  {:<10}{} of {}", _verb, _done, _total));
		}

		bool has_failures() const override { return _failed; }
		void abort(const std::string_view message) override { stopped = message; }
		void complete(std::string_view) override {}
		void show_errors() override {}
		void message(std::string_view, int64_t, int64_t) override {}
		void show_message(std::string_view) override {}
		bool is_canceled() const override { return _cancel.is_cancelled(); }
		void wait_for_complete() const override {}
	};
}

std::string_view collision_policy_name(const collision_policy policy)
{
	switch (policy)
	{
	case collision_policy::skip: return "skip";
	case collision_policy::auto_rename: return "auto_rename";
	case collision_policy::replace: return "replace";
	case collision_policy::block_run: break;
	}

	return "block_run";
}

std::optional<collision_policy> collision_policy_named(const std::string_view name)
{
	for (const auto policy : {collision_policy::skip, collision_policy::auto_rename, collision_policy::replace,
	                          collision_policy::block_run})
	{
		if (core::icmp(name, collision_policy_name(policy)) == 0) return policy;
	}

	return std::nullopt;
}

std::string describe_import_batch(const import_batch_report& report)
{
	if (!report.failure.empty()) return std::format("Nothing was imported: {}", report.failure);

	auto text = report.found == 0
	                ? std::format("{} holds nothing to import", report.source)
	                : std::format("{} {} of {} from {} into {}", report.move ? "Moved" : "Imported", report.imported,
	                              counted(report.found, "file", "files"), report.source, report.destination);

	// A folder whose files could not be listed fails by its path alone, and may hold what was not found.
	const auto is_folder = [](const auto& f)
	{
		return f.path.name().is_empty();
	};
	const auto unlisted = static_cast<size_t>(std::ranges::count_if(report.failures, is_folder));
	if (report.found == 0 && unlisted > 0) text = std::format("Found nothing to import in {}", report.source);

	std::vector<std::string> left;
	if (report.previously_imported > 0)
		left.emplace_back(std::format("{} imported before", counted(report.previously_imported, "was", "were")));
	if (report.exists > 0)
		left.emplace_back(std::format("{} at the destination already", counted(report.exists, "was", "were")));
	if (report.failures.size() > unlisted)
		left.emplace_back(std::format("{} failed", report.failures.size() - unlisted));
	if (unlisted > 0) left.emplace_back(std::format("{} could not be listed", counted(unlisted, "folder", "folders")));
	if (report.dates_not_set > 0)
	{
		left.emplace_back(
			std::format("the created date of {} could not be set", counted(report.dates_not_set, "file", "files")));
	}

	if (!left.empty()) text += ": " + core::combine(left, ", ", false);
	text += '.';

	for (size_t i = 0; i < report.folders.size() && i < max_listed; ++i)
		text += std::format("\n  {:<10}{}: {}", "into", report.folders[i].first, report.folders[i].second);
	if (report.folders.size() > max_listed)
		text += std::format("\n  {:<10}and {} more folders", "into", report.folders.size() - max_listed);

	for (size_t i = 0; i < report.failures.size() && i < max_listed; ++i)
		text += std::format("\n  {:<10}{}: {}", "failed", report.failures[i].path, report.failures[i].reason);
	if (report.failures.size() > max_listed)
		text += std::format("\n  {:<10}and {} more", "failed", report.failures.size() - max_listed);

	if (!report.stopped.empty()) text += std::format("\n  {:<10}{}", "stopped", report.stopped);
	if (!report.history_error.empty()) text += std::format("\n  {:<10}{}", "history", report.history_error);
	return text;
}

std::string format_import_batch_report(const import_batch_report& report)
{
	core::json::writer json;
	json.object().boolean("succeeded", report.succeeded);
	if (!report.failure.empty()) json.text("failure", report.failure);
	json.text("source", report.source.text().sv()).text("destination", report.destination.text().sv());
	json.text("structure", report.structure).boolean("move", report.move);
	json.text("collision", collision_policy_name(report.collision));
	json.integer("found", static_cast<int64_t>(report.found))
		.integer("imported", static_cast<int64_t>(report.imported));
	json.integer("previously_imported", static_cast<int64_t>(report.previously_imported));
	json.integer("exists", static_cast<int64_t>(report.exists));
	json.integer("failed", static_cast<int64_t>(report.failures.size()));
	if (report.dates_not_set > 0) json.integer("dates_not_set", static_cast<int64_t>(report.dates_not_set));
	if (!report.stopped.empty()) json.text("stopped", report.stopped);
	if (!report.history_error.empty()) json.text("history_error", report.history_error);

	json.key("folders").array();
	for (const auto& [folder, count] : report.folders)
		json.object().text("path", folder.text().sv()).integer("imported", static_cast<int64_t>(count)).end_object();
	json.end_array();

	json.key("failures").array();
	for (const auto& f : report.failures)
		json.object().text("path", f.path.str()).text("reason", f.reason).end_object();
	json.end_array();

	json.end_object();
	return json.str();
}

import_batch_report run_import_batch(index_state& index, const import_batch_options& options,
                                     const std::function<void(std::string_view)>& print,
                                     const core::cancel_token& cancel, const std::function<void(double)>& progress)
{
	load_file_types();

	auto import = options.import;
	if (!options.structure.empty()) import.dest_structure = options.structure;
	if (options.move) import.is_move = *options.move;
	if (options.collision) import.collision = *options.collision;

	import_batch_report report;
	report.structure = import.dest_structure;
	report.move = import.is_move;
	report.collision = import.collision;

	const auto finish = [&report, &print]
	{
		report.succeeded = report.failure.empty() && report.failures.empty() && report.history_error.empty();
		const auto text = describe_import_batch(report);
		for (const auto line : core::split(text, false, [](const char c) { return c == '\n'; })) print(line);
		return report;
	};

	const auto refuse = [&report, &finish](std::string why)
	{
		report.failure = std::move(why);
		return finish();
	};

	if (!core::is_path(options.source))
		return refuse(std::format("give the full path of the folder to import from, not {}", options.source));
	report.source = core::folder_path(options.source);

	if (!options.destination.empty())
	{
		if (!core::is_path(options.destination))
			return refuse(std::format("give the full path of the folder to import into, not {}", options.destination));
		import.dest_folder = core::folder_path(options.destination);
	}

	report.destination = import.dest_folder;

	if (!platform::exists(report.source)) return refuse(std::format("there is no folder {}", report.source));
	if (import.dest_folder.is_empty()) return refuse("Import has no destination folder: give destination"s);

	import_history history;
	item_import_set previous;
	auto unread = history.open(options.history);
	if (unread.empty()) unread = history.load(previous);

	if (!unread.empty())
	{
		return refuse(std::format("the import history in {} could not be read: {}", options.history, one_line(unread)));
	}

	print(std::format("import_files: {} {} into {}, in folders {}, collision={}", import.is_move ? "moving" : "copying",
	                  report.source, import.dest_folder, import.dest_structure,
	                  collision_policy_name(import.collision)));

	core::index_roots roots;
	roots.folders.emplace(report.source);
	import_analysis_result analysis;
	std::vector<core::folder_path> unlisted;

	try
	{
		const auto items = index.scan_items(roots, true, true, cancel, &unlisted);
		analysis = import_analysis(items, import, previous, cancel);
	}
	catch (const std::exception& e)
	{
		core::log(__FUNCTION__, e.what());
		return refuse(std::format("{} could not be read: {}", report.source, one_line(core::utf8_cast(e.what()))));
	}

	if (cancel.is_cancelled()) return refuse("cancelled before anything was imported"s);

	// A folder whose files cannot be listed - a card that cannot be read, a share that dropped, access refused - gives
	// nothing to import, which is not holding nothing: the source itself stops the import, and a folder in it fails.
	if (std::ranges::find(unlisted, report.source) != unlisted.end())
		return refuse(std::format("the files in {} could not be listed", report.source));

	for (const auto& folder : unlisted)
		report.failures.push_back({core::file_path(folder), "the files in it could not be listed"s});

	size_t to_import = 0;

	for (const auto& [folder, rows] : analysis)
	{
		for (const auto& row : rows)
		{
			++report.found;

			switch (row.action)
			{
			case import_action::import: ++to_import; break;
			case import_action::already_exists: ++report.exists; break;
			case import_action::already_imported: ++report.previously_imported; break;
			}
		}
	}

	print(std::format("  {:<10}{}: {} to import, {} imported before, {} at the destination already", "read",
	                  counted(report.found, "file", "files"), to_import, report.previously_imported, report.exists));

	// The window does not run Block run past a name the destination has taken, and asks before Replace writes over a
	// file. Nobody is here to answer, so nothing is copied.
	if (import.collision == collision_policy::block_run)
	{
		if (const auto taken = count_import_collisions(analysis); taken > 0)
		{
			return refuse(std::format("{} at the destination already, and Block run then imports nothing: give "
			                          "collision=skip, auto_rename or replace",
			                          counted(taken, "name is taken", "names are taken")));
		}
	}

	if (import.collision == collision_policy::replace)
	{
		if (const auto replaced = count_import_colliding_writes(analysis); replaced > 0)
		{
			return refuse(std::format(
				"{} would be replaced, which Import asks about first: replace {} with Import in the window, "
				"or give collision=skip or auto_rename",
				counted(replaced, "file at the destination", "files at the destination"),
				replaced == 1 ? "it" : "them"));
		}
	}

	if (to_import == 0) return finish();

	const auto status = std::make_shared<batch_status>(cancel, print, progress, to_import,
	                                                   import.is_move ? "moved"sv : "copied"sv);
	import_result copied;

	try
	{
		copied = import_copy(index, status, analysis, import, cancel);
	}
	catch (const std::exception& e)
	{
		// What it copied before it threw is not known, so none of it is recorded as imported: the next run offers it
		// again, and finds what arrived at the destination already.
		core::log(__FUNCTION__, e.what());
		status->stopped = core::utf8_cast(e.what());
	}

	report.imported = copied.created.size();
	report.dates_not_set = copied.dates_unset;
	report.stopped = one_line(status->stopped);
	report.created = copied.created;
	report.moved = copied.moved;

	std::map<core::folder_path, size_t, core::path_iless> arrived;
	for (const auto& path : copied.created) ++arrived[path.folder()];
	report.folders.assign(arrived.begin(), arrived.end());

	core::unique_paths failed;

	for (const auto& [path, why] : copied.failures)
	{
		failed.emplace(path);
		report.failures.push_back(
			{path, why.empty() ? "it changed after it was read, so it was left alone"s : one_line(why)});
	}

	// What the copying stopped before, or a cancel kept it from, was not imported either.
	const core::unique_paths done(copied.created.begin(), copied.created.end());
	const auto not_reached = !report.stopped.empty() ? report.stopped
	                         : cancel.is_cancelled() ? "cancelled before it was imported"s
	                                                 : "not imported"s;

	for (const auto& [folder, rows] : analysis)
	{
		for (const auto& row : rows)
		{
			if (row.action == import_action::import && !done.contains(row.destination) && !failed.contains(row.source))
				report.failures.push_back({row.source, not_reached});
		}
	}

	if (const auto unrecorded = history.add(copied.imports); !unrecorded.empty())
	{
		report.history_error = std::format("what was imported could not be added to the import history in {}, so the "
		                                   "next import may take it again: {}",
		                                   options.history, one_line(unrecorded));
	}

	return finish();
}
