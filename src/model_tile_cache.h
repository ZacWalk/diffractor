// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SQLite-backed store for downloaded map tiles. Keeps every tile in one
// map-tiles-cache.db rather than one file per tile, and prunes it by age and size.
// The connection is owned by the map-tile database thread; no other thread may touch it.

#pragma once

struct sqlite3;
struct sqlite3_stmt;
class tile_cache_db;

namespace tile_cache_test_seams
{
	bool failure_allows_replacement(int sqlite_result);
	void fail_next_commit();
	bool wrapper_transaction_active(const tile_cache_db& db);
	bool sqlite_transaction_active(const tile_cache_db& db);
	uint32_t writes_since_prune(const tile_cache_db& db);
}

// Packs a slippy-map tile address into the rowid the tile store is keyed by. Zoom never exceeds 18,
// so x and y stay below 2^20 and the whole address fits in a positive 64-bit integer - which makes
// the lookup a rowid seek and keeps the PNG in the table leaf.
constexpr int64_t map_tile_db_key(const int z, const int x, const int y) noexcept
{
	return (static_cast<int64_t>(z) << 40) | (static_cast<int64_t>(x) << 20) | static_cast<int64_t>(y);
}

// The most tiles downloaded at once, and the map workers: twice as many, so a tile read from the store is
// decoded while every download waits on the network.
constexpr int map_tile_downloads = 2;
constexpr int map_tile_workers = map_tile_downloads * 2;

// Where the tile database lives: the app cache-data folder, the same place the index database
// (diffractor-cache.db) is opened from, so both rebuildable caches sit together.
core::file_path resolve_tile_cache_db_path();

class tile_cache_db final : public core::no_copy
{
	// The connection and the statements prepared on it, each closed by its own deleter: the statements, declared
	// after the connection, go before it.
	struct connection_close
	{
		void operator()(sqlite3* db) const noexcept;
	};
	struct statement_finalize
	{
		void operator()(sqlite3_stmt* statement) const noexcept;
	};
	using statement_ptr = std::unique_ptr<sqlite3_stmt, statement_finalize>;

	core::file_path _db_path;
	uint32_t _db_thread_id = 0;
	std::unique_ptr<sqlite3, connection_close> _db;

	statement_ptr _load;
	statement_ptr _store;
	statement_ptr _touch;
	int _last_open_result = 0;

	// Reads are the common case and must not each cost a commit, so the accessed stamps they earn
	// are collected here and written with the batch the worker thread is already draining.
	std::vector<int64_t> _touched;

	bool _in_transaction = false;
	uint32_t _writes_since_prune = 0;

	bool connect_and_prepare();
	bool last_failure_allows_replacement() const;
	void delete_database_files() const;
	void begin();
	bool commit_transaction();
	int exec(std::string_view sql) const;
	int64_t pragma_value(std::string_view pragma) const;

public:
	// The OpenStreetMap tile usage policy requires clients to keep what they download; nothing
	// fetched inside this window is ever evicted, whatever the cache is costing.
	static constexpr uint32_t min_retention_days = 7;
	static constexpr uint32_t max_unused_days = 30;
	static constexpr int64_t max_bytes = 256ll * 1024 * 1024;
	static constexpr uint32_t prune_write_interval = 256;

	tile_cache_db() = default;
	~tile_cache_db();

	bool is_db_thread() const;
	bool is_open() const { return _db != nullptr; }
	const core::file_path& path() const { return _db_path; }

	// Opens, or replaces and reopens a file this build cannot use. A cache that cannot be opened at
	// all leaves every call below a no-op, so the map falls back to fetching each session.
	void open(core::file_path path);
	void close();

	// Empty when absent. A hit stamps the tile as used, which is what the size prune orders by.
	core::blob load(int64_t key);
	void store(int64_t key, core::cspan data);
	void store(int64_t key, core::cspan data, core::date_t when);

	// Commits the batch the worker just drained and runs a prune when writes have earned one.
	void flush();

	void prune();
	void prune(uint32_t unused_days, int64_t max_size_bytes);

	int64_t count() const;
	int64_t used_bytes() const;

	friend bool tile_cache_test_seams::wrapper_transaction_active(const tile_cache_db& db);
	friend bool tile_cache_test_seams::sqlite_transaction_active(const tile_cache_db& db);
	friend uint32_t tile_cache_test_seams::writes_since_prune(const tile_cache_db& db);
};
