// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Crash-loop protection. Records which media files were open when the process faulted - by the process
// itself, or where its crash is reported by the next start, from the report it left - so the next launch does not
// scan them again, and keeps that list bounded, attributed and recoverable.

#pragma once
#include <fstream>

class crash_files_db
{
	struct open_file
	{
		core::file_path path;
		std::string_view context;
		uint32_t thread_id = 0;
		// The piece of the crash report's work that stands for this file, ended with it.
		platform::crash_work_id work = 0;
	};

	using open_file_id = uint64_t;
	using open_file_map = core::hash_map<open_file_id, open_file>;
	using path_set = core::hash_set<core::file_path, core::ihash, core::ieq>;

	// The list only has to survive until the next launch, so a small ceiling is enough to stop a
	// repeating crash from growing the file without bound. Lines left by other releases count toward
	// it, because they are still occupying the file.
	static constexpr size_t max_entries = 512;

	core::file_path _crash_files_path;
	std::string _release_tag;
	// Whether the files open are also kept where a crash report reads them, for a process whose crash is reported
	// by the next start rather than in process: only the process's own list does, which is not a test's.
	bool _publish_open_files = false;

	path_set _crash_files;
	size_t _lines_on_disk = 0;

	open_file_map _open_files;
	open_file_id _next_open_file_id = 1;
	core::mutex _mtx;

	// Each line is "<release>\t<path>". Only the running release's entries skip a file. A decoder fix
	// ships in an update, and without the tag a file blacklisted once would never be scanned again on
	// this install - a permanently missing thumbnail with nothing in the product to recover it.
	void load()
	{
		std::ifstream file(platform::to_stream_path(_crash_files_path));
		std::string line;

		while (_lines_on_disk < max_entries && std::getline(file, line))
		{
			++_lines_on_disk;

			const std::string_view entry(line);
			const auto tab = entry.find('\t');

			if (tab == std::string_view::npos) continue;
			if (entry.substr(0, tab) != _release_tag) continue;

			const auto path = entry.substr(tab + 1);
			if (!path.empty()) _crash_files.emplace(path);
		}
	}

public:
	// A file a run that has ended had open when it crashed, as the report it left names it, and the thread that had it.
	struct reported_open_file
	{
		core::file_path path;
		uint32_t thread_id = 0;
	};

	// Deliberately the release line and not the build or the point release. The build number changes
	// on every compile, so tagging with it retried every recorded file after almost any update and
	// handed the user the same crash again. Retrying once per release line is where a decoder fix
	// actually reaches them, and costs at most one repeat crash per file. 1.27.4 and 127.4 are one line,
	// tagged 127 as lists written by the two-part builds are.
	static std::string release_tag(const std::string_view app_version)
	{
		return core::to_string(df::app_version(app_version).line());
	}

	crash_files_db(const core::file_path path, const std::string_view release_tag,
	               const bool publish_open_files = false) :
		_crash_files_path(path), _release_tag(release_tag), _publish_open_files(publish_open_files)
	{
		try
		{
			load();
		}
		catch (const std::exception& e)
		{
			// Bounded fallback: an unreadable skip list only costs one repeated decoder crash, and
			// this is constructed during startup where a throw would take the whole launch with it.
			core::log(__FUNCTION__, e.what());
			_crash_files.clear();
			_lines_on_disk = 0;
		}
	}

	bool is_known_crash_file(const core::file_path path) const { return _crash_files.contains(path); }

	// A skipped file is silently left without metadata or a thumbnail, so the count is reported at
	// startup rather than left for the user to deduce.
	size_t skipped_file_count() const { return _crash_files.size(); }

	bool is_full() const { return _lines_on_disk >= max_entries; }

	open_file_id add_open(const core::file_path path, const std::string_view context)
	{
		// Where a crash report reads it, for a fatal signal cannot ask this list, whose lock the faulting thread may
		// hold. Made before the lock: nothing here may wait on it.
		const auto work = _publish_open_files && platform::crash_reporting()
		                      ? platform::add_crash_work(std::format("{}\t{}", context, path.str()))
		                      : 0;

		core::exclusive_lock lock(_mtx);
		const auto id = _next_open_file_id++;
		_open_files[id] = {path, context, core::current_thread_id(), work};
		return id;
	}

	void remove_open(const open_file_id id)
	{
		core::exclusive_lock lock(_mtx);
		const auto found = _open_files.find(id);
		if (found == _open_files.end()) return;

		platform::remove_crash_work(found->second.work);
		_open_files.erase(found);
	}

	// The following two readers run from the crash / application-recovery handler
	// (see app_frame::crash and recover_callback). They take _mtx only if it is free: a blocking
	// acquire would deadlock the handler if the crashing thread happened to hold the lock inside
	// add_open/remove_open, and iterating without it is undefined - a concurrent insert rehashes the
	// map and invalidates the iterator, which turns one crash into two and loses the protection this
	// list exists to provide. A refused lock costs one unrecorded crash, which is bounded and stated.
	void flush_open_files() const
	{
		if (is_full()) return;

		core::try_exclusive_lock lock(_mtx);

		if (!lock.locked())
		{
			core::log(__FUNCTION__, "open files busy - crash list not updated");
			return;
		}

		if (_open_files.empty()) return;

		// Several workers decode at once, so most open files are bystanders. Only the thread running
		// this handler faulted, so record what it had open and leave the rest scannable. The recovery
		// callback runs on its own thread and matches nothing, which falls back to recording them all.
		const auto faulting_thread = core::current_thread_id();
		const auto attributed = std::ranges::any_of(_open_files, [faulting_thread](const auto& i)
		{ return i.second.thread_id == faulting_thread; });

		auto room = max_entries - _lines_on_disk;
		std::string appended;

		path_set appended_paths;

		for (const auto& [id, open] : _open_files)
		{
			if (room == 0) break;
			if (attributed && open.thread_id != faulting_thread) continue;
			if (_crash_files.contains(open.path) || appended_paths.contains(open.path)) continue;

			core::log(__FUNCTION__, std::format("Add file type to crash list {}", open.path.extension()));
			appended += std::format("{}\t{}\n", _release_tag, open.path.str());
			appended_paths.emplace(open.path);
			--room;
		}

		if (appended.empty()) return;

		// Appended rather than rewritten: a second fault inside this handler must not be able to
		// truncate away the protection already earned by earlier crashes.
		std::ofstream file(platform::to_stream_path(_crash_files_path), std::ios_base::app);
		file << appended;

		// A read-only install folder makes this the difference between one crash and a crash on every
		// launch, so it is stated rather than left as an unexplained repeat.
		if (!file) core::log(__FUNCTION__, std::format("could not write {}", _crash_files_path.str()));
	}

	void log_open_files() const
	{
		core::try_exclusive_lock lock(_mtx);

		if (!lock.locked())
		{
			core::log(__FUNCTION__, "open files busy - not listed");
			return;
		}

		const auto faulting_thread = core::current_thread_id();

		for (const auto& [id, open] : _open_files)
		{
			// The report is uploaded, so the file is identified by what diagnoses the fault - its type
			// and the stage that had it open - rather than by name. The full path is recorded locally
			// in the crash-files list, which stays on the machine.
			core::log(__FUNCTION__, std::format("Open file {} in {}{}", open.path.extension(), open.context,
			                                    open.thread_id == faulting_thread ? " (faulting thread)" : ""));
		}
	}

	// Records what a run that has ended had open when it crashed, as the report it left names it: the files the
	// thread that faulted had open, or every one where it had none, as flush_open_files chooses. Unlike it this runs
	// in a process that goes on, so what it records is skipped from now on by this run as well as the next, and it
	// belongs before any work starts, which is what reads the list. Answers how many files it recorded.
	size_t record_reported(const std::vector<reported_open_file>& files, const uint32_t faulting_thread)
	{
		if (is_full()) return 0;

		const auto attributed = std::ranges::any_of(files, [faulting_thread](const auto& i)
		{ return i.thread_id == faulting_thread; });

		auto room = max_entries - _lines_on_disk;
		std::string appended;
		size_t recorded = 0;

		for (const auto& [path, thread_id] : files)
		{
			if (room == 0) break;
			if (attributed && thread_id != faulting_thread) continue;
			if (path.is_empty() || _crash_files.contains(path)) continue;

			core::log(__FUNCTION__, std::format("Add file type to crash list {}", path.extension()));
			appended += std::format("{}\t{}\n", _release_tag, path.str());
			_crash_files.emplace(path);
			--room;
			++recorded;
		}

		if (appended.empty()) return 0;

		// Appended, as flush_open_files does, so that a second crash cannot truncate away what earlier ones earned.
		std::ofstream file(platform::to_stream_path(_crash_files_path), std::ios_base::app);
		file << appended;

		// Skipped by this run all the same, but not on the disk for the next, which is stated.
		if (!file)
		{
			core::log(__FUNCTION__, std::format("could not write {}", _crash_files_path.str()));
			return recorded;
		}

		_lines_on_disk += recorded;
		return recorded;
	}
};

struct record_open_path
{
	crash_files_db& files_that_crash_diffractor_;
	uint64_t _id = 0;

	record_open_path(crash_files_db& files_that_crash_diffractor, const core::file_path path,
	                 const std::string_view context) : files_that_crash_diffractor_(files_that_crash_diffractor)
	{
		_id = files_that_crash_diffractor_.add_open(path, context);
	}

	~record_open_path() { files_that_crash_diffractor_.remove_open(_id); }
};

// Constructed on first use rather than as a global: the constructor resolves known folders and reads
// a file, and before main a throw there would end the process with no log and no message box.
crash_files_db& crash_files();

// Called from the crash handler and the shutdown path.
void flush_open_files_to_crash_files_list();
void log_open_files_to_crash_files_list();
