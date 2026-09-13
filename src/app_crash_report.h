// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's part in its crash reports, which libdesktop writes and sends (platform/crash_send.h): what a
// run tells its report of itself, the crash-loop protection a report a crashed run left earns, the hand-off that
// sends it once the window is up, and where reports go. docs/crash.md owns what a report holds.

#pragma once

#ifndef WINSTORE

class crash_files_db;

namespace df
{
	// Where Diffractor's crash reports go, and how its zip is compressed.
	platform::crash_report_destination crash_report_destination();

	// Whether this run may report to diffractor.com at all. A run with a profile of its own - a tutorial or a test -
	// reports nothing, for a fresh profile would count as a new install, and nor does the self-test (/test), whose
	// crashes are the developer's to see, or an agent session that was not started to reach the network.
	bool run_reports_to_diffractor();

	// What the run tells a crash report of itself - its release and build, platform, and whether it reports - kept
	// beside the report where the handler reads it, and set again once the run's settings are known.
	std::string crash_report_text();
	void keep_crash_report_text();

	// Records the files the runs that wrote these reports had open when they crashed, so that no run scans them again
	// before a fix: what the thread that faulted had open, else all of it, and only for a report of this release line,
	// which is the one a fix has not reached. Answers how many were recorded. Before any work starts, since it is
	// the work that reads the list.
	size_t record_reported_crash_files(crash_files_db& files, const std::vector<platform::crash_report>& reports);

	// The startup hand-off: collect_crash_reports gives the crash-loop protection each report earned, and holds the
	// reports with the policy the run decided; send_collected_crash_reports, later and on a worker, deals with them
	// (platform::send_crash_reports) - once, so a second call finds none - and answers how many were sent. A run that
	// never gets as far as a window leaves them for the next.
	void collect_crash_reports(crash_files_db& files, std::vector<platform::crash_report> reports,
	                           const platform::crash_report_policy& policy);
	size_t send_collected_crash_reports();
}

#endif
