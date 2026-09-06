// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Background execution behind async_strategy. Starts the workers that serve its queues, routes each
// queue_* request to its queue, starts the media player's threads and runs the preview's, and counts what each
// queue's work costs for diagnostics.

#include "pch.h"

#include "app_text.h"
#include "app_command_line.h"

#include "model_location.h"
#include "model_db.h"
#include "model_db_faces.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model.h"

#include "ui_dialog.h"
#include "view_items.h"

#include "app.h"

#include <utility>

static std::atomic_int index_version;

core::cancel_token make_scan_uncached_token_for_index_workers()
{
	return core::cancel_token::current(index_version);
}

core::cancel_token make_index_update_token_for_worker_tests()
{
	return core::cancel_token(index_version);
}

namespace
{
	// A queue a worker serves, and the name of its row in the performance summary: a literal, which the row keeps for
	// the summary at exit.
	struct served_queue
	{
		platform::work_queue* queue;
		std::string_view perf_name;
	};

	// What the work a worker runs costs, in each of its queues' rows of the performance summary, and - for background
	// work - the count of jobs running, which lights the logo. A worker that is not background work - the agent's, or
	// face search's, whose progress is shown by its own report - leaves that count alone. Set up before the worker's
	// threads start, and only read by them after.
	std::shared_ptr<platform::work_observer> make_queue_counters_observer(const std::vector<served_queue>& queues,
	                                                                      const bool background_work, const bool pool)
	{
		struct row
		{
			std::string name;
			df::queue_counters* counters;
		};
		struct state
		{
			std::vector<row> rows;
			bool background_work;
			bool pool;

			df::queue_counters* counters(const std::string_view queue) const
			{
				for (const auto& r : rows)
				{
					if (r.name == queue) return r.counters;
				}
				return rows.front().counters;
			}
		};

		auto data = std::make_shared<state>();
		data->background_work = background_work;
		data->pool = pool;
		for (const auto& q : queues) data->rows.push_back({q.queue->name(), df::register_queue(q.perf_name)});

		return std::make_shared<platform::work_observer>(platform::work_observer{
			.batch_begins =
				[data](const std::string_view queue, const size_t count)
		{
			if (data->background_work) ++df::jobs_running;
			auto* const perf = data->counters(queue);
			core::bump(perf->batches);
			core::bump(perf->tasks, count);
			// A pool's threads take a piece each, so its batches say nothing of how much was waiting.
			if (!data->pool) core::record_peak(perf->batch_peak, static_cast<uint32_t>(count));
		},
			.ran =
				[data](const std::string_view queue, const std::chrono::microseconds waited,
		               const std::chrono::microseconds ran)
		{
			auto* const perf = data->counters(queue);
			const auto wait_us = static_cast<uint64_t>(waited.count());
			const auto busy_us = static_cast<uint64_t>(ran.count());
			core::bump(perf->wait_us, wait_us);
			core::record_peak(perf->wait_max_us, static_cast<uint32_t>(std::min<uint64_t>(wait_us, UINT32_MAX)));
			core::bump(perf->busy_us, busy_us);
			core::record_peak(perf->task_max_us, static_cast<uint32_t>(std::min<uint64_t>(busy_us, UINT32_MAX)));
		},
			.batch_ends =
				[data](const std::string_view /*queue*/)
		{
			if (data->background_work) --df::jobs_running;
		},
		});
	}

	// A worker for the queues, in the order given - the first that has work due is served first - with threads that
	// take a piece each where there are several, ready for the shell as every worker of Diffractor's is, and counted
	// in the queues' rows of the performance summary. thread_name is what a debugger shows.
	platform::worker_options worker_options_for(const std::vector<served_queue>& queues,
	                                            const std::string_view thread_name, const int threads = 1,
	                                            const bool background_work = true)
	{
		platform::worker_options options;
		options.name = thread_name;
		options.threads = threads;
		options.purpose = platform::thread_purpose::shell;
		options.observer = make_queue_counters_observer(queues, background_work, threads > 1);
		return options;
	}

	platform::worker_ptr start_queue_strand(const std::vector<served_queue>& queues, const std::string_view strand_name,
	                                        const int max_concurrency = 1, const bool background_work = true,
	                                        const platform::task_priority priority = platform::task_priority::normal,
	                                        const platform::thread_purpose purpose = platform::thread_purpose::worker,
	                                        std::function<void()> after_batch = {})
	{
		std::vector<platform::work_queue*> served;
		served.reserve(queues.size());
		for (const auto& q : queues) served.push_back(q.queue);
		platform::strand_options options;
		options.name = strand_name;
		options.priority = priority;
		options.purpose = purpose;
		options.max_concurrency = max_concurrency;
		options.after_batch = std::move(after_batch);
		options.observer = make_queue_counters_observer(queues, background_work, max_concurrency > 1);
		return platform::start_strand(served, std::move(options));
	}
}

static core::mutex media_preview_mutex;
static _Guarded_by_(media_preview_mutex) std::function<void(media_preview_state&)> next_media_preview;
static _Guarded_by_(media_preview_mutex) std::deque<std::function<void(media_preview_state&)>> media_preview_must_run;
// The preview thread's loop while it runs, which a request wakes.
static _Guarded_by_(media_preview_mutex) platform::worker_thread* media_preview_thread = nullptr;

// True while a newer speculative preview waits behind the one running. Set and cleared under
// media_preview_mutex so the running task cannot miss a request queued after it started.
static std::atomic_bool media_preview_superseded = false;

// The collection roots the settings name. Taken as a value rather than read from the global: the
// callers copy the settings on the thread that owns them and hand the copy to a worker.
df::index_roots index_folders(const settings_t::index_t& collection)
{
	df::index_roots result;
	const auto local_folders = platform::local_folders();

	if (collection.pictures && !local_folders.pictures.is_empty()) result.folders.emplace(local_folders.pictures);
	if (collection.video && !local_folders.video.is_empty()) result.folders.emplace(local_folders.video);
	if (collection.music && !local_folders.music.is_empty()) result.folders.emplace(local_folders.music);
	if (collection.drop_box && !local_folders.dropbox_photos.is_empty())
		result.folders.emplace(local_folders.dropbox_photos);
	if (collection.onedrive_pictures && !local_folders.onedrive_pictures.is_empty())
		result.folders.emplace(local_folders.onedrive_pictures);
	if (collection.onedrive_video && !local_folders.onedrive_video.is_empty())
		result.folders.emplace(local_folders.onedrive_video);
	if (collection.onedrive_music && !local_folders.onedrive_music.is_empty())
		result.folders.emplace(local_folders.onedrive_music);

	parse_more_folders(result, collection.more_folders);

	return result;
}

static void run_media_preview(platform::worker_thread& self);

void app_frame::queue_media_preview(std::function<void(media_preview_state&)> f, const bool must_run)
{
	if (claim_worker_start(_media_preview_worker_started))
	{
		keep(platform::start_thread("media_preview", run_media_preview, platform::thread_purpose::shell));
	}

	// A superseded preview owns decoded surfaces and item references, so it is released after the
	// lock rather than destroyed inside it.
	std::function<void(media_preview_state&)> superseded;

	{
		core::exclusive_lock media_lock(media_preview_mutex);

		// Only speculative preview work may be superseded. Teardown must still run: a caller waiting on
		// a dropped close blocks for its whole timeout, and any pending preview is stale once teardown
		// has been requested.
		std::swap(superseded, next_media_preview);

		if (must_run) media_preview_must_run.emplace_back(std::move(f));
		else next_media_preview = std::move(f);

		// Teardown counts too: a caller waiting to rename or delete should not queue behind the rest
		// of a preview walk whose answer is already stale.
		media_preview_superseded.store(true, std::memory_order_relaxed);

		// Before its loop begins there is none to wake: its first pass takes up what is waiting.
		if (media_preview_thread) media_preview_thread->wake();
	}
}

// No collection walk may validate folders before the database cache has loaded. The cache loader
// (merge_folder) and folder validation (validate_folder) both mutate the same folder nodes; if
// validation of a large folder races ahead of the loader it writes back nodes with
// metadata_scanned=0, causing that whole folder to be re-scanned on every startup. The database thread
// reports the load - including when it opened nothing and no cache can arrive - so the timeout is a
// safety net rather than the normal path. The event stays set, so every walk after the load passes
// straight through.
static void wait_for_index_cache(index_state& index)
{
	platform::wait_for({index.cache_loaded_event()}, std::chrono::seconds(30));
}

// Runs on the UI thread from every completion that can finish the index bring-up - the database open,
// the startup collection walk and any walk that replaced it - and acts for whichever observes init as
// complete first. Starting the workers twice would put two consumers on every index queue: concurrent
// reads against the one disk this pipeline is deliberately serialised on, and concurrent mutation of
// the shared index by two prediction, summary and presence passes. Every walk asks because a Refresh
// or a device change replaces a pending walk, and when that was the startup one the only ask went
// with it: the scan workers then never started.
void app_frame::start_index_workers()
{
	if (!platform::is_closing() && !_index_workers_started && _state.item_index.is_init_complete())
	{
		_index_workers_started = true;

		if (!command_line.no_indexing)
		{
			const auto token = core::cancel_token(index_version);
			index_task_queue.post([this, token]
			{
				_state.item_index.scan_uncached(token);

				invalidate_view(view_invalid::sidebar | view_invalid::command_state | view_invalid::item_scan |
				                view_invalid::presence | view_invalid::refresh_items | view_invalid::index_summary);
			});
		}

		// One prioritized serial strand for background disk reads (visible thumbnails first, then modified, folder,
		// and CRC): strictly serializes spinning-disk access to avoid seek thrashing while holding zero idle threads.
		keep(start_queue_strand(
			{
				{&scan_displayed_items_task_queue, "scan_displayed_items"},
				{&scan_modified_items_task_queue, "scan_modified_items"},
				{&scan_folder_task_queue, "scan_folder"},
				{&crc_task_queue, "crc"},
			},
			"disk_scan", 1, true, platform::task_priority::background, platform::thread_purpose::shell));
	}

	invalidate_view(view_invalid::sidebar | view_invalid::item_scan | view_invalid::refresh_items |
	                view_invalid::command_state | view_invalid::index_summary);
}

void app_frame::update_index()
{
	queue_index_update(false);
}

void app_frame::rebuild_index()
{
	queue_index_update(true);
}

void app_frame::queue_index_update(const bool forget_cached_metadata)
{
	if (command_line.no_indexing) return;

	auto token = core::cancel_token(index_version);

	// Copied here, on the thread that owns the settings, and read from the copy on the worker. The
	// collection settings are ordinary mutable globals: reading more_folders on a worker while the
	// Options view assigns it is a data race on a std::string, and the folder set the worker acts
	// on should in any case be the one the user just applied.
	const auto collection = setting.collection;

	index_task_queue.replace([this, token, forget_cached_metadata, collection]
	{
		// A Refresh or a device change early in startup gets here before the cache has loaded.
		wait_for_index_cache(_state.item_index);

		if (platform::is_closing()) return;

		// Forgetting runs on this queue, not the caller's, so it cannot interleave with the
		// scan_uncached it is meant to feed.
		if (forget_cached_metadata)
		{
			_state.item_index.forget_cached_metadata();
		}

		_state.item_index.index_roots(index_folders(collection),
		                              parse_folders_without_subfolders(collection.without_subfolders));
		_state.item_index.library_kinds(parse_library_types(collection.library_types));
		_state.item_index.index_folders(token);
		invalidate_view(view_invalid::sidebar | view_invalid::presence);

		// A folder's library kind decides what its videos are; the items already loaded read their names again,
		// on this update or, when another cut it short, the next.
		_state.item_index.rederive_name_values(token);

		_state.item_index.scan_uncached(token);
		invalidate_view(view_invalid::sidebar | view_invalid::item_scan | view_invalid::presence |
		                view_invalid::refresh_items);

		// This walk can replace the startup one before that has run, and the startup walk carried the
		// only request to bring the index workers up. Once they are up this hop does nothing, so a
		// routine Refresh adds no second round of invalidations.
		queue_ui([this]
		{
			if (!_index_workers_started) start_index_workers();
		});
	});

	_state.update_search_is_favorite_or_collection_root();
}

// The database's worker. It opens the face book and the index's cache before it serves, writes what the index and face
// search queued for it after each batch of its tasks, and once it serves no more writes what is left and closes.
static platform::worker_ptr start_database(database& db, platform::work_queue& database_task_queue,
                                           async_strategy& async, app_frame& app,
                                           std::function<void()> index_loaded_func)
{
	auto options = worker_options_for({{&database_task_queue, "database"}}, "database");

	options.starting = [&db, &async, &app, index_loaded_func = std::move(index_loaded_func)]
	{
		try
		{
			// The face book first, so the first people and groups made once the index loads are made with it.
			db.open_faces(app_data_folder().combine_file(face_database::file_name));
			db.open(app_cache_folder(), index_database_name);
		}
		catch (const std::exception& e)
		{
			core::log("database", e.what());
			app.fail(tt.error_index_database_failed, core::utf8_cast(e.what()));
			return;
		}

		async.queue_ui(index_loaded_func);

		// The worker serves whether or not the database opened. Its tasks carry the continuations that close
		// dialogs, release thumbnail queries, and answer web-cache lookups, and it is what drains the write queue -
		// which holds encoded thumbnails and would otherwise grow for the whole session against a database that can
		// never accept it.
		async.invalidate_view(view_invalid::refresh_items);
	};

	// A pending write wakes the worker: enqueue_db_write posts a no-op task on the empty-to-nonempty edge, and the
	// writes are made after every batch. PRAGMA optimize rides along with the next flush, which is the only time there
	// is anything to re-analyse.
	options.after_batch = [&db]
	{
		core::scope_locked_inc l(df::jobs_running);
		db.perform_writes();
	};

	options.stopping = [&db, &app]
	{
		const auto failed = [&app](const std::exception& e)
		{
			core::log("database", e.what());
			app.fail(tt.error_index_database_failed, core::utf8_cast(e.what()));
		};

		try
		{
			db.perform_writes();
		}
		catch (const std::exception& e)
		{
			failed(e);
		}

		try
		{
			if (db.is_open()) db.close();
			// The face book's file too, on the thread that wrote it, before another window may take it over.
			db.close_faces();
		}
		catch (const std::exception& e)
		{
			failed(e);
		}
	};

	return platform::start_worker({&database_task_queue}, std::move(options));
}

// The tile store gets its own worker because the SQLite build serialises nothing for us: one connection, one thread,
// and every statement issued from it. Decoding and downloading stay on the map workers, so a slow disk delays the next
// lookup rather than the picture on screen.
static platform::worker_ptr start_tile_db(tile_cache_db& db, platform::work_queue& queue)
{
	auto options = worker_options_for({{&queue, "map_tile_db"}}, "map tile database");

	options.starting = [&db]
	{
		db.open(resolve_tile_cache_db_path());

		// A cache carried in from earlier sessions is bounded before it is served, not once a few hundred writes have
		// already grown it further.
		db.prune();
	};

	// One commit per batch: the accessed stamps a single pan earns are worth one transaction between them, never one
	// each.
	options.after_batch = [&db]
	{
		db.flush();
	};
	options.stopping = [&db]
	{
		db.close();
	};

	return platform::start_worker({&queue}, std::move(options));
}

void app_frame::queue_ui(std::function<void()> f)
{
	// One idle wake drains the queued UI batch, so additional callbacks need no extra context switch.
	if (_ui_queue.push({std::move(f), core::now_us()}))
	{
		platform::queue_idle();
	}
}

// Safe from any thread: exactly one caller sees the false-to-true transition and starts the worker,
// and every later caller sees true. A refused start (shutdown has begun) is not retried - what was queued
// waits with the queue, which is dropped with it.
bool app_frame::claim_worker_start(std::atomic_bool& started)
{
	// No worker is made once the process has closed, so the claim is not spent on one.
	if (platform::is_closing()) return false;

	return !started.load(std::memory_order_acquire) && !started.exchange(true, std::memory_order_acq_rel);
}

void app_frame::keep(platform::worker_ptr worker)
{
	if (!worker) return;

	{
		core::exclusive_lock lock(_workers_rw);

		if (!_workers_stopped)
		{
			_workers.emplace_back(std::move(worker));
			return;
		}
	}

	// Started from another thread as the rest stopped: it stops with them.
	worker->stop();
}

void app_frame::keep(platform::worker_thread_ptr thread)
{
	if (!thread) return;

	{
		core::exclusive_lock lock(_workers_rw);

		if (!_workers_stopped)
		{
			_threads.emplace_back(std::move(thread));
			return;
		}
	}

	thread->stop();
}

void app_frame::stop_workers()
{
	std::vector<platform::worker_ptr> workers;
	std::vector<platform::worker_thread_ptr> threads;

	{
		core::exclusive_lock lock(_workers_rw);
		_workers_stopped = true;
		std::swap(workers, _workers);
		std::swap(threads, _threads);
	}

	// Outside the lock, which a task on a worker being stopped takes to keep a worker it starts. Each stop joins the
	// worker's threads, which drop what their queues still hold - tasks that hold UI-owned state hand it back to
	// _ui_queue (ui_owned_ptr), which ~app_frame drains on the UI thread.
	for (const auto& w : workers) w->stop();
	if (_player) _player->stop();
	for (const auto& t : threads) t->stop();
}

void app_frame::serve_queue(platform::work_queue& q, const std::string_view name, const bool background_work,
                            const platform::task_priority priority, const platform::thread_purpose purpose)
{
	keep(start_queue_strand({{&q, name}}, name, 1, background_work, priority, purpose));
}

void app_frame::ensure_worker(std::atomic_bool& started, platform::work_queue& q, const std::string_view name,
                              const bool background_work, const platform::task_priority priority,
                              const platform::thread_purpose purpose)
{
	if (claim_worker_start(started)) serve_queue(q, name, background_work, priority, purpose);
}

void app_frame::queue_async(const async_queue q, std::function<void()> f)
{
	switch (q)
	{
	case async_queue::crc: crc_task_queue.post(std::move(f)); break;
	case async_queue::scan_folder: scan_folder_task_queue.post(std::move(f)); break;
	case async_queue::scan_modified_items: scan_modified_items_task_queue.post(std::move(f)); break;
	case async_queue::scan_displayed_items:
		// The thumbnailing pump, which reads every source the visible plan asks for. Its only task is the visible
		// plan's pump, which the plan marks as queued until it stops - so a pump discarded here, by
		// replace, would leave the plan waiting on one that never runs.
		scan_displayed_items_task_queue.post(std::move(f));
		break;
	case async_queue::thumbnail_decode:
		if (claim_worker_start(_thumbnail_decode_workers_started))
		{
			keep(start_queue_strand({{&thumbnail_decode_task_queue, "thumbnail_decode"}}, "thumbnail decode",
			                        index_state::thumbnail_decode_threads(), true, platform::task_priority::normal,
			                        platform::thread_purpose::worker));
		}
		thumbnail_decode_task_queue.post(std::move(f));
		break;
	case async_queue::thumbnail_stage:
		if (claim_worker_start(_thumbnail_stage_workers_started))
		{
			keep(start_queue_strand({{&thumbnail_stage_task_queue, "thumbnail_stage"}}, "thumbnail stage",
			                        index_state::thumbnail_decode_threads(), true, platform::task_priority::normal,
			                        platform::thread_purpose::shell));
		}
		thumbnail_stage_task_queue.post(std::move(f));
		break;
	case async_queue::load: load_task_queue.post(std::move(f)); break;
	case async_queue::load_raw: load_raw_task_queue.replace(std::move(f)); break;
	case async_queue::render: render_task_queue.post(std::move(f)); break;
	case async_queue::render_display: render_display_task_queue.post(std::move(f)); break;
	case async_queue::query:
		// Not replace: this queue carries two unrelated producers. Dropping a pending task
		// would either lose a search's only publication hop (view_state::open) or strand a day in
		// _counting_days forever, so it would never be counted again. Superseded work retires itself
		// instead - a stale search breaks on its cancel token and a stale count on its generation.
		query_task_queue.post(std::move(f));
		break;
	case async_queue::index_predictions_single: predictions_task_queue.replace(std::move(f)); break;
	case async_queue::index_summary_single: summary_task_queue.replace(std::move(f)); break;
	case async_queue::index_presence_single: presence_task_queue.replace(std::move(f)); break;
	case async_queue::index_search_single:
		ensure_worker(_search_index_worker_started, search_index_task_queue, "search_index", true,
		              platform::task_priority::interactive);
		search_index_task_queue.replace(std::move(f));
		break;
	case async_queue::auto_complete:
		ensure_worker(_auto_complete_worker_started, auto_complete_task_queue, "auto_complete", true,
		              platform::task_priority::interactive);
		auto_complete_task_queue.replace(std::move(f));
		break;
	case async_queue::cloud:
		ensure_worker(_cloud_worker_started, cloud_task_queue, "cloud", true, platform::task_priority::background);
		cloud_task_queue.post(std::move(f));
		break;
	case async_queue::index: index_task_queue.post(std::move(f)); break;
	case async_queue::sidebar: sidebar_task_queue.post(std::move(f)); break;
	case async_queue::web:
		ensure_worker(_web_worker_started, web_task_queue, "web", true, platform::task_priority::background);
		web_task_queue.post(std::move(f));
		break;
	case async_queue::agent:
		ensure_worker(_agent_worker_started, agent_task_queue, "agent", false, platform::task_priority::normal);
		agent_task_queue.post(std::move(f));
		break;
	case async_queue::faces:
		// Not background work: a scan runs for hours, and the activity it would show is the progress face search
		// reports itself.
		ensure_worker(_faces_worker_started, faces_task_queue, "faces", false, platform::task_priority::bulk);
		faces_task_queue.post(std::move(f));
		break;
	case async_queue::faces_work:
		if (claim_worker_start(_faces_work_workers_started))
		{
			keep(start_queue_strand({{&faces_work_task_queue, "faces_work"}}, "faces work", index_state::face_threads(),
			                        false, platform::task_priority::bulk, platform::thread_purpose::worker, [this]
			{
				if (!_item_index.faces().is_scanning() && faces_work_task_queue.size() == 0)
					faces::face_search::trim_worker_memory();
			}));
		}
		faces_work_task_queue.post(std::move(f));
		break;
	case async_queue::faces_overview:
		ensure_worker(_faces_overview_worker_started, faces_overview_task_queue, "faces overview", false,
		              platform::task_priority::background);
		faces_overview_task_queue.post(std::move(f));
		break;
	case async_queue::map_tile:
		if (claim_worker_start(_map_tile_workers_started))
		{
			keep(start_queue_strand({{&map_tile_task_queue, "map_tile"}}, "map", map_tile_workers, true,
			                        platform::task_priority::normal, platform::thread_purpose::worker));
		}
		map_tile_task_queue.post(std::move(f));
		break;
	case async_queue::work:
	default: work_task_queue.post(std::move(f)); break;
	}
}

// Only the coalescing queues support a deadline: replace_after holds the whole queue, so a queue that
// keeps a backlog would apply one task's delay to the tasks behind it.
void app_frame::queue_async_after(const async_queue q, const uint32_t delay_ms, std::function<void()> f)
{
	const auto delay = std::chrono::milliseconds(delay_ms);

	switch (q)
	{
	case async_queue::index_predictions_single: predictions_task_queue.replace_after(delay, std::move(f)); break;
	case async_queue::index_summary_single: summary_task_queue.replace_after(delay, std::move(f)); break;
	case async_queue::index_search_single:
		ensure_worker(_search_index_worker_started, search_index_task_queue, "search_index");
		search_index_task_queue.replace_after(delay, std::move(f));
		break;
	default:
		core::assert_true(false);
		queue_async(q, std::move(f));
		break;
	}
}

void app_frame::queue_location(std::function<void(location_cache&)> f)
{
	location_task_queue.post([f = std::move(f), &lc = _locations] { f(lc); });
}

void app_frame::queue_database(std::function<void(database&)> f)
{
	database_task_queue.post([f = std::move(f), &db = _db] { f(db); });
}

void app_frame::queue_tile_db(std::function<void(tile_cache_db&)> f)
{
	if (claim_worker_start(_tile_db_worker_started))
	{
		// Opening and pruning the tile store is deferred with it, so a session without a map never pays
		// either at startup.
		keep(start_tile_db(_tile_db, tile_db_task_queue));
	}

	tile_db_task_queue.post([f = std::move(f), &db = _tile_db] { f(db); });
}

platform::worker_thread_ptr app_frame::start_thread(const std::string_view name,
                                                    std::function<void(platform::worker_thread&)> loop)
{
	return platform::start_thread(name, std::move(loop), platform::thread_purpose::shell);
}

// The preview's thread. Each pass runs what waits - teardown first, then the newest preview - and then waits for the
// next request; a decoder still open is closed once nothing has asked for it for a while.
static void run_media_preview(platform::worker_thread& self)
{
	// These requests hold handles to UI-owned objects, and leaving them in a file static would defer their release to
	// static destruction, after the factories and COM are already gone: they are dropped as the loop ends, on its way
	// out of the catch too. The lambdas are destroyed after the lock is released, because releasing a ui_owned_ptr
	// posts to the UI queue.
	const core::scope_exit truncate([]
	{
		std::deque<std::function<void(media_preview_state&)>> must_run;
		std::function<void(media_preview_state&)> next;

		{
			core::exclusive_lock media_lock(media_preview_mutex);
			media_preview_thread = nullptr;
			std::swap(media_preview_must_run, must_run);
			std::swap(next_media_preview, next);
		}
	});

	{
		core::exclusive_lock media_lock(media_preview_mutex);
		media_preview_thread = &self;
	}

	try
	{
		media_preview_state preview_decoder;
		preview_decoder.superseded = &media_preview_superseded;

		while (!self.stopping())
		{
			std::deque<std::function<void(media_preview_state&)>> must_run;
			std::function<void(media_preview_state&)> f;

			{
				core::exclusive_lock media_lock(media_preview_mutex);
				std::swap(media_preview_must_run, must_run);
				std::swap(next_media_preview, f);
				media_preview_superseded.store(false, std::memory_order_relaxed);
			}

			// Teardown first: it releases the file handles a waiting caller needs before it can
			// rename, replace or delete.
			// Each task is isolated: this is the only worker draining these queues, so letting one
			// throw past the loop would strand every later teardown with no consumer.
			for (const auto& r : must_run)
			{
				try
				{
					r(preview_decoder);
				}
				catch (const std::exception& e)
				{
					core::log(__FUNCTION__, e.what());
				}
			}

			if (f)
			{
				try
				{
					f(preview_decoder);
				}
				catch (const std::exception& e)
				{
					core::log(__FUNCTION__, e.what());
				}
			}

			// The idle timeout exists only to release a decoder that is still open. Once it is closed
			// there is nothing left to release, so wait for the next request rather than waking every
			// five seconds for the rest of the session.
			const auto idle_close = preview_decoder.decoder1 || preview_decoder.decoder2
			                            ? std::chrono::milliseconds(5000)
			                            : std::chrono::milliseconds::max();

			if (!self.wait(idle_close) && !self.stopping()) preview_decoder.close();
		}
	}
	catch (std::exception& e)
	{
		core::log(__FUNCTION__, e.what());
	}
}

void app_frame::start_workers()
{
	// Runs on the work queue, so exit() can stop the workers underneath it. keep is what makes that safe - a worker
	// started once they have stopped is stopped at once rather than outliving COM and the graphics factories.
	if (platform::is_closing()) return;

	async_strategy& async = *this;

	_player->start();

	auto index_loaded_func = [this]
	{
		if (!platform::is_closing())
		{
			start_index_workers();
		}
	};

	// Before the cache loads, because each row's name is read with its folder's library kind as it loads.
	_state.item_index.library_kinds(parse_library_types(setting.collection.library_types));
	// And because each row's face record is loaded with it only while face search is on.
	_state.item_index.faces().configure(setting.faces.photos, setting.faces.videos, setting.faces.paused);

	keep(start_database(_db, database_task_queue, async, *this, index_loaded_func));

	serve_queue(load_task_queue, "load", true, platform::task_priority::interactive, platform::thread_purpose::shell);
	serve_queue(load_raw_task_queue, "load_raw", true, platform::task_priority::interactive,
	            platform::thread_purpose::shell);
	serve_queue(render_task_queue, "render", true, platform::task_priority::interactive,
	            platform::thread_purpose::shell);
	serve_queue(render_display_task_queue, "render_display", true, platform::task_priority::interactive,
	            platform::thread_purpose::shell);
	serve_queue(query_task_queue, "query", true, platform::task_priority::interactive,
	            platform::thread_purpose::worker);
	serve_queue(location_task_queue, "locations", true, platform::task_priority::background,
	            platform::thread_purpose::worker);
	serve_queue(index_task_queue, "index", true, platform::task_priority::background, platform::thread_purpose::shell);

	// One pooled strand for the four passes that read the index and publish to the sidebar: serialized in priority
	// order with zero idle threads.
	keep(start_queue_strand(
		{
			{&presence_task_queue, "presence"},
			{&sidebar_task_queue, "sidebar"},
			{&predictions_task_queue, "predictions"},
			{&summary_task_queue, "summary"},
		},
		"index_compute", 1, true, platform::task_priority::normal, platform::thread_purpose::worker));

	// auto_complete, web, cloud, map_tile, tile_db and media_preview are not started here. Each is
	// created by the entry point that first queues to it, so a session that never searches, never
	// reaches the network, never opens the map and never plays media runs without those threads.

	index_task_queue.post([this, collection = setting.collection, scan_collection = !command_line.no_indexing]
	{
		wait_for_index_cache(_state.item_index);

		if (platform::is_closing()) return;

		_state.item_index.index_roots(index_folders(collection),
		                              parse_folders_without_subfolders(collection.without_subfolders));

		const auto token = core::cancel_token(index_version);
		_state.item_index.index_folders(token, scan_collection);
		queue_ui([this] { start_index_workers(); });
		invalidate_view(view_invalid::sidebar | view_invalid::command_state | view_invalid::presence |
		                view_invalid::index_summary);
	});

	// Issue #119: pick the location display language from the UI language before loading.
	_locations.set_display_language(setting.language);
	location_task_queue.post([this]
	{
		_locations.load_index();
		_state.item_index.queue_update_search_index();
		invalidate_view(view_invalid::sidebar);
	});
}
