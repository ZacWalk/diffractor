// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's part in its crash reports, which libdesktop writes and sends (platform/crash_send.h): what a
// run tells its report of itself, the crash-loop protection a report a crashed run left earns, the hand-off that
// sends it once the window is up, and where reports go. docs/crash.md owns what a report holds.

#include "pch.h"

#ifndef WINSTORE

#include "app_crash_report.h"
#include "app_command_line.h"
#include "util_crash_files_db.h"
#include "util_zip.h"

#include <mutex>

namespace
{
	std::mutex collected_mutex;
	std::vector<platform::crash_report> collected_reports;
	platform::crash_report_policy collected_policy;
}

platform::crash_report_destination df::crash_report_destination()
{
	return {.host = "diffractor.com", .product = "Diffractor", .deflate = df::deflate_raw};
}

bool df::run_reports_to_diffractor()
{
	return command_line.profile_folder.empty() && !command_line.console_test &&
	       !(command_line.agent.session && !df::network_allowed);
}

std::string df::crash_report_text()
{
	// What a report says of this run, as calc_app_info's first lines say it, and the lines the next start reads back. The
	// configuration is NDEBUG's, which says it on every platform: _DEBUG is the Microsoft compiler's alone.
	const char* const config =
#ifdef NDEBUG
		"release";
#else
		"debug";
#endif

	auto text = platform::crash_run_text(s_app_version, g_app_build, run_reports_to_diffractor());
	text += std::format("\nVersion: {}\n", df::format_version(true));
	text += std::format("Windows: {} {}-bit {}\n", platform::OS(), sizeof(void*) * 8, config);
	text += std::format("Id: {}", core::to_hex(core::crc32c(platform::user_name()), false));
	return text;
}

void df::keep_crash_report_text()
{
	platform::set_crash_report_text(crash_report_text());
}

size_t df::record_reported_crash_files(crash_files_db& files, const std::vector<platform::crash_report>& reports)
{
	size_t recorded = 0;
	const auto current_release = crash_files_db::release_tag(s_app_version);

	for (const auto& report : reports)
	{
		// A fix ships in a release, so what an earlier release's crash had open is the new one's to try again; a report
		// that names no release was written before the run could say, and had no work.
		const auto run = platform::read_crashed_run(report.text);
		if (run.release.empty() || crash_files_db::release_tag(run.release) != current_release) continue;

		std::vector<crash_files_db::reported_open_file> open;

		for (const auto& item : report.work)
		{
			// The stage that had the file open, a tab, and the file (platform::add_crash_work's convention).
			const std::string_view text = item.text;
			const auto tab = text.find('\t');
			const auto path = tab == std::string_view::npos ? std::string_view{} : text.substr(tab + 1);
			if (core::is_path(path)) open.push_back({core::file_path(path), item.thread});
		}

		recorded += files.record_reported(open, report.thread);
	}

	return recorded;
}

void df::collect_crash_reports(crash_files_db& files, std::vector<platform::crash_report> reports,
                               const platform::crash_report_policy& policy)
{
	if (reports.empty()) return;

	const auto recorded = record_reported_crash_files(files, reports);
	core::log(__FUNCTION__, std::format("{} crash report(s) were left by earlier runs, and {} file(s) they had open "
	                                    "are skipped",
	                                    reports.size(), recorded));

	std::lock_guard lock(collected_mutex);
	collected_reports = std::move(reports);
	collected_policy = policy;
}

size_t df::send_collected_crash_reports()
{
	std::vector<platform::crash_report> reports;
	platform::crash_report_policy policy;

	{
		std::lock_guard lock(collected_mutex);
		reports = std::exchange(collected_reports, {});
		policy = collected_policy;
	}

	if (reports.empty()) return 0;

	// With the network replaced by a test's, it is there.
	policy.online = platform::test_crash_post || platform::is_online();
	return platform::send_crash_reports(reports, policy, crash_report_destination());
}

#endif
