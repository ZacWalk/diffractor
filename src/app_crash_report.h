// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Crash reports to diffractor.com. The one post both platforms' crashes go through - a Windows minidump from
// the process that crashed, a Linux report from the start after it - what a run tells its report of itself, and what a
// start does with the reports an earlier run left: the crash-loop protection each earns, and whether each is sent,
// dropped or kept for a run that may send it. docs/crash.md owns what a report holds.

#pragma once

#ifndef WINSTORE

class crash_files_db;

namespace df
{
	// What /crash is told of one crash: the lines that say which run it was and what it was doing, the release and
	// build that crashed, and the files that make up the report's crash.zip, each with the name it has there.
	struct crash_submission
	{
		std::string message;
		std::string version;
		std::string build;
		std::vector<std::pair<core::file_path, std::string>> files;
	};

	// Posts the crash as `crash.zip` under the subject `Diffractor CRASH report`. Answers the status the server
	// gave, or 0 where nothing was sent or the transfer failed. A zip that could not be made is not attached, and the
	// message still goes.
	int post_crash_report(const crash_submission& submission);

	// Test seam: takes the request in place of the network, and answers for the server. The zip is there to be read
	// for as long as the call lasts.
	extern std::function<platform::web_response(const platform::web_request&)> test_crash_post;

	// Whether this run may report to diffractor.com at all. A run with a profile of its own - a tutorial or a test -
	// reports nothing, for a fresh profile would count as a new install, and nor does an agent session that was not
	// started to reach the network.
	bool run_reports_to_diffractor();

	// What the run tells a crash report of itself - its release and build, platform, and whether it reports - kept
	// beside the report where the handler reads it, and set again once the run's settings are known.
	std::string crash_report_text();
	void keep_crash_report_text();

	// What a report's text says of the run that wrote it. A report with no text of Diffractor's - one from a crash
	// before the run set it - names no release, and reports as any run does.
	struct crashed_run
	{
		std::string release;
		std::string build;
		bool reports = true;
	};
	crashed_run read_crashed_run(std::string_view text);

	// Reports the earlier runs left, read. One that cannot be read is no report, and is removed.
	std::vector<platform::crash_report> read_pending_crash_reports();

	// Records the files the runs that wrote these reports had open when they crashed, so that no run scans them again
	// before a fix: what the thread that faulted had open, else all of it, and only for a report of this release line,
	// which is the one a fix has not reached. Answers how many were recorded. Before any work starts, since it is
	// the work that reads the list.
	size_t record_reported_crash_files(crash_files_db& files, const std::vector<platform::crash_report>& reports);

	// What a start does with a report. A report of a run that reported nothing is dropped, and so is one the user
	// does not want sent. A run that may not report keeps it for one that may, and so does one that is offline.
	enum class crash_report_fate
	{
		send,
		remove,
		keep
	};

	struct crash_report_policy
	{
		// run_reports_to_diffractor.
		bool run_may_report = false;
		// The user's setting, Send crash reports.
		bool user_allows = false;
		bool online = false;
	};

	crash_report_fate decide_crash_report_fate(const crashed_run& run, const crash_report_policy& policy);

	// Sends each report that is to be, removes each that is dropped once it is sent or dropped, and keeps the rest: a
	// report the server did not take - the transfer failed, or the server could not - is tried again at the next
	// start. Answers how many were sent. Makes network calls, so a worker runs it.
	size_t send_crash_reports(const std::vector<platform::crash_report>& reports, const crash_report_policy& policy);

	// The startup hand-off: collect_crash_reports gives the crash-loop protection each report earned, and holds the
	// reports with the policy the run decided; send_collected_crash_reports, later and on a worker, deals with them
	// - once, so a second call finds none - and answers how many were sent. A run that never gets as far as a
	// window leaves them for the next.
	void collect_crash_reports(crash_files_db& files, std::vector<platform::crash_report> reports,
	                           const crash_report_policy& policy);
	size_t send_collected_crash_reports();
}

#endif
