// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SQLite-backed store for downloaded map tiles. Owns map-tiles-cache.db, its schema,
// batched writes and the bounded prune that keeps the file from growing without limit.

#include "pch.h"

#include <sqlite3.h>

#include "model_tile_cache.h"

namespace
{
	// Faults are logged and swallowed: a tile cache that misbehaves must cost a redraw, never the map.
	// The index database keeps its own fault count, and nothing here is allowed to reach it.
	void tile_db_error(sqlite3* db, const std::string_view sql)
	{
		core::log(__FUNCTION__, std::format("Tile cache error: {} [{}]", core::utf8_cast(sqlite3_errmsg(db)), sql));
	}

	// Wraps a statement for the length of one call. It either compiles its own SQL or borrows a
	// prepared handle, and in both cases leaves nothing bound behind it.
	class tile_stmt
	{
		sqlite3* _db = nullptr;
		sqlite3_stmt* _handle = nullptr;
		bool _owned = false;

	public:
		tile_stmt(sqlite3* db, const std::string_view sql) : _db(db), _owned(true)
		{
			if (sqlite3_prepare_v2(_db, sql.data(), static_cast<int>(sql.size()), &_handle, nullptr) != SQLITE_OK)
			{
				tile_db_error(_db, sql);
				_handle = nullptr;
			}
		}

		tile_stmt(sqlite3* db, sqlite3_stmt* handle) noexcept : _db(db), _handle(handle) {}

		tile_stmt(const tile_stmt&) = delete;
		tile_stmt& operator=(const tile_stmt&) = delete;

		~tile_stmt()
		{
			if (_handle == nullptr) return;

			if (_owned)
			{
				sqlite3_finalize(_handle);
			}
			else
			{
				sqlite3_reset(_handle);
				sqlite3_clear_bindings(_handle);
			}
		}

		bool is_valid() const { return _handle != nullptr; }

		void bind(const int i, const int64_t n) const
		{
			if (_handle != nullptr && sqlite3_bind_int64(_handle, i, n) != SQLITE_OK)
			{
				tile_db_error(_db, "sqlite3_bind_int64");
			}
		}

		void bind(const int i, const core::cspan cs) const
		{
			if (_handle != nullptr &&
			    sqlite3_bind_blob(_handle, i, cs.data, static_cast<int>(cs.size), SQLITE_STATIC) != SQLITE_OK)
			{
				tile_db_error(_db, "sqlite3_bind_blob");
			}
		}

		bool read() const
		{
			if (_handle == nullptr) return false;

			const auto result = sqlite3_step(_handle);

			if (result == SQLITE_ROW) return true;
			if (result != SQLITE_DONE) tile_db_error(_db, "sqlite3_step");

			return false;
		}

		void exec() const
		{
			while (read())
			{
			}
		}

		core::blob blob(const int i) const
		{
			if (_handle == nullptr) return {};

			const auto* const data = static_cast<const uint8_t*>(sqlite3_column_blob(_handle, i));
			const auto len = sqlite3_column_bytes(_handle, i);

			return data == nullptr ? core::blob{} : core::blob(data, data + len);
		}

		int64_t int64(const int i) const { return _handle == nullptr ? 0 : sqlite3_column_int64(_handle, i); }
	};

	constexpr std::string_view tile_schema_sql = "CREATE TABLE IF NOT EXISTS tiles ("
												 "id INTEGER PRIMARY KEY,"
												 "fetched INTEGER NOT NULL,"
												 "accessed INTEGER NOT NULL,"
												 "bytes BLOB NOT NULL);"
												 "CREATE INDEX IF NOT EXISTS idx_tiles_accessed ON tiles (accessed);";

	// One pass evicts at most this many rows so a prune cannot hold the tile thread for seconds.
	constexpr int prune_batch_rows = 512;
	constexpr int prune_max_batches = 8;
	constexpr int vacuum_batch_pages = 512;
	std::atomic_bool fail_next_commit_flag = false;

	bool tile_failure_allows_replacement(const int result)
	{
		switch (result & 0xff)
		{
		case SQLITE_CORRUPT:
		case SQLITE_NOTADB:
		case SQLITE_FORMAT:
		case SQLITE_ERROR: return true;
		default: return false;
		}
	}
}

bool tile_cache_test_seams::failure_allows_replacement(const int sqlite_result)
{
	return tile_failure_allows_replacement(sqlite_result);
}

void tile_cache_test_seams::fail_next_commit()
{
	fail_next_commit_flag.store(true);
}

bool tile_cache_test_seams::wrapper_transaction_active(const tile_cache_db& db)
{
	return db._in_transaction;
}

bool tile_cache_test_seams::sqlite_transaction_active(const tile_cache_db& db)
{
	return db._db != nullptr && sqlite3_get_autocommit(db._db.get()) == 0;
}

uint32_t tile_cache_test_seams::writes_since_prune(const tile_cache_db& db)
{
	return db._writes_since_prune;
}

core::file_path resolve_tile_cache_db_path()
{
	// Both caches are rebuildable, so they share the folder the index database uses.
	const auto base = app_cache_folder();

	if (!platform::exists(base))
	{
		platform::create_folder(base);
	}

	return base.combine_file("map-tiles-cache.db"sv);
}

tile_cache_db::~tile_cache_db()
{
	close();
}

bool tile_cache_db::is_db_thread() const
{
	return _db_thread_id == core::current_thread_id();
}

int tile_cache_db::exec(const std::string_view sql) const
{
	const auto result = sqlite3_exec(_db.get(), std::string(sql).c_str(), nullptr, nullptr, nullptr);

	if (result != SQLITE_OK)
	{
		tile_db_error(_db.get(), sql);
	}

	return result;
}

bool tile_cache_db::last_failure_allows_replacement() const
{
	return tile_failure_allows_replacement(_last_open_result);
}

bool tile_cache_db::commit_transaction()
{
	if (!_in_transaction) return true;

	if (fail_next_commit_flag.exchange(false))
	{
		tile_db_error(_db.get(), "COMMIT fault injection"sv);
		if (sqlite3_get_autocommit(_db.get()) == 0)
		{
			exec("ROLLBACK"sv);
		}

		_in_transaction = false;
		return false;
	}

	const auto result = exec("COMMIT"sv);
	if (result == SQLITE_OK)
	{
		_in_transaction = false;
		return true;
	}

	if (sqlite3_get_autocommit(_db.get()) == 0)
	{
		exec("ROLLBACK"sv);
	}

	_in_transaction = false;
	return false;
}

int64_t tile_cache_db::pragma_value(const std::string_view pragma) const
{
	if (_db == nullptr) return 0;

	const tile_stmt statement(_db.get(), pragma);
	return statement.read() ? statement.int64(0) : 0;
}

bool tile_cache_db::connect_and_prepare()
{
	_last_open_result = SQLITE_OK;

	sqlite3* opened = nullptr;
	const auto open_result = sqlite3_open(std::bit_cast<const char*>(_db_path.str().c_str()), &opened);
	// Held even where the open failed, which the connection's deleter still closes.
	_db.reset(opened);

	if (open_result != SQLITE_OK)
	{
		_last_open_result = _db == nullptr ? SQLITE_NOMEM : sqlite3_errcode(_db.get());
		core::log(__FUNCTION__, std::format("Failed to open tile cache: {}",
		                                    _db ? core::utf8_cast(sqlite3_errmsg(_db.get())) : "out of memory"));
		return false;
	}

	sqlite3_busy_timeout(_db.get(), 1000);

	// auto_vacuum only takes hold on a database that has no schema yet, and it is what lets a prune
	// hand pages back to the filesystem instead of leaving a file that only ever grows.
	if ((_last_open_result = exec("PRAGMA auto_vacuum=INCREMENTAL;"sv)) != SQLITE_OK) return false;

	exec("PRAGMA journal_mode=WAL;"sv);

	if ((_last_open_result = exec("PRAGMA cache_size=-2048; PRAGMA trusted_schema=OFF;"sv)) != SQLITE_OK) return false;
	if ((_last_open_result = exec(tile_schema_sql)) != SQLITE_OK) return false;
	if ((_last_open_result = exec("PRAGMA user_version=1;"sv)) != SQLITE_OK) return false;

	const auto prepare = [this](statement_ptr& handle, const std::string_view sql)
	{
		sqlite3_stmt* prepared = nullptr;

		if (sqlite3_prepare_v2(_db.get(), sql.data(), static_cast<int>(sql.size()), &prepared, nullptr) != SQLITE_OK)
		{
			_last_open_result = sqlite3_errcode(_db.get());
			tile_db_error(_db.get(), sql);
			handle.reset();
			return false;
		}

		handle.reset(prepared);
		return true;
	};

	return prepare(_load, "SELECT bytes FROM tiles WHERE id = ?1"sv) &&
	       prepare(_store, "INSERT INTO tiles (id, fetched, accessed, bytes) VALUES (?1, ?2, ?2, ?3) "
	                       "ON CONFLICT(id) DO UPDATE SET fetched = ?2, accessed = ?2, bytes = ?3"sv) &&
	       prepare(_touch, "UPDATE tiles SET accessed = ?2 WHERE id = ?1"sv);
}

void tile_cache_db::delete_database_files() const
{
	if (!platform::exists(_db_path)) return;

	if (platform::delete_file(_db_path).success())
	{
		// A leftover write-ahead log is replayed into whatever file appears next, which would restore
		// the very content that could not be read.
		for (const auto suffix : {"-wal"sv, "-shm"sv})
		{
			const std::string sibling_name = std::string(_db_path.name()) + std::string(suffix);
			const auto sibling = core::file_path(_db_path.folder(), std::string_view(sibling_name));

			if (platform::exists(sibling))
			{
				platform::delete_file(sibling);
			}
		}
	}
}

void tile_cache_db::open(core::file_path path)
{
	sqlite3_initialize();

	_db_thread_id = core::current_thread_id();
	_db_path = path;

	if (connect_and_prepare()) return;

	// Rebuildable tiles justify replacing bytes this build cannot use, but a transient prepare or
	// I/O failure is not evidence that the healthy cache should be deleted.
	if (!last_failure_allows_replacement())
	{
		close();
		core::log(__FUNCTION__, "Tile cache unavailable - map tiles will be fetched this session"sv);
		return;
	}

	close();
	delete_database_files();

	if (connect_and_prepare()) return;

	close();
	core::log(__FUNCTION__, "Tile cache unavailable - map tiles will be fetched each session"sv);
}

void tile_cache_db::connection_close::operator()(sqlite3* const db) const noexcept
{
	if (sqlite3_close_v2(db) != SQLITE_OK) tile_db_error(db, "sqlite3_close_v2"sv);
}

void tile_cache_db::statement_finalize::operator()(sqlite3_stmt* const statement) const noexcept
{
	sqlite3_finalize(statement);
}

void tile_cache_db::close()
{
	if (_db == nullptr) return;
	core::assert_true(is_db_thread());

	try
	{
		flush();
	}
	catch (const std::exception& e)
	{
		core::log(__FUNCTION__, e.what());
	}

	// The statements go before the connection they were prepared on.
	_load.reset();
	_store.reset();
	_touch.reset();
	_db.reset();
	_touched.clear();
	_in_transaction = false;
}

void tile_cache_db::begin()
{
	if (_db != nullptr && !_in_transaction)
	{
		_in_transaction = exec("BEGIN TRANSACTION"sv) == SQLITE_OK;
	}
}

core::blob tile_cache_db::load(const int64_t key)
{
	if (_db == nullptr) return {};

	core::assert_true(is_db_thread());

	const tile_stmt statement(_db.get(), _load.get());
	statement.bind(1, key);

	auto result = statement.read() ? statement.blob(0) : core::blob{};

	if (!result.empty())
	{
		_touched.push_back(key);
	}

	return result;
}

void tile_cache_db::store(const int64_t key, const core::cspan data)
{
	store(key, data, core::utc_now());
}

void tile_cache_db::store(const int64_t key, const core::cspan data, const core::date_t when)
{
	if (_db == nullptr || data.empty()) return;

	core::assert_true(is_db_thread());

	begin();

	const tile_stmt statement(_db.get(), _store.get());
	statement.bind(1, key);
	statement.bind(2, static_cast<int64_t>(when.to_int64()));
	statement.bind(3, data);
	statement.exec();

	++_writes_since_prune;
}

void tile_cache_db::flush()
{
	if (_db == nullptr) return;

	core::assert_true(is_db_thread());

	if (!_touched.empty())
	{
		begin();

		const auto now = static_cast<int64_t>(core::utc_now().to_int64());

		for (const auto key : _touched)
		{
			const tile_stmt statement(_db.get(), _touch.get());
			statement.bind(1, key);
			statement.bind(2, now);
			statement.exec();
		}

		_touched.clear();
	}

	if (!commit_transaction()) return;

	if (_writes_since_prune >= prune_write_interval)
	{
		prune();
	}
}

void tile_cache_db::prune()
{
	prune(max_unused_days, max_bytes);
}

void tile_cache_db::prune(const uint32_t unused_days, const int64_t max_size_bytes)
{
	if (_db == nullptr) return;

	core::assert_true(is_db_thread());

	if (!commit_transaction()) return;

	const auto now = static_cast<int64_t>(core::utc_now().to_int64());
	const auto days = [now](const uint32_t count)
	{
		const auto span = static_cast<int64_t>(count) * static_cast<int64_t>(core::date_t::intervals_per_day);
		return now > span ? now - span : int64_t{0};
	};

	// Everything fetched after this instant is inside the retention the tile policy asks for and is
	// off limits to both passes below, however large the cache has grown.
	const auto protected_after = days(min_retention_days);

	auto remaining_rows = prune_batch_rows * prune_max_batches;

	{
		const tile_stmt statement(
			_db.get(),
			"DELETE FROM tiles WHERE id IN (SELECT id FROM tiles WHERE accessed < ?1 AND fetched < ?2 LIMIT ?3)"sv);
		statement.bind(1, days(unused_days));
		statement.bind(2, protected_after);
		statement.bind(3, remaining_rows);
		statement.exec();
		remaining_rows -= std::clamp(sqlite3_changes(_db.get()), 0, remaining_rows);
	}

	for (auto pass = 0; pass < prune_max_batches && remaining_rows > 0 && used_bytes() > max_size_bytes; ++pass)
	{
		const auto rows = std::min(prune_batch_rows, remaining_rows);
		const tile_stmt statement(
			_db.get(),
			"DELETE FROM tiles WHERE id IN (SELECT id FROM tiles WHERE fetched < ?1 ORDER BY accessed LIMIT ?2)"sv);
		statement.bind(1, protected_after);
		statement.bind(2, rows);
		statement.exec();

		// Nothing left to give: what remains is all inside the retention window.
		const auto changed = sqlite3_changes(_db.get());
		if (changed == 0) break;
		remaining_rows -= std::clamp(changed, 0, remaining_rows);
	}

	exec(std::format("PRAGMA incremental_vacuum({});", vacuum_batch_pages));
	_writes_since_prune = remaining_rows == 0 ? prune_write_interval : 0;
}

int64_t tile_cache_db::count() const
{
	if (_db == nullptr) return 0;

	const tile_stmt statement(_db.get(), "SELECT count(*) FROM tiles"sv);
	return statement.read() ? statement.int64(0) : 0;
}

// Pages the content actually occupies. The free list is excluded because a prune only returns those
// pages at the incremental vacuum, and counting them would make each pass look like it achieved
// nothing.
int64_t tile_cache_db::used_bytes() const
{
	const auto page_size = pragma_value("PRAGMA page_size"sv);
	const auto pages = pragma_value("PRAGMA page_count"sv) - pragma_value("PRAGMA freelist_count"sv);

	return pages > 0 ? pages * page_size : 0;
}
