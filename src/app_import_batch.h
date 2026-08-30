// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Importing a folder without the window, as Import's Analyze and Run would: read by the index's scan, planned
// by import_analysis and copied by import_copy, with Import's settings where the call gives none. Copies only what no
// import has taken before, by the history the window's Import keeps as well, and nothing where the window would ask.
// Reported as lines a person reads and as a report a tool returns. docs/design.md#guided-operations owns the rules; the
// import_files tool (app_mcp_tools.cpp) is how it is asked for.

#pragma once

#include "app_util.h"

class index_state;

struct import_batch_options
{
	// Import's settings, as its view would plan with them now (make_import_options).
	import_options import;
	// The folder imported from, with its subfolders.
	std::string source;
	// Each of these replaces Import's own where it is given.
	std::string destination;
	std::string structure;
	std::optional<bool> move;
	std::optional<collision_policy> collision;
	// The database the import history is kept in, which the window's Import reads and adds to as well.
	core::file_path history;
};

struct import_batch_report
{
	// The import as it was made: what the call gave, and Import's settings for the rest.
	core::folder_path source;
	core::folder_path destination;
	std::string structure;
	bool move = false;
	collision_policy collision = collision_policy::skip;

	// The files the source holds, and what became of them.
	size_t found = 0;
	size_t imported = 0;
	// Left alone: taken by an earlier import, or with a file of their name at the destination already.
	size_t previously_imported = 0;
	size_t exists = 0;
	// Imported, but without the created date asked for, which the file system refused.
	size_t dates_not_set = 0;
	// Each folder imported into, and how many files arrived in it.
	std::vector<std::pair<core::folder_path, size_t>> folders;

	struct failure
	{
		core::file_path path;
		std::string reason;
	};

	// Each file that was to be imported and was not, and each folder whose files could not be listed - by its path, a
	// folder's name left empty - and why.
	std::vector<failure> failures;
	// Why nothing was imported: no source or destination, a source whose files could not be listed, a history that
	// could not be read, or what the window would have asked about first.
	std::string failure;
	// Why the copying stopped before the end, where it did: a folder that could not be made, or a cancel.
	std::string stopped;
	// Why what was imported could not be added to the history, so that the next import would take it again.
	std::string history_error;
	// Where each imported file now is, and what a move took from where: the window's recent changes.
	std::vector<core::file_path> created;
	std::vector<std::pair<core::file_path, core::file_path>> moved;
	// Everything that was to be imported was, and is recorded as imported.
	bool succeeded = false;
};

// Reports each line to print as it goes, and how far the copying has got to progress, from 0 to 1. Stops at cancel,
// copying no more.
import_batch_report run_import_batch(index_state& index, const import_batch_options& options,
                                     const std::function<void(std::string_view)>& print,
                                     const core::cancel_token& cancel = {},
                                     const std::function<void(double)>& progress = {});

// The report in words: what was imported and where to, what was left alone and why, and each failure.
std::string describe_import_batch(const import_batch_report& report);
// The report as a JSON object, for a tool's structured result.
std::string format_import_batch_report(const import_batch_report& report);

// A collision policy as a tool names it - skip, auto_rename, replace or block_run - and the policy a name names.
std::string_view collision_policy_name(collision_policy policy);
std::optional<collision_policy> collision_policy_named(std::string_view name);
