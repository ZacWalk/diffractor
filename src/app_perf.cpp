// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The session's performance counters and the summary of them written to the log at exit, with libdesktop's
// rows of what rendering cost among them.

#include "pch.h"

df::thumbnail_counters df::thumbnail_perf;
df::db_counters df::db_perf;
df::query_counters df::query_perf;
df::file_counters df::file_perf;
df::index_counters df::index_perf;

namespace
{
	constexpr size_t max_perf_queues = 32;
	std::array<df::queue_counters, max_perf_queues> perf_queues;
	// Publishes the slots below it: log_perf_summary reads the names without perf_queue_mutex, so the
	// count is the only edge that orders a reader against the plain string_view write in register_queue.
	std::atomic_size_t perf_queue_count;
	core::mutex perf_queue_mutex;
	const int64_t perf_start_us = core::now_us();

	std::string format_us(const uint64_t us)
	{
		if (us >= 10'000'000) return std::format("{:.1f}s", static_cast<double>(us) / 1'000'000.0);
		if (us >= 1'000'000) return std::format("{:.2f}s", static_cast<double>(us) / 1'000'000.0);
		if (us >= 100'000) return std::format("{:.0f}ms", static_cast<double>(us) / 1'000.0);
		if (us >= 10'000) return std::format("{:.1f}ms", static_cast<double>(us) / 1'000.0);
		if (us >= 1'000) return std::format("{:.2f}ms", static_cast<double>(us) / 1'000.0);
		return std::format("{}us", us);
	}

	std::string format_average(const uint64_t total_us, const uint64_t count)
	{
		return count == 0 ? "0us" : format_us(total_us / count);
	}

	// Grouped rather than rounded: cross-checking one counter against another (skipped + coalesced +
	// decodes == requests, for example) is how a measurement defect gets caught, and rounding hides it.
	std::string format_perf_count(const uint64_t n)
	{
		auto digits = std::format("{}", n);
		for (auto i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3)
		{
			digits.insert(i, 1, ',');
		}
		return digits;
	}

	uint64_t load(const std::atomic_uint64_t& v)
	{
		return v.load(std::memory_order_relaxed);
	}
	uint32_t load(const std::atomic_uint32_t& v)
	{
		return v.load(std::memory_order_relaxed);
	}

	void append_perf_row(std::string& report, const std::string_view area, const std::string_view operation,
	                     const std::string_view runs, const std::string_view total, const std::string_view average,
	                     const std::string_view maximum, const std::string_view detail = "-"sv)
	{
		report += std::format("| {} | {} | {} | {} | {} | {} | {} |\n", area, operation, runs, total, average, maximum,
		                      detail);
	}

	// libdesktop's account of what rendering cost, in this table's columns.
	void append_render_row(std::string& report, const render::counter_row& row)
	{
		const auto runs = row.runs ? format_perf_count(*row.runs) : "-"s;
		const auto total = row.total_us ? format_us(*row.total_us) : "-"s;
		const auto average = row.total_us && row.runs ? format_average(*row.total_us, *row.runs) : "-"s;
		const auto maximum = row.max_us ? format_us(*row.max_us) : "-"s;
		append_perf_row(report, row.area, row.operation, runs, total, average, maximum,
		                row.detail.empty() ? "-"sv : std::string_view(row.detail));
	}
}

df::queue_counters* df::register_queue(const std::string_view name)
{
	// Runs once per worker thread at startup. Threads that share a queue share its slot, so the
	// summary reports one row per queue rather than one per thread.
	core::exclusive_lock lock(perf_queue_mutex);
	const auto count = perf_queue_count.load(std::memory_order_acquire);

	for (size_t i = 0; i < count; ++i)
	{
		if (perf_queues[i].name == name) return &perf_queues[i];
	}

	if (count >= max_perf_queues - 1)
	{
		auto& overflow = perf_queues[max_perf_queues - 1];
		overflow.name = std::string_view("overflow");
		perf_queue_count.store(max_perf_queues, std::memory_order_release);
		return &overflow;
	}

	perf_queues[count].name = name;
	perf_queue_count.store(count + 1, std::memory_order_release);
	return &perf_queues[count];
}

void df::log_perf_summary()
{
	// This report carries what rendering cost, so libdesktop's own lines at the end would say it again.
	render::report_counters_at_exit(false);

	const auto& t = thumbnail_perf;
	const auto& d = db_perf;
	const auto& q = query_perf;
	const auto& f = file_perf;
	const auto& x = index_perf;
	const auto& h = platform::file_hash_perf;
	const auto render_rows = render::counter_rows();
	const auto queue_count = std::min(perf_queue_count.load(std::memory_order_acquire), max_perf_queues);
	auto has_queue_work = false;
	for (size_t i = 0; i < queue_count; ++i) has_queue_work |= load(perf_queues[i].tasks) != 0;

	if (render_rows.empty() && load(f.scans) == 0 && load(f.loads) == 0 && load(f.decodes) == 0 &&
	    load(d.read_batches) == 0 && load(d.write_batches) == 0 && load(q.queries) == 0 && load(q.counts) == 0 &&
	    load(h.computed) == 0 && load(x.phash_computed) == 0 && load(t.stage_requests) == 0 &&
	    load(t.plan_requests) == 0 && !has_queue_work)
	{
		return;
	}

	std::string report = std::format("\n### {} performance results\n\n"
	                                 "| Area | Operation | Runs | Total | Average | Maximum | Detail |\n"
	                                 "|---|---|---:|---:|---:|---:|---|\n",
	                                 core::app_name());
	append_perf_row(report, "Session", "Uptime", "1", format_us(static_cast<uint64_t>(now_us() - perf_start_us)), "-",
	                "-", std::format("version={}", format_version(true)));

	platform::memory_usage_t memory;
	if (platform::memory_usage(memory))
	{
		append_perf_row(report, "Memory", "Working set", "-", platform::format_size(file_size(memory.working_set)), "-",
		                platform::format_size(file_size(memory.peak_working_set)),
		                std::format("private={}; shared={}; commit={}",
		                            platform::format_size(file_size(memory.private_working_set)),
		                            platform::format_size(file_size(memory.shared_working_set)),
		                            platform::format_size(file_size(memory.commit))));
	}

	for (const auto& row : render_rows) append_render_row(report, row);

	for (size_t i = 0; i < queue_count; ++i)
	{
		const auto& queue = perf_queues[i];
		const auto tasks = load(queue.tasks);
		if (tasks == 0) continue;

		append_perf_row(report, "Queue busy", queue.name, format_perf_count(tasks), format_us(load(queue.busy_us)),
		                format_average(load(queue.busy_us), tasks), format_us(load(queue.task_max_us)),
		                std::format("batches={}; peak-batch={}", load(queue.batches), load(queue.batch_peak)));
		append_perf_row(report, "Queue wait", queue.name, format_perf_count(tasks), format_us(load(queue.wait_us)),
		                format_average(load(queue.wait_us), tasks), format_us(load(queue.wait_max_us)));
	}

	if (load(d.read_batches) != 0)
	{
		append_perf_row(report, "Database", "Thumbnail reads", format_perf_count(load(d.read_batches)),
		                format_us(load(d.read_us)), format_average(load(d.read_us), load(d.read_batches)),
		                format_us(load(d.read_max_us)),
		                std::format("thumbnails={}", format_perf_count(load(d.thumbnails_read))));
	}

	if (load(d.write_batches) != 0)
	{
		append_perf_row(report, "Database", "Writes", format_perf_count(load(d.write_batches)),
		                format_us(load(d.write_us)), format_average(load(d.write_us), load(d.write_batches)),
		                format_us(load(d.write_max_us)),
		                std::format("items={}; thumbnails={}", format_perf_count(load(d.items_written)),
		                            format_perf_count(load(d.thumbs_written))));
	}

	if (load(q.queries) != 0)
	{
		append_perf_row(report, "Query", "Match", format_perf_count(load(q.queries)), format_us(load(q.query_us)),
		                format_average(load(q.query_us), load(q.queries)), format_us(load(q.query_max_us)),
		                std::format("items={}", format_perf_count(load(q.query_items))));
	}

	if (load(q.materializations) != 0)
	{
		append_perf_row(report, "Query", "Materialize", format_perf_count(load(q.materializations)),
		                format_us(load(q.materialize_us)),
		                format_average(load(q.materialize_us), load(q.materializations)),
		                format_us(load(q.materialize_max_us)),
		                std::format("items={}", format_perf_count(load(q.materialize_items))));
	}

	if (load(q.counts) != 0)
	{
		append_perf_row(report, "Query", "Count", format_perf_count(load(q.counts)), format_us(load(q.count_us)),
		                format_average(load(q.count_us), load(q.counts)), "-");
	}

	if (load(q.index_answers) != 0)
	{
		append_perf_row(report, "Query", "Search index", format_perf_count(load(q.index_answers)), "-", "-", "-",
		                std::format("changed-folders-scanned={}", format_perf_count(load(q.index_scanned_folders))));
	}

	if (load(x.search_index_builds) != 0)
	{
		append_perf_row(report, "Index", "Search index build", format_perf_count(load(x.search_index_builds)),
		                format_us(load(x.search_index_build_us)),
		                format_average(load(x.search_index_build_us), load(x.search_index_builds)),
		                format_us(load(x.search_index_build_max_us)),
		                std::format("items={}; memory={}", format_perf_count(load(x.search_index_docs)),
		                            platform::format_size(file_size(load(x.search_index_bytes)))));
	}

	if (load(f.scans) != 0)
	{
		append_perf_row(report, "Files", "Scan", format_perf_count(load(f.scans)), format_us(load(f.scan_us)),
		                format_average(load(f.scan_us), load(f.scans)), format_us(load(f.scan_max_us)),
		                std::format("metadata-errors={}", format_perf_count(load(f.metadata_errors))));
	}

	if (load(f.loads) != 0)
	{
		append_perf_row(report, "Files", "Load", format_perf_count(load(f.loads)), format_us(load(f.load_us)),
		                format_average(load(f.load_us), load(f.loads)), format_us(load(f.load_max_us)));
	}

	if (load(f.decodes) != 0)
	{
		append_perf_row(report, "Files", "Decode", format_perf_count(load(f.decodes)), format_us(load(f.decode_us)),
		                format_average(load(f.decode_us), load(f.decodes)), format_us(load(f.decode_max_us)),
		                std::format("bytes={}", platform::format_size(file_size(load(f.decode_bytes)))));
	}

	if (load(h.computed) != 0 || load(h.failed) != 0 || load(x.pass_files) != 0)
	{
		const auto files_walked = static_cast<uint64_t>(load(x.pass_files));
		const auto crc_held = static_cast<uint64_t>(load(x.pass_crc_held));
		const auto crc_pct = files_walked == 0 ? 0 : static_cast<int>((crc_held * 100) / files_walked);

		append_perf_row(report, "Hash", "CRC", format_perf_count(load(h.computed)), format_us(load(h.us)),
		                format_average(load(h.us), load(h.computed)), format_us(load(h.max_us)),
		                std::format("bytes={}; failed={}", platform::format_size(file_size(load(h.bytes))),
		                            format_perf_count(load(h.failed))));
		append_perf_row(report, "Hash", "CRC last pass", format_perf_count(files_walked), "-", "-", "-",
		                std::format("held={} ({}%); duplicate-groups={}", format_perf_count(crc_held), crc_pct,
		                            format_perf_count(load(x.pass_dup_groups))));
	}

	if (load(x.phash_computed) != 0 || load(x.pass_pictures) != 0)
	{
		// A picture is only supposed to be hashed when another picture shares its capture time, so
		// unpersisted and uninvited are the two numbers that say whether that rule is actually holding.
		append_perf_row(
			report, "Hash", "Perceptual", format_perf_count(load(x.phash_computed)), format_us(load(x.phash_us)),
			format_average(load(x.phash_us), load(x.phash_computed)), format_us(load(x.phash_max_us)),
			std::format("bytes={}; usable={}; declined={}; unreadable={}; unpersisted={}; unwritten={}; presence={}",
		                platform::format_size(file_size(load(x.phash_bytes))), format_perf_count(load(x.phash_usable)),
		                format_perf_count(load(x.phash_declined)), format_perf_count(load(x.phash_unreadable)),
		                format_perf_count(load(x.phash_unpersisted)), format_perf_count(load(x.phash_unwritten)),
		                format_perf_count(load(x.phash_presence))));

		const auto candidates = static_cast<uint64_t>(load(x.pass_candidates));
		const auto uninvited = static_cast<uint64_t>(load(x.pass_uninvited));
		const auto held = static_cast<uint64_t>(load(x.pass_usable_held)) + load(x.pass_declined_held);
		const auto excess_pct = candidates == 0 ? 0 : static_cast<int>((uninvited * 100) / candidates);

		append_perf_row(report, "Hash", "Perceptual last pass", format_perf_count(load(x.pass_pictures)), "-", "-", "-",
		                std::format("capture-times={}; candidates={}; wanted={}; crowded={}; matched={}; held={} "
		                            "(usable={}, declined={}); uninvited={} ({}%)",
		                            format_perf_count(load(x.pass_buckets)), format_perf_count(candidates),
		                            format_perf_count(load(x.pass_wanted)), format_perf_count(load(x.pass_crowded)),
		                            format_perf_count(load(x.pass_matched)), format_perf_count(held),
		                            format_perf_count(load(x.pass_usable_held)),
		                            format_perf_count(load(x.pass_declined_held)), format_perf_count(uninvited),
		                            excess_pct));

		// solo-with-swap is what the gate refused; solo is what a gate blind to rotation would have
		// refused, and the gap between them is what supporting a quarter turn costs.
		append_perf_row(report, "Hash", "Shape gate", "-", "-", "-", "-",
		                std::format("refused={}; strict-refused={}; cross-shape-matches={}; dimensions-unknown={}",
		                            format_perf_count(load(x.pass_aspect_solo_swap)),
		                            format_perf_count(load(x.pass_aspect_solo)),
		                            format_perf_count(load(x.pass_matched_cross_aspect)),
		                            format_perf_count(load(x.pass_dims_unknown))));
	}

	const auto plan_requests = load(t.plan_requests);
	const auto plan_dropped = load(t.plan_dropped);
	const auto source_reads = load(t.source_reads);
	const auto decodes = load(t.stage_decodes);
	const auto discarded = load(t.stage_discarded);

	if (load(t.stage_requests) != 0 || plan_requests != 0)
	{
		// The two ratios the pipeline is tuned against: how much planned work scrolling drops before it is
		// reached, and how many decoded surfaces are thrown away as stale.
		const auto dropped_pct = plan_requests == 0 ? 0 : static_cast<int>((plan_dropped * 100) / plan_requests);
		const auto discarded_pct = decodes == 0 ? 0 : static_cast<int>((discarded * 100) / decodes);

		append_perf_row(report, "Thumbnails", "Plan", format_perf_count(load(t.plans)), "-", "-", "-",
		                std::format("requested={}; dropped={} ({}%); peak={}; scanned={}; stale={}",
		                            format_perf_count(plan_requests), format_perf_count(plan_dropped), dropped_pct,
		                            load(t.plan_peak), format_perf_count(load(t.scan_thumbs_scanned)),
		                            load(t.scan_completions_stale)));
		append_perf_row(report, "Thumbnails", "Read", format_perf_count(source_reads),
		                format_us(load(t.source_read_us)), format_average(load(t.source_read_us), source_reads),
		                format_us(load(t.source_read_max_us)),
		                std::format("bytes={}; peak-backlog={}; decoders-full={}",
		                            platform::format_size(file_size(load(t.source_bytes))), load(t.decode_backlog_peak),
		                            format_perf_count(load(t.reader_waits))));
		append_perf_row(report, "Thumbnails", "Decode", format_perf_count(source_reads), format_us(load(t.decode_us)),
		                format_average(load(t.decode_us), source_reads), format_us(load(t.decode_max_us)),
		                std::format("surfaces-adopted={}", format_perf_count(load(t.surfaces_adopted))));
		append_perf_row(report, "Thumbnails", "Stage", format_perf_count(load(t.stage_requests)), "-", "-", "-",
		                std::format("skipped={}; coalesced={}; decodes={}; discarded={} ({}%); published-db={}; "
		                            "published-shell={}; retries={}; failures={}",
		                            format_perf_count(load(t.stage_skipped)),
		                            format_perf_count(load(t.stage_coalesced)), format_perf_count(decodes),
		                            format_perf_count(discarded), discarded_pct,
		                            format_perf_count(load(t.published_db)), load(t.published_shell),
		                            load(t.shell_retries), load(t.load_failures)));
	}

	log("perf results", report);
}
