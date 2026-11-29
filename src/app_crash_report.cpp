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

#include "pch.h"

#ifndef WINSTORE

#include "app_crash_report.h"
#include "app_command_line.h"
#include "util_crash_files_db.h"
#include "util_zip.h"

#include <mutex>

std::function<platform::web_response(const platform::web_request&)> df::test_crash_post;

namespace
{
	std::mutex collected_mutex;
	std::vector<platform::crash_report> collected_reports;
	df::crash_report_policy collected_policy;

	// What the crashed run's log may be off by from the report's own times, which are whole seconds.
	constexpr int64_t log_time_slack = 5 * static_cast<int64_t>(core::date_t::intervals_per_second);

	// What the report's file is called in the zip, after the release, build and time of the crash: the name a Windows
	// crash's minidump has, with this where the `.dmp` is.
	constexpr std::string_view report_entry_extension = ".crash.txt";

	std::string_view or_unknown(const std::string_view text)
	{
		return text.empty() ? "unknown" : text;
	}

	// The context and the path of a piece of work, as crash_files_db names it: the stage that had a file open, a tab,
	// and the file.
	std::pair<std::string_view, std::string_view> split_work(const std::string_view text)
	{
		const auto tab = text.find('\t');
		if (tab == std::string_view::npos) return {text, {}};
		return {text.substr(0, tab), text.substr(tab + 1)};
	}

	// Where the crashed run's log is, when it is the file the restart rotated to diffractor.previous.log and nothing
	// has rotated it since. A run that started and ended between the crash and now would have written the file
	// after the crash; one that started after the crashed run began, and wrote it, would be the crashed run's own.
	std::optional<core::file_path> log_of_crashed_run(const platform::crash_report& report)
	{
		const auto path = platform::previous_log_path;
		if (path.is_empty() || !platform::exists(path) || report.started._i == 0 || report.time._i == 0) return {};

		const auto modified = static_cast<int64_t>(platform::file_attributes(path).modified);
		if (modified < static_cast<int64_t>(report.started._i) - log_time_slack ||
		    modified > static_cast<int64_t>(report.time._i) + log_time_slack)
			return {};

		return path;
	}

	// What the server is told, in the form the app info of a Windows crash takes: the run's own lines, then what the
	// report knows that a process that crashed in front of Windows would have said itself.
	std::string crash_message(const platform::crash_report& report)
	{
		auto message = report.text;
		if (!message.empty() && message.back() != '\n') message += '\n';

		message += std::format("Crash: {}", or_unknown(report.signal_name));
		if (!report.code_name.empty()) message += std::format(" ({})", report.code_name);
		if (report.code > 0) message += std::format(" at 0x{:x}", report.address);
		message += '\n';
		message += std::format("Thread: {}\n", report.thread_name.empty() ? "unnamed" : report.thread_name);

		if (report.started._i != 0 && report.time._i >= report.started._i)
		{
			message += std::format("Running: {} seconds\n",
			                       (report.time._i - report.started._i) / core::date_t::intervals_per_second);
		}

		message += std::format("Build id: {}\n", report.build_id.empty() ? "none" : report.build_id);
		message += "Reported: by the start after the crash\n";

		// As the log of a crash in process lists them: by type and stage, never by name, for the report is uploaded.
		for (const auto& item : report.work)
		{
			const auto [context, path] = split_work(item.text);
			const auto type = core::is_path(path) ? core::file_path(path).extension() : std::string_view{};
			message += std::format("Open file {} in {}{}\n", type, context,
			                       item.thread == report.thread ? " (faulting thread)" : "");
		}

		return message;
	}

	// Posts one report, the report as a person reads it standing in for the minidump a Windows crash sends.
	int post_report(const platform::crash_report& report, const df::crashed_run& run)
	{
		df::crash_submission submission;
		submission.message = crash_message(report);
		submission.version = or_unknown(run.release);
		submission.build = or_unknown(run.build);

		const auto date = report.time.date();
		const auto entry = std::format("Diffractor-{}-{}-{:04}{:02}{:02}-{:02}{:02}{:02}{}", submission.version,
		                               submission.build, date.year, date.month, date.day, date.hour, date.minute,
		                               date.second, report_entry_extension);

		// Written for the zip, and gone when it is made: the shareable text is the whole of what leaves the machine.
		const auto text_path = platform::temp_file(".txt");
		const core::scope_exit remove_text([&text_path]
		{
			if (platform::exists(text_path)) platform::delete_file(text_path);
		});

		const std::string_view text = report.shareable;
		if (platform::blob_save_to_file({reinterpret_cast<const uint8_t*>(text.data()), text.size()}, text_path))
			submission.files.emplace_back(text_path, entry);
		else core::log(__FUNCTION__, "the report could not be written to be sent");

		// The crashed run's own log goes as its log does from a crash in process. The run before it is not kept
		// anywhere once this one has started: this run's log has taken the name, and the crashed run's is its previous.
		if (const auto log = log_of_crashed_run(report)) submission.files.emplace_back(*log, "diffractor.log");
		else core::log(__FUNCTION__, "the log of the crashed run is gone, so it is not sent");

		return df::post_crash_report(submission);
	}
}

int df::post_crash_report(const crash_submission& submission)
{
	const auto crash_zip_path = platform::temp_file();
	df::zip_file zip;
	auto has_zip = false;

	if (zip.create(crash_zip_path))
	{
		for (const auto& [path, name] : submission.files) zip.add(path, name);

		// Only an archive that closed is one to send. Finishing the central directory can fail - a full disk, a short
		// write - and the partial file would reach the server as a corrupt upload while what it was meant to carry is
		// deleted by the caller.
		has_zip = zip.close();
	}

	platform::web_request req;
	req.verb = platform::web_request_verb::POST;
	req.path = "/crash";
	req.form_data.emplace_back("message", submission.message);
	req.form_data.emplace_back("version", platform::OS());
	req.form_data.emplace_back("diffractor", submission.version);
	req.form_data.emplace_back("build", submission.build);
	req.form_data.emplace_back("subject", "Diffractor CRASH report");
	req.form_data.emplace_back("submit", "Send Report");

	// temp_file() only reserves a name, so a failed zip would post a path that is not there.
	// The report itself still carries the app info, which is the part worth keeping.
	if (has_zip)
	{
		req.file_form_data_name = "ff";
		req.file_name = "crash.zip";
		req.file_path = crash_zip_path;
	}

	const auto response = test_crash_post ? test_crash_post(req)
	                                      : platform::send_request(platform::connect_to_host("diffractor.com"), req);

	if (platform::exists(crash_zip_path)) platform::delete_file(crash_zip_path);
	return response.status_code;
}

bool df::run_reports_to_diffractor()
{
	return command_line.profile_folder.empty() && !(command_line.agent.session && !df::network_allowed);
}

std::string df::crash_report_text()
{
	// What a crash in process would give calc_app_info's first lines, and the lines the next start reads back. The
	// configuration is NDEBUG's, which says it on every platform: _DEBUG is the Microsoft compiler's alone.
	const char* const config =
#ifdef NDEBUG
		"release";
#else
		"debug";
#endif

	std::string text;
	text += std::format("Release: {}\n", s_app_version);
	text += std::format("Build: {}\n", g_app_build);
	text += std::format("Reports: {}\n", run_reports_to_diffractor() ? "yes" : "no");
	text += std::format("Version: {}\n", df::format_version(true));
	text += std::format("Windows: {} {}-bit {}\n", platform::OS(), sizeof(void*) * 8, config);
	text += std::format("Id: {}", core::to_hex(core::crc32c(platform::user_name()), false));
	return text;
}

void df::keep_crash_report_text()
{
	platform::set_crash_report_text(crash_report_text());
}

df::crashed_run df::read_crashed_run(const std::string_view text)
{
	crashed_run run;

	for (size_t at = 0; at < text.size();)
	{
		const auto end = text.find('\n', at);
		const auto line = text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
		at = end == std::string_view::npos ? text.size() : end + 1;

		const auto colon = line.find(": ");
		if (colon == std::string_view::npos) continue;

		const auto key = line.substr(0, colon);
		const auto value = line.substr(colon + 2);

		if (key == "Release") run.release = value;
		else if (key == "Build") run.build = value;
		else if (key == "Reports") run.reports = value != "no";
	}

	return run;
}

std::vector<platform::crash_report> df::read_pending_crash_reports()
{
	std::vector<platform::crash_report> reports;

	for (const auto& path : platform::pending_crash_reports())
	{
		if (auto report = platform::read_crash_report(path))
		{
			reports.push_back(std::move(*report));
			continue;
		}

		// Nothing in it to send or to learn from, and it would be listed and logged at every start.
		platform::remove_crash_report(path);
	}

	return reports;
}

size_t df::record_reported_crash_files(crash_files_db& files, const std::vector<platform::crash_report>& reports)
{
	size_t recorded = 0;
	const auto current_release = crash_files_db::release_tag(s_app_version);

	for (const auto& report : reports)
	{
		// A fix ships in a release, so what an earlier release's crash had open is the new one's to try again; a report
		// that names no release was written before the run could say, and had no work.
		const auto run = read_crashed_run(report.text);
		if (run.release.empty() || crash_files_db::release_tag(run.release) != current_release) continue;

		std::vector<crash_files_db::reported_open_file> open;

		for (const auto& item : report.work)
		{
			const auto path = split_work(item.text).second;
			if (core::is_path(path)) open.push_back({core::file_path(path), item.thread});
		}

		recorded += files.record_reported(open, report.thread);
	}

	return recorded;
}

df::crash_report_fate df::decide_crash_report_fate(const crashed_run& run, const crash_report_policy& policy)
{
	// The run that crashed reported nothing - a profile of its own, or a session that was not to reach the network -
	// as Windows' reports none from it.
	if (!run.reports) return crash_report_fate::remove;

	// Said by this run, not by the user's choice: the settings of such a run are its own and say nothing of them.
	if (!policy.run_may_report) return crash_report_fate::keep;

	if (!policy.user_allows) return crash_report_fate::remove;
	return policy.online ? crash_report_fate::send : crash_report_fate::keep;
}

size_t df::send_crash_reports(const std::vector<platform::crash_report>& reports, const crash_report_policy& policy)
{
	size_t sent = 0;

	for (const auto& report : reports)
	{
		const auto run = read_crashed_run(report.text);
		const std::string_view name = report.path.name().sv();

		switch (decide_crash_report_fate(run, policy))
		{
		case crash_report_fate::keep:
			core::log(__FUNCTION__, std::format("crash report {} is kept for a run that can send it", name));
			break;

		case crash_report_fate::remove:
			core::log(__FUNCTION__,
			          std::format("crash report {} is not sent: {}", name,
			                      run.reports ? "the user has turned crash reports off" : "the run reported none"));
			platform::remove_crash_report(report.path);
			break;

		case crash_report_fate::send:
		{
			const auto status = post_report(report, run);

			// A server that answered has had its say, and a request it refused is no better the next time. What did
			// not reach it, or what it could not take, goes again at the next start.
			if (status >= 200 && status < 500)
			{
				const auto accepted = status < 300;
				core::log(__FUNCTION__,
				          std::format("crash report {} was {} ({})", name, accepted ? "sent" : "refused", status));
				platform::remove_crash_report(report.path);
				if (accepted) ++sent;
			}
			else
			{
				core::log(__FUNCTION__, std::format("crash report {} was not taken ({}), so it is kept", name, status));
			}

			break;
		}
		}
	}

	return sent;
}

void df::collect_crash_reports(crash_files_db& files, std::vector<platform::crash_report> reports,
                               const crash_report_policy& policy)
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
	crash_report_policy policy;

	{
		std::lock_guard lock(collected_mutex);
		reports = std::exchange(collected_reports, {});
		policy = collected_policy;
	}

	if (reports.empty()) return 0;

	// With the network replaced by a test's, it is there.
	policy.online = test_crash_post || platform::is_online();
	return send_crash_reports(reports, policy);
}

#endif
