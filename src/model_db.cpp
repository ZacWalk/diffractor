// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SQLite database layer. Manages persistent storage of indexed file metadata,
// thumbnails, and application state using SQLite database.

#include "pch.h"

#include <sqlite3.h>

#include "files.h"
#include "model_db.h"
#include "av_tracker.h"

#include "model.h"
#include "model_db_faces.h"
#include "model_db_pack.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "crypto_sha.h"

static std::atomic<int> db_fails = 0;

inline void db_trace_error(sqlite3* db, const std::string_view sql)
{
	const auto code = sqlite3_errcode(db);
	core::log(__FUNCTION__, std::format("Database error: {} [{}]", core::utf8_cast(sqlite3_errmsg(db)), sql));

	// Only count faults that say the database itself is unhealthy. Contention and cancellation
	// are normal under load, and counting them left has_errors() permanently true, which
	// recommends deleting a database that is perfectly good.
	switch (code)
	{
	case SQLITE_BUSY:
	case SQLITE_LOCKED:
	case SQLITE_INTERRUPT:
	case SQLITE_CONSTRAINT: break;
	default: db_fails.fetch_add(1); break;
	}
}

inline int db_exec(sqlite3* db, const std::string& sql)
{
	const auto result = sqlite3_exec(db, std::bit_cast<const char*>(sql.c_str()), nullptr, nullptr, nullptr);

	if (SQLITE_OK != result)
	{
		db_trace_error(db, sql);
	}

	return result;
}

void sqlite_connection_close::operator()(sqlite3* const db) const noexcept
{
	// close_v2 lets go of the connection even with statements still outstanding, which finish it once they go.
	if (sqlite3_close_v2(db) != SQLITE_OK) db_trace_error(db, "sqlite3_close_v2"sv);
}

class db_statement
{
	sqlite3* _db;
	sqlite3_stmt* _handle;

public:
	db_statement(sqlite3* db, const std::string& sql) : _db(db), _handle(nullptr) { compile(sql); }

	~db_statement()
	{
		if (_handle != nullptr)
		{
			const int ret = sqlite3_finalize(_handle);
			_handle = nullptr;

			if (ret != SQLITE_OK) db_trace_error(_db, "sqlite3_finalize");
		}
	}

	void compile(const std::string_view sql)
	{
		const int ret = sqlite3_prepare_v2(_db, std::bit_cast<const char*>(sql.data()), static_cast<int>(sql.size()),
		                                   &_handle, nullptr);

		if (ret != SQLITE_OK) db_trace_error(_db, "sqlite3_prepare_v2");
	}

	// False when the statement failed to compile. Every accessor below is then a silent no-op,
	// so a caller that must not mistake "no rows" for "could not ask" has to check this.
	bool is_valid() const { return _handle != nullptr; }

	void bind(const int i, const std::string_view v) const
	{
		if (_handle != nullptr)
		{
			const int ret = sqlite3_bind_text(_handle, i, std::bit_cast<const char*>(v.data()),
			                                  static_cast<int>(v.size()), SQLITE_STATIC);

			if (ret != SQLITE_OK) db_trace_error(_db, std::format("sqlite3_bind_text {} {}", i, v));
		}
	}

	void bind(const int i, const int32_t n) const
	{
		if (_handle != nullptr)
		{
			const int ret = sqlite3_bind_int(_handle, i, n);

			if (ret != SQLITE_OK) db_trace_error(_db, std::format("sqlite3_bind_int {} {}", i, n));
		}
	}

	void bind(const int i, const uint32_t n) const
	{
		if (_handle != nullptr)
		{
			// Check for overflow before casting
			if (n > static_cast<uint32_t>(INT_MAX))
			{
				db_trace_error(_db, std::format("sqlite3_bind_int overflow: {}", n));
				return;
			}

			const int ret = sqlite3_bind_int(_handle, i, static_cast<int>(n));

			if (ret != SQLITE_OK) db_trace_error(_db, std::format("sqlite3_bind_int {} {}", i, n));
		}
	}

	void bind(const int i, const double n) const
	{
		if (_handle != nullptr)
		{
			const int ret = sqlite3_bind_double(_handle, i, n);

			if (ret != SQLITE_OK) db_trace_error(_db, std::format("sqlite3_bind_double {} {}", i, n));
		}
	}

	void bind(const int i, const int64_t n) const
	{
		if (_handle != nullptr)
		{
			const int ret = sqlite3_bind_int64(_handle, i, n);

			if (ret != SQLITE_OK) db_trace_error(_db, std::format("sqlite3_bind_int64 {} {}", i, n));
		}
	}

	void bind(const int i, const uint64_t n) const
	{
		if (_handle != nullptr)
		{
			// Check for overflow before casting
			if (n > static_cast<uint64_t>(LLONG_MAX))
			{
				db_trace_error(_db, std::format("sqlite3_bind_int64 overflow: {}", n));
				return;
			}

			const int ret = sqlite3_bind_int64(_handle, i, static_cast<sqlite3_int64>(n));

			if (ret != SQLITE_OK) db_trace_error(_db, std::format("sqlite3_bind_int64 {} {}", i, n));
		}
	}

	void bind(const int i, const core::cspan cs) const
	{
		if (_handle != nullptr && !cs.empty())
		{
			const int ret = sqlite3_bind_blob(_handle, i, cs.data, static_cast<int>(cs.size), SQLITE_STATIC);

			if (ret != SQLITE_OK) db_trace_error(_db, std::format("sqlite3_bind_blob {}", i));
		}
	}

	void bind_null(const int i) const
	{
		if (_handle != nullptr)
		{
			if (sqlite3_bind_null(_handle, i) != SQLITE_OK) db_trace_error(_db, std::format("sqlite3_bind_null {}", i));
		}
	}

	void reset() const
	{
		if (_handle != nullptr)
		{
			if (sqlite3_reset(_handle) != SQLITE_OK) db_trace_error(_db, "sqlite3_reset");

			if (sqlite3_clear_bindings(_handle) != SQLITE_OK) db_trace_error(_db, "sqlite3_clear_bindings");
		}
	}

	bool read(const bool checked = false) const
	{
		if (_handle != nullptr)
		{
			const int result = sqlite3_step(_handle);

			switch (result)
			{
			case SQLITE_ROW: return true;
			case SQLITE_DONE: return false;
			default:
				db_trace_error(_db, "sqlite3_step");
				if (checked)
					throw app_exception(
						std::format("Failed to read cached properties: {}", core::utf8_cast(sqlite3_errmsg(_db))));
			}
		}
		else if (checked)
		{
			throw app_exception("Cached-property query is not prepared"s);
		}

		return false;
	}

	bool read_checked() const { return read(true); }

	void exec() const
	{
		while (read())
		{
		}
	}

	int int32(const int i) const
	{
		if (_handle != nullptr)
		{
			return sqlite3_column_int(_handle, i);
		}
		return 0;
	}

	int64_t int64(const int i) const
	{
		if (_handle != nullptr)
		{
			return sqlite3_column_int64(_handle, i);
		}
		return 0;
	}

	std::string text(const int i) const
	{
		if (_handle != nullptr)
		{
			const auto* text_ptr = sqlite3_column_text(_handle, i);
			if (text_ptr != nullptr)
			{
				return std::string(std::bit_cast<const char*>(text_ptr));
			}
		}
		return {};
	}

	core::blob blob(const int i) const
	{
		const auto bytes = data(i);
		return {bytes.data, bytes.data + bytes.size};
	}

	core::cspan data(const int i) const
	{
		if (_handle == nullptr) return {nullptr, 0};

		// sqlite3_column_blob answers null for a null column, for a zero-length blob, and for an
		// allocation failure - and only the last of those still reports a length. Taking that length
		// on trust would build a range over a pointer that does not exist.
		const auto* const data_ptr = static_cast<const uint8_t*>(sqlite3_column_blob(_handle, i));

		if (data_ptr == nullptr) return {nullptr, 0};

		// The length is read after the value, as sqlite documents: asking first can convert the
		// column and change what the value call then returns.
		return {data_ptr, static_cast<size_t>(sqlite3_column_bytes(_handle, i))};
	}

	core::cspan data_checked(const int i) const
	{
		if (!_handle) throw app_exception("Cached-property query is not prepared"s);
		const auto value = data(i);
		if (!value.data && sqlite3_errcode(_db) == SQLITE_NOMEM)
		{
			db_trace_error(_db, "sqlite3_column_blob");
			throw app_exception("Failed to read cached-property bytes"s);
		}
		return value;
	}

	// Distinguishes a column an upgrade added but never filled from one holding zero, which the
	// typed readers cannot: both answer 0.
	bool is_null(const int i) const { return _handle == nullptr || sqlite3_column_type(_handle, i) == SQLITE_NULL; }
};

class transaction
{
	sqlite3* _db;
	bool _acquired;

public:
	transaction(sqlite3* db, const bool start = true) : _db(db), _acquired(false)
	{
		if (start)
		{
			const int ret = db_exec(_db, "BEGIN TRANSACTION"s);
			_acquired = ret == SQLITE_OK;
		}
	}

	~transaction() noexcept
	{
		if (_acquired)
		{
			try
			{
				if (db_exec(_db, "COMMIT"s) != SQLITE_OK)
				{
					// A COMMIT that failed leaves the transaction open on a connection that outlives
					// this object, and every later BEGIN then fails with "cannot start a transaction
					// within a transaction" - so nothing the session writes from here on is ever
					// committed. Rolling back closes it: this batch is lost, the rest are not.
					db_exec(_db, "ROLLBACK"s);
				}
			}
			catch (...)
			{
				// Log error but don't throw from destructor
				try
				{
					db_trace_error(_db, "COMMIT failed in destructor");
				}
				catch (...)
				{
					// formatting the diagnostic must not terminate the process
				}
			}

			_acquired = false;
		}
	}

	bool acquired() const { return _acquired; }

	bool commit()
	{
		if (!_acquired) return false;
		const auto result = db_exec(_db, "COMMIT"s);
		if (result == SQLITE_OK)
		{
			_acquired = false;
			return true;
		}
		rollback();
		return false;
	}

	void rollback() noexcept
	{
		if (!_acquired) return;
		try
		{
			db_exec(_db, "ROLLBACK"s);
		}
		catch (...)
		{
		}
		_acquired = false;
	}
};

core_assert_pod(item_import);
core_assert_move_only(db_item_t);
core_assert_move_only(item_db_write);

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

database::database(index_state& s) : _state(s)
{
}

database::~database()
{
	close();
	close_faces();
}

void database::open(const core::folder_path folder, const std::string_view file_name)
{
	sqlite3_initialize();

	core::scope_locked_inc l(_state.searching);
	_db_thread_id = core::current_thread_id();
	_db_path = core::file_path(folder, file_name, ".db");
	open();
}

static std::string load_create_sql()
{
	auto sql = load_app_resource(app_resource::sql);
	return std::string(std::bit_cast<const char*>(sql.data()), sql.size());
}

// Bump when a release changes what a scan records, so cached metadata written by an older build
// can no longer be trusted. 1: scanning stopped storing reverse-geocoded place text as though a
// file had carried it, and older rows cannot be told apart from genuine stored text.
// 2: dates became the date pack, which records which tag each date came from. A pre-pack row can
// still answer, at low authority, so this invalidation only asks for a re-scan.
// 3: the panorama declaration a file carries in GPano is recorded. Version 2 was stamped before
// that landed, so a branch build already carries rows a re-scan has never filled - and @panorama
// under-reports silently until each file happens to be touched. The row still answers meanwhile,
// so this is a re-scan request too.
// 4: audio channel count joined the serialized cache record and sample rate widened past 16 bits.
// Existing rows still answer with unrelated metadata, so only their scan stamp is cleared.
// 5: audio and video are read by libfiles in Diffractor's own terms - short codec names, a pixel format
// as chroma and depth, the coded sample type - and FFmpeg only where libfiles cannot. Rows written
// before still answer meanwhile, so audio and video items are only asked to be re-scanned, as for 4.
// 6: values read from a video's name - show, title, season, episode, year - are derived as each row loads
// and never stored, and a track, disc or episode number with no total is stored. Older rows hold the old
// name reading as though the file carried it, and lack those numbers, so audio and video items are asked
// to be re-scanned, as for 5; they still answer meanwhile.
// 7: a tracker module's comment is its song message alone. Where a module has none, libopenmpt stands its
// sample and instrument names in for one, and those were stored as though the file carried them - the panel
// that lists the names showed them twice. Tracker modules are asked to be re-scanned; they answer meanwhile.
// 8: what a picture or a video is coded as - its colour profile, HDR, bit depth, frame rate, animation and
// transparency - joined the record, and Commodore images were indexed by their listing. Pictures and videos are
// asked to be re-scanned, and answer meanwhile; a Commodore image, never scanned before, is read when the index
// next reaches it.
// 9: whom a picture's metadata names, and where its face regions are (docs/faces.md#21-reading-names), joined
// the record. Pictures are asked to be re-scanned, and answer meanwhile.
constexpr int db_metadata_version = 9;

// What each version since 3 changed in the cached record, by the kinds of file it changed it for. An upgrade from
// before a version asks those files alone to be read again, while their rows answer meanwhile. A new version adds
// its row here - a test holds the last row to db_metadata_version, so one cannot be forgotten - and a release that
// corrects how something is read never has to read the whole collection again.
struct metadata_change
{
	int version;
	bool (*admits)(std::string_view name);
};

static constexpr std::array<metadata_change, 6> metadata_changes{{
	{4, database::is_audio_or_video_metadata},
	{5, database::is_audio_or_video_metadata},
	{6, database::is_audio_or_video_metadata},
	{7, database::is_tracker_module},
	{8, database::is_picture_or_video},
	{9, database::is_picture},
}};

// Only the metadata is dropped. Thumbnails, hashes, playback positions, and import history
// stay, so the re-index re-reads files but never re-encodes a thumbnail.
// Stamping the version over an invalidation that failed would mark metadata this build cannot
// trust as upgraded, and nothing would ever re-read it. The update is one statement, so a
// failure leaves the rows untouched and the older version stamp in place to retry.
bool database::invalidate_cached_metadata() const
{
	return db_exec(_db.get(), "UPDATE item_properties SET properties = NULL, last_scanned = NULL;"s) == SQLITE_OK;
}

// The date pack needs the file re-read, but the row it replaces is still usable in the meantime, so
// `properties` is kept and only `last_scanned` is cleared. Search, grouping and the timeline answer
// from the legacy dates until the incremental scan reaches each file.
// One statement, for the same reason as the invalidation above: a row-by-row pass that skipped the
// types carrying no metadata would have to materialise the whole table to test each name, could
// half-succeed without saying so, and would save less than re-reading those types costs.
bool database::request_date_pack_rescan() const
{
	return db_exec(_db.get(), "UPDATE item_properties SET last_scanned = NULL;"s) == SQLITE_OK;
}

bool database::request_rescan(const std::function<bool(std::string_view name)>& admits) const
{
	std::vector<std::pair<std::string, core::cached>> rows;

	{
		const db_statement items(_db.get(), "select folder, name from item_properties where properties IS NOT NULL"s);
		if (!items.is_valid()) return false;

		while (items.read())
		{
			const auto name = core::cache(items.text(1));
			if (admits(name)) rows.emplace_back(items.text(0), name);
		}
	}

	transaction t(_db.get());
	const db_statement update(_db.get(), "UPDATE item_properties SET last_scanned = NULL where folder=? and name=?"s);

	for (const auto& [folder, name] : rows)
	{
		update.bind(1, folder);
		update.bind(2, name);
		update.exec();
		update.reset();
	}

	return t.commit();
}

// The files whose cached metadata some version after `stored_version` changed, so an upgrade from it asks those
// alone to be read again, in one pass over the table.
bool database::request_rescan_since(const int stored_version) const
{
	return request_rescan([stored_version](const std::string_view name)
	{
		return std::ranges::any_of(metadata_changes, [stored_version, name](const metadata_change& change)
		{ return change.version > stored_version && change.admits(name); });
	});
}

std::vector<int> database_test_seams::metadata_change_versions()
{
	std::vector<int> result;
	result.reserve(metadata_changes.size());
	for (const auto& change : metadata_changes) result.push_back(change.version);
	return result;
}

int database_test_seams::metadata_version()
{
	return db_metadata_version;
}

bool database::is_audio_or_video_metadata(const std::string_view name)
{
	const auto* const ft = files::file_type_from_name(name);
	return ft->has_trait(file_traits::music_metadata) || ft->has_trait(file_traits::video_metadata) ||
	       ft->has_trait(file_traits::av);
}

bool database::is_tracker_module(const std::string_view name)
{
	return is_tracker_extension(name.substr(core::find_ext(name)));
}

bool database::is_picture_or_video(const std::string_view name)
{
	const auto* const ft = files::file_type_from_name(name);
	return ft->has_trait(file_traits::bitmap) || ft->has_trait(file_traits::video_metadata);
}

bool database::is_picture(const std::string_view name)
{
	return files::file_type_from_name(name)->has_trait(file_traits::bitmap);
}

void database::upgrade_cached_metadata()
{
	core::assert_true(is_db_thread());

	int stored_version = 0;

	{
		const db_statement user_version(_db.get(), "PRAGMA user_version"s);
		if (user_version.read()) stored_version = user_version.int32(0);
	}

	// A cache written by a build newer than this one, which is what rolling a release back leaves
	// behind. The rows stay readable - the record framing and the date pack are both built to be -
	// so nothing is dropped. What has to change is the stamp: leaving it above our own would mean
	// that going forward again finds a version it has already satisfied and skips the upgrade it
	// owed, silently trusting rows this build has since rewritten in an older shape. Stamping it
	// down costs one background re-scan per direction change and keeps the number meaningful.
	if (stored_version > db_metadata_version)
	{
		db_exec(_db.get(), std::format("PRAGMA user_version = {};", db_metadata_version));

		core::log(__FUNCTION__, std::format("Cached metadata was written by a newer build: version {} -> {}",
		                                    stored_version, db_metadata_version));
		return;
	}

	if (stored_version == db_metadata_version)
	{
		return;
	}

	// Version 1 rows can answer while they wait for the re-scan: they predate the pack and carry the two
	// plain date records this build still reads. Version 2 was stamped mid-branch against an unversioned
	// pack, which this build refuses and which has no legacy copy beside it, so keeping those rows would
	// leave every one of them dateless until a scan happened to reach it. Every version since changed what
	// some kinds of file record, so only the files a version since the stored one changed are asked to be
	// read again: a version is never a full re-index, and the face records the rows carry are kept.
	const auto upgraded = stored_version == 1 ? request_date_pack_rescan()
	                      : stored_version >= 3 && stored_version < db_metadata_version
	                          ? request_rescan_since(stored_version)
	                          : invalidate_cached_metadata();

	if (!upgraded)
	{
		core::log(__FUNCTION__,
		          std::format("Failed to invalidate cached metadata written by version {}", stored_version));
		return;
	}

	db_exec(_db.get(), std::format("PRAGMA user_version = {};", db_metadata_version));

	core::log(__FUNCTION__,
	          std::format("Cached metadata invalidated: version {} -> {}", stored_version, db_metadata_version));
}

// Memory-mapped reads replace a syscall and a page copy with a page fault. Measured 1.7-1.8x on
// random thumbnail reads, which is where nearly all of this database's bytes are. 32-bit builds get
// none: their 2 GB address space is already the scarce resource next to decoded images.
constexpr int64_t db_mmap_size = sizeof(void*) >= 8 ? 64LL << 20 : 0;

// True only for codes that mean the file itself cannot be read as a database. Busy, locked, I/O,
// permission, and disk-full faults are environmental: the database is probably intact and
// replacing it would destroy a cache that is perfectly good.
static bool is_unusable_db_file(const int result)
{
	switch (result & 0xff)
	{
	case SQLITE_CORRUPT:
	case SQLITE_NOTADB:
	case SQLITE_FORMAT: return true;
	default: return false;
	}
}

bool database_test_seams::schema_failure_allows_replacement(const int sqlite_result)
{
	return sqlite_result == SQLITE_ERROR || is_unusable_db_file(sqlite_result);
}

static std::atomic<int> fail_next_journal_probe_step_result = SQLITE_OK;

int database_test_seams::set_journal_mode(sqlite3* db, const std::string_view requested)
{
	const auto sql = std::format("PRAGMA journal_mode = {}", requested);
	sqlite3_stmt* handle = nullptr;
	const auto prepare_result = sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &handle, nullptr);

	if (prepare_result != SQLITE_OK)
	{
		if (handle) sqlite3_finalize(handle);
		core::log(__FUNCTION__, std::format("Failed to prepare journal mode: {}", core::utf8_cast(sqlite3_errmsg(db))));
		return sqlite3_extended_errcode(db);
	}

	const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> journal_mode(handle, sqlite3_finalize);
	const auto step_result = sqlite3_step(journal_mode.get());

	if (step_result != SQLITE_ROW)
	{
		core::log(__FUNCTION__, std::format("Failed to set journal mode: {}", core::utf8_cast(sqlite3_errmsg(db))));
		return sqlite3_extended_errcode(db);
	}

	const auto* const text = sqlite3_column_text(journal_mode.get(), 0);
	const auto actual = text == nullptr ? std::string{} : std::string(reinterpret_cast<const char*>(text));
	if (core::icmp(actual, requested) != 0)
	{
		core::log(__FUNCTION__, std::format("Requested journal mode '{}' but SQLite selected '{}'", requested, actual));
		return SQLITE_CANTOPEN;
	}

	return SQLITE_OK;
}

int database_test_seams::probe_journal_mode(sqlite3* db)
{
	sqlite3_stmt* handle = nullptr;
	constexpr std::string_view sql = "SELECT count(*) FROM sqlite_schema"sv;
	const auto prepare_result = sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &handle, nullptr);

	if (prepare_result != SQLITE_OK)
	{
		if (handle) sqlite3_finalize(handle);
		core::log(__FUNCTION__,
		          std::format("Failed to prepare journal probe: {}", core::utf8_cast(sqlite3_errmsg(db))));
		return sqlite3_extended_errcode(db);
	}

	const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> probe(handle, sqlite3_finalize);
	auto step_result = fail_next_journal_probe_step_result.exchange(SQLITE_OK);
	if (step_result == SQLITE_OK) step_result = sqlite3_step(probe.get());
	if (step_result == SQLITE_ROW) return SQLITE_OK;

	core::log(__FUNCTION__, std::format("Journal probe failed: {}", core::utf8_cast(sqlite3_errmsg(db))));
	return step_result == SQLITE_DONE ? SQLITE_ERROR : step_result;
}

void database_test_seams::fail_next_journal_probe(const int sqlite_result)
{
	fail_next_journal_probe_step_result.store(sqlite_result);
}

enum class schema_check_result
{
	usable,
	incompatible,
	environmental_failure,
};

// WAL keeps its index in a memory-mapped -shm file shared between processes. Network shares, and
// some virtualised or redirected profile filesystems, cannot provide one, and the failure arrives
// as an I/O or open error on the first statement that needs a write transaction.
static bool is_shared_memory_failure_result(const int result)
{
	switch (result)
	{
	case SQLITE_CANTOPEN:
	case SQLITE_IOERR_SHMOPEN:
	case SQLITE_IOERR_SHMSIZE:
	case SQLITE_IOERR_SHMLOCK:
	case SQLITE_IOERR_SHMMAP: return true;
	default: return false;
	}
}

// Every column this build names, one statement per table. These are compiled and discarded, never
// run. A file whose schema cannot answer them is not one this build can use: the index select
// would fail to prepare and load an empty index without saying so.
static schema_check_result schema_is_usable(sqlite3* db)
{
	static constexpr std::string_view statements[] = {
		"select folder, name, properties, hash, media_position, flag, crc, last_scanned, last_indexed from item_properties",
		// Named separately so a half-applied perceptual-hash upgrade is caught here, where replacing
		// the database is still an option, rather than by the index load throwing.
		"select phash, phash90, phash180, phash270 from item_properties",
		"select folder, name, bitmap, cover_art, last_scanned from item_thumbnails",
		"select key, created_date, value from web_service_cache",
		"select name, modified, size, imported from item_imports",
	};

	for (const auto sql : statements)
	{
		sqlite3_stmt* handle = nullptr;
		const auto result = sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &handle, nullptr);
		sqlite3_finalize(handle);

		if (result != SQLITE_OK)
		{
			core::log(__FUNCTION__,
			          std::format("Schema check failed: {} [{}]", core::utf8_cast(sqlite3_errmsg(db)), sql));
			return database_test_seams::schema_failure_allows_replacement(result)
			           ? schema_check_result::incompatible
			           : schema_check_result::environmental_failure;
		}
	}

	return schema_check_result::usable;
}

// Opens the connection only. False when the file cannot be opened at all, which is a path or
// permission fault that replacing the file would not fix.
bool database::connect()
{
	sqlite3* opened = nullptr;
	const auto rc = sqlite3_open(std::bit_cast<const char*>(_db_path.str().c_str()), &opened);
	// Held even where the open failed: what failed is still a connection to close.
	_db.reset(opened);

	if (rc != SQLITE_OK)
	{
		// The message is read before the connection goes.
		const auto error_msg = _db != nullptr ? std::string(core::utf8_cast(sqlite3_errmsg(_db.get())))
		                                      : "Failed to allocate database connection"s;
		_db.reset();
		core::log(__FUNCTION__, std::format("Failed to open database: {}", error_msg));
		return false;
	}

	sqlite3_busy_timeout(_db.get(), 1000);
	return true;
}

// The database and its write-ahead siblings. The main file goes first: while it survives, the
// -wal still holds committed frames that belong to it, and removing that alone would lose them.
platform::file_op_result database::delete_database_files() const
{
	// A database that was never created is already in the state the caller is asking for, and
	// reporting a failed delete would block the reset that doubles as a retry of the open.
	if (!platform::exists(_db_path))
	{
		return {platform::file_op_result_code::ok};
	}

	const auto result = platform::delete_file(_db_path);

	if (result.success())
	{
		// A leftover write-ahead log is replayed into whatever database file appears next, which
		// would restore the very content that could not be read.
		for (const auto suffix : {"-wal"sv, "-shm"sv})
		{
			const std::string sibling_name = std::string(_db_path.name()) + std::string(suffix);
			const auto sibling = core::file_path(_db_path.folder(), std::string_view(sibling_name));

			if (platform::exists(sibling))
			{
				const auto sibling_result = platform::delete_file(sibling);

				if (sibling_result.failed())
				{
					core::log(__FUNCTION__, sibling_result.format_error(std::format("Failed to delete {}", sibling)));
				}
			}
		}
	}

	return result;
}

// Applies the schema and loads the index into memory. Returns false only when the file on disk is
// one this build cannot use and `can_replace` allows a fresh one to be created in its place.
// Everything else throws, so a transient fault never costs the user their cache.
bool database::prepare_database(const bool can_replace)
{
	auto journal_result = database_test_seams::set_journal_mode(_db.get(), "WAL"sv);
	if (SQLITE_OK == journal_result) journal_result = database_test_seams::probe_journal_mode(_db.get());
	auto using_rollback_journal = false;

	if (is_shared_memory_failure_result(journal_result))
	{
		core::log(__FUNCTION__, "Shared memory unavailable - using a rollback journal"sv);

		_db.reset();

		if (!connect())
		{
			throw app_exception(std::format("Failed to reopen database for rollback journal\n\nPath: {}", _db_path));
		}

		db_exec(_db.get(), "PRAGMA locking_mode=EXCLUSIVE;"s);
		journal_result = database_test_seams::set_journal_mode(_db.get(), "DELETE"sv);
		db_exec(_db.get(), "PRAGMA locking_mode=NORMAL;"s);
		if (SQLITE_OK == journal_result) db_fails.store(0);
		using_rollback_journal = SQLITE_OK == journal_result;
	}

	if (SQLITE_OK != journal_result)
	{
		const auto message = std::format("Failed to select database journal mode: {}\n\nPath: {}",
		                                 core::utf8_cast(sqlite3_errmsg(_db.get())), _db_path);
		core::log(__FUNCTION__, message);

		if (can_replace && is_unusable_db_file(journal_result))
		{
			return false;
		}

		throw app_exception(message);
	}

	// The first statement to touch the file is where an unreadable header surfaces, so this one
	// takes part in the replace decision too.
	const auto configure_result = db_exec(_db.get(), "PRAGMA cache_size=-8192; PRAGMA trusted_schema=OFF;"s);

	if (SQLITE_OK != configure_result)
	{
		if (can_replace && is_unusable_db_file(configure_result))
		{
			return false;
		}

		throw app_exception("Failed to configure database connection"s);
	}

	if constexpr (db_mmap_size > 0)
	{
		db_exec(_db.get(), std::format("PRAGMA mmap_size={};", db_mmap_size));
	}

	const auto sql = load_create_sql();
	const auto create_result = db_exec(_db.get(), sql);

	if (SQLITE_OK != create_result)
	{
		const auto message = std::format("Failed to create database: {}\n\nPath: {}",
		                                 core::utf8_cast(sqlite3_errmsg(_db.get())), _db_path);
		core::log(__FUNCTION__, message);

		if (can_replace && is_unusable_db_file(create_result))
		{
			return false;
		}

		throw app_exception(message);
	}

	if (using_rollback_journal)
	{
		journal_result = database_test_seams::set_journal_mode(_db.get(), "DELETE"sv);
		if (SQLITE_OK != journal_result)
		{
			throw app_exception(std::format("Failed to retain rollback journal mode\n\nPath: {}", _db_path));
		}
	}

	{
		const db_statement journal_mode(_db.get(), "PRAGMA journal_mode"s);
		const auto mode = journal_mode.read() ? journal_mode.text(0) : std::string{};

		if (mode != "wal")
		{
			// Recorded rather than refused. The index is a rebuildable cache, and a corrupt file is
			// now replaced on open, so the weaker crash guarantee costs a re-index at worst.
			core::log(__FUNCTION__, std::format("Journal mode is '{}' rather than wal", mode));
		}
	}

	db_exec(_db.get(), "PRAGMA optimize=0x10002;"s);

	// The periodic run below is what keeps statistics current on a connection that lives for the
	// whole session; the open above has just done the work for today.
	_optimized_day = core::utc_now().to_days();

	// Schema upgrades must run before the index load, which selects the columns they add.
	// Otherwise that select fails to prepare and the whole index loads empty and silent.
	sqlite3_exec(_db.get(), "ALTER TABLE item_properties ADD COLUMN crc INTEGER;", nullptr, nullptr, nullptr);
	sqlite3_exec(_db.get(), "ALTER TABLE item_properties ADD COLUMN phash INTEGER;", nullptr, nullptr, nullptr);
	// The stored hash keeps its meaning, so existing rows stay valid for an unturned comparison. A row
	// with phash set but phash90 null has simply not been hashed in the other orientations yet.
	sqlite3_exec(_db.get(), "ALTER TABLE item_properties ADD COLUMN phash90 INTEGER;", nullptr, nullptr, nullptr);
	sqlite3_exec(_db.get(), "ALTER TABLE item_properties ADD COLUMN phash180 INTEGER;", nullptr, nullptr, nullptr);
	sqlite3_exec(_db.get(), "ALTER TABLE item_properties ADD COLUMN phash270 INTEGER;", nullptr, nullptr, nullptr);
	sqlite3_exec(_db.get(), "ALTER TABLE item_thumbnails ADD COLUMN cover_art BLOB NULL;", nullptr, nullptr, nullptr);

	// Those upgrades report nothing when they fail, so the schema they were meant to reach is
	// checked rather than assumed.
	switch (schema_is_usable(_db.get()))
	{
	case schema_check_result::usable: break;
	case schema_check_result::incompatible:
		if (can_replace)
		{
			return false;
		}

		throw app_exception(std::format("Database schema cannot be used by this build\n\nPath: {}", _db_path));
	case schema_check_result::environmental_failure:
		throw app_exception(std::format("Database schema could not be checked\n\nPath: {}", _db_path));
	}

	upgrade_cached_metadata();

	load_index_values();
	core::log(__FUNCTION__, std::format("Loaded index in {} ms", _state.stats.index_load_ms));

	find_web_request = std::make_unique<db_statement>(_db.get(), "select value from web_service_cache where key=?"s);
	find_folder_thumbnail = std::make_unique<db_statement>(
		_db.get(), "select bitmap, cover_art, last_scanned from item_thumbnails where folder=?"s);
	find_thumbnail = std::make_unique<db_statement>(
		_db.get(), "select bitmap, cover_art, last_scanned from item_thumbnails where folder=? AND name=?"s);

	_state.stats.database_size = core::file_size{platform::file_attributes(_db_path).size};
	_state.stats.database_path = _db_path;
	core::log(__FUNCTION__, std::format("Index open {}", _state.stats.database_size.load()));

	return true;
}

size_t database_test_seams::folder_thumbnail_visit_budget()
{
	return 100;
}

void database_test_seams::visit_folder_thumbnail_candidates(
	const core::folder_path& root, const std::function<bool(const core::folder_path&)>& visit,
	const std::function<std::vector<core::folder_path>(const core::folder_path&)>& enumerate)
{
	std::vector<core::folder_path> folders;
	folders.emplace_back(root);

	for (auto idx = 0u; idx < folders.size(); ++idx)
	{
		const auto folder = folders[idx];
		if (!visit(folder)) break;

		if (folders.size() < folder_thumbnail_visit_budget())
		{
			for (const auto& child : enumerate(folder))
			{
				if (folders.size() >= folder_thumbnail_visit_budget()) break;
				folders.emplace_back(child);
			}
		}
	}
}

void database::open()
{
	core::assert_true(is_db_thread());

	core::scope_locked_inc slc(df::jobs_running);

	core::log(__FUNCTION__, std::format("Open database: {}", _db_path));

	if (!connect())
	{
		// No cached values can arrive, so the load is finished in the only sense readers care about.
		// Leaving it unreported strands everything gated on is_init_complete - the item totals and the
		// sidebar counts would both wait for a cache that is never coming.
		_state.cache_load_complete();
		return;
	}

	if (!prepare_database(true))
	{
		// The cache holds nothing that re-indexing cannot rebuild, so a file this build cannot
		// read is replaced. Refusing to start would leave the user no way back in, and the
		// only repair - resetting the index - lives behind the window that failed to open.
		core::log(__FUNCTION__, std::format("Replacing unusable database: {}", _db_path));

		close();

		const auto delete_result = delete_database_files();

		if (delete_result.failed())
		{
			throw app_exception(delete_result.format_error(
				std::format("Failed to replace an unusable database\n\nPath: {}", _db_path)));
		}

		if (!connect())
		{
			throw app_exception(std::format("Failed to create database\n\nPath: {}", _db_path));
		}

		prepare_database(false);

		// The faults counted while reading the old file are resolved by the replacement, and
		// leaving them would keep recommending a reset that has effectively already happened.
		db_fails.store(0);
	}
}

bool database::is_open() const
{
	return _db != nullptr;
};

void database::close()
{
	// The statements are finalised on the connection's thread too.
	if (_db != nullptr) core::assert_true(is_db_thread());
	find_web_request.reset();
	find_folder_thumbnail.reset();
	find_thumbnail.reset();

	if (_db != nullptr)
	{
		db_exec(_db.get(), "PRAGMA optimize;"s);

		// The connection always goes here, even with something still outstanding: one kept would let
		// maintenance() delete the file and reopen over a live connection.
		_db.reset();
	}
}

void database::close_faces()
{
	if (!_face_db && !_face_writer) return;
	core::assert_true(is_db_thread());
	_face_db.reset();
	// The claim goes once the file is closed, so a window that takes over writing it finds it whole.
	_face_writer.reset();
}

inline void metadata_packer::pack(const prop::item_metadata_ptr& md)
{
	reset_to_header();

	// Values read from the name are derived again whenever the item loads, so only the file's own are stored.
	const auto stored = [&md](const uint8_t name_bit)
	{
		return (md->from_name & name_bit) == 0;
	};

	if (!prop::is_null(md->album)) write(prop::album.id, md->album);
	if (!prop::is_null(md->album_artist)) write(prop::album_artist.id, md->album_artist);
	if (!prop::is_null(md->artist)) write(prop::artist.id, md->artist);
	if (!prop::is_null(md->audio_codec)) write(prop::audio_codec.id, md->audio_codec);
	if (!prop::is_null(md->bitrate)) write(prop::bitrate.id, md->bitrate);
	if (!prop::is_null(md->camera_manufacturer)) write(prop::camera_manufacturer.id, md->camera_manufacturer);
	if (!prop::is_null(md->camera_model)) write(prop::camera_model.id, md->camera_model);
	if (!prop::is_null(md->location_place)) write(prop::location_place.id, md->location_place);
	if (!prop::is_null(md->comment)) write(prop::comment.id, md->comment);
	if (!prop::is_null(md->copyright_creator)) write(prop::copyright_creator.id, md->copyright_creator);
	if (!prop::is_null(md->copyright_credit)) write(prop::copyright_credit.id, md->copyright_credit);
	if (!prop::is_null(md->copyright_notice)) write(prop::copyright_notice.id, md->copyright_notice);
	if (!prop::is_null(md->copyright_source)) write(prop::copyright_source.id, md->copyright_source);
	if (!prop::is_null(md->copyright_url)) write(prop::copyright_url.id, md->copyright_url);
	if (!prop::is_null(md->location_country)) write(prop::location_country.id, md->location_country);
	if (!prop::is_null(md->description)) write(prop::description.id, md->description);
	if (!prop::is_null(md->file_name)) write(prop::file_name.id, md->file_name);
	if (!prop::is_null(md->raw_file_name)) write(prop::raw_file_name.id, md->raw_file_name);
	if (!prop::is_null(md->genre)) write(prop::genre.id, md->genre);
	if (!prop::is_null(md->lens)) write(prop::lens.id, md->lens);
	if (!prop::is_null(md->pixel_format)) write(prop::pixel_format.id, md->pixel_format);
	if (!prop::is_null(md->show) && stored(prop::from_name::show)) write(prop::show.id, md->show);
	if (!prop::is_null(md->location_state)) write(prop::location_state.id, md->location_state);
	if (!prop::is_null(md->synopsis)) write(prop::synopsis.id, md->synopsis);
	if (!prop::is_null(md->composer)) write(prop::composer.id, md->composer);
	if (!prop::is_null(md->encoder)) write(prop::encoder.id, md->encoder);
	if (!prop::is_null(md->publisher)) write(prop::publisher.id, md->publisher);
	if (!prop::is_null(md->performer)) write(prop::performer.id, md->performer);
	if (!prop::is_null(md->title) && stored(prop::from_name::title)) write(prop::title.id, md->title);
	if (!prop::is_null(md->tags)) write(prop::tag.id, md->tags);
	if (!prop::is_null(md->video_codec)) write(prop::video_codec.id, md->video_codec);
	if (!prop::is_null(md->game)) write(prop::game.id, md->game);
	if (!prop::is_null(md->system)) write(prop::system.id, md->system);
	if (!prop::is_null(md->label)) write(prop::label.id, md->label);
	if (!prop::is_null(md->doc_id)) write(prop::doc_id.id, md->doc_id);

	if (!prop::is_null(md->width) || !prop::is_null(md->height))
		write(prop::dimensions.id, core::xy32::make(md->width, md->height));
	if (!prop::is_null(md->iso_speed)) write(prop::iso_speed.id, md->iso_speed);
	if (!prop::is_null(md->focal_length)) write(prop::focal_length.id, md->focal_length);
	if (!prop::is_null(md->focal_length_35mm_equivalent))
		write(prop::focal_length_35mm_equivalent.id, md->focal_length_35mm_equivalent);
	if (!prop::is_null(md->rating)) write(prop::rating.id, md->rating);
	if (!prop::is_null(md->audio_sample_rate))
		write(prop::audio_sample_rate.id, static_cast<uint16_t>(std::min<uint32_t>(md->audio_sample_rate, UINT16_MAX)));
	if (!prop::is_null(md->audio_channels)) write(prop::audio_channels.id, md->audio_channels);
	if (!prop::is_null(md->audio_sample_type)) write(prop::audio_sample_type.id, md->audio_sample_type);
	if (!prop::is_null(md->season) && stored(prop::from_name::season))
	{
		// One byte, as every build before seasons went past 255 reads it; two only for a season that needs them.
		if (md->season <= UINT8_MAX) write(prop::season.id, static_cast<uint8_t>(md->season));
		else write(prop::season.id, md->season);
	}
	if (!prop::is_null(md->track)) write(prop::track_num.id, md->track);
	if (!prop::is_null(md->disk)) write(prop::disk_num.id, md->disk);
	if (!prop::is_null(md->duration)) write(prop::duration.id, md->duration);
	if (!prop::is_null(md->episode) && stored(prop::from_name::episode)) write(prop::episode.id, md->episode);
	if (!prop::is_null(md->exposure_time)) write(prop::exposure_time.id, md->exposure_time);
	if (!prop::is_null(md->f_number)) write(prop::f_number.id, md->f_number);

	if (!prop::is_null(md->year) && stored(prop::from_name::year)) write(prop::year.id, md->year);

	if (md->coordinate.is_valid())
	{
		write(prop::latitude.id, md->coordinate.latitude());
		write(prop::longitude.id, md->coordinate.longitude());
	}

	if (md->orientation != core::orientation::top_left && md->orientation != core::orientation::none)
	{
		const auto val = static_cast<uint8_t>(md->orientation);
		write(prop::orientation.id, val);
	}

	// The two date properties every build before the pack reads, in the byte form and the position
	// they held before it. The cache file has one name across all versions and an older build trusts
	// a row stamped above its own version, so writing only the pack would leave a user who reinstalls
	// an earlier Diffractor with every date read from the filesystem and nothing that would ever
	// repair it. These must stay ahead of the post-1.26.4 tail below: that release stops at the first
	// id it does not know, so anything written after `altitude` never reaches it.
	const auto dates = md->dates.without(prop::date_source::file_name);

	if (const auto legacy_original = dates.original(); legacy_original.is_valid())
	{
		write(prop::created_exif.id, legacy_original.to_int64());
	}

	if (const auto legacy_created = dates.created_as_utc_instant(); legacy_created.is_valid())
	{
		write(prop::created_utc.id, legacy_created.to_int64());
	}

	// Properties added after v1.26.4 are written last. That release stops unpacking at the first
	// id it does not recognise, so anything written before these would be lost when an older
	// build reads a database this one has written.
	if (!prop::is_null(md->altitude)) write(prop::altitude.id, md->altitude);
	if (!prop::is_null(md->gps_speed)) write(prop::gps_speed.id, md->gps_speed);

	if (!dates.is_empty()) write_date_pack(prop::dates_packed.id, dates);

	if (md->is_panorama())
	{
		const auto val = static_cast<uint8_t>(md->panorama);
		write(prop::panorama.id, val);
	}

	if (!prop::is_null(md->audio_sample_rate)) write(prop::audio_sample_rate_full.id, md->audio_sample_rate);

	// What a picture or a video is coded as, and the names a Commodore disk or tape lists, added in v1.27.4. Its colour
	// is kept as the file states it, and its profile and HDR read from that as the record is read; a record from
	// before it was kept so held what was read from it, and keeps that until its file is read again.
	if (md->has_stated_colour())
	{
		if (!prop::is_null(md->icc_profile)) write(prop::icc_profile.id, md->icc_profile);
		if (md->colour_primaries != 0 || md->colour_transfer != 0)
			write(prop::colour_coding.id, static_cast<uint16_t>(md->colour_primaries | md->colour_transfer << 8));
	}
	else
	{
		if (!prop::is_null(md->color_profile)) write(prop::color_profile.id, md->color_profile);
		if (md->hdr != prop::hdr_kind::none) write(prop::hdr.id, static_cast<uint8_t>(md->hdr));
	}
	if (md->bit_depth != 0) write(prop::bit_depth.id, md->bit_depth);
	if (md->frame_rate > 0.0f) write(prop::frame_rate.id, md->frame_rate);
	if (md->picture_flags != 0) write(prop::picture_flags.id, md->picture_flags);
	if (!prop::is_null(md->contents)) write(prop::contents.id, md->contents);
	// Whom a picture's metadata names, and its face regions, added in v1.27.4 after the fields above.
	if (!prop::is_null(md->people)) write(prop::person.id, md->people);
	if (!prop::is_null(md->face_regions)) write(prop::face_regions.id, md->face_regions);
}

void database::clean(const std::vector<core::file_path>& indexed_items) const
{
	core::assert_true(is_db_thread());

	if (!is_open()) return;

	const auto today = core::utc_now().to_days();

	transaction t(_db.get());
	const db_statement update_properties(_db.get(),
	                                     "update item_properties set last_indexed = ? where folder=? and name=?"s);

	for (const auto& i : indexed_items)
	{
		update_properties.bind(1, today);
		update_properties.bind(2, i.folder().text());
		update_properties.bind(3, i.name());
		update_properties.exec();
		update_properties.reset();
	}

	const db_statement delete_old_properties(_db.get(), "DELETE FROM item_properties where last_indexed < ?"s);
	delete_old_properties.bind(1, today - 30);
	delete_old_properties.exec();

	const db_statement delete_old_cache(_db.get(), "DELETE FROM web_service_cache where created_date < ?"s);
	delete_old_cache.bind(1, today - 7);
	delete_old_cache.exec();

	db_exec(
		_db.get(),
		"DELETE FROM item_thumbnails WHERE NOT EXISTS (SELECT 1 FROM item_properties WHERE item_properties.name = item_thumbnails.name AND item_properties.folder = item_thumbnails.folder);"s);
}

void metadata_unpacker::unpack(const prop::item_metadata_ptr& md)
{
	// A row written by this build carries the legacy date properties as well as the pack, so an older
	// Diffractor sharing the cache file still finds dates. They are held back rather than added as
	// they arrive: they precede the pack in the record order, and the pack holds four groups, so
	// adding them first could evict a real reading the file actually carries.
	core::date_t legacy_original;
	core::date_t legacy_created;
	core::date_t legacy_digitized;
	auto has_date_pack = false;

	while (!at_end())
	{
		const prop::key_ref t = read_type();

		if (t == prop::title) read_val(md->title);
		else if (t == prop::description) read_val(md->description);
		else if (t == prop::comment) read_val(md->comment);
		else if (t == prop::synopsis) read_val(md->synopsis);
		else if (t == prop::composer) read_val(md->composer);
		else if (t == prop::encoder) read_val(md->encoder);
		else if (t == prop::publisher) read_val(md->publisher);
		else if (t == prop::performer) read_val(md->performer);
		else if (t == prop::genre) read_val(md->genre);
		else if (t == prop::copyright_credit) read_val(md->copyright_credit);
		else if (t == prop::copyright_notice) read_val(md->copyright_notice);
		else if (t == prop::copyright_creator) read_val(md->copyright_creator);
		else if (t == prop::copyright_source) read_val(md->copyright_source);
		else if (t == prop::copyright_url) read_val(md->copyright_url);
		else if (t == prop::file_name) read_val(md->file_name);
		else if (t == prop::raw_file_name) read_val(md->raw_file_name);
		else if (t == prop::pixel_format) read_val(md->pixel_format);
		else if (t == prop::bitrate) read_val(md->bitrate);
		else if (t == prop::orientation)
		{
			uint8_t val{};
			read_val(val);
			md->orientation = static_cast<core::orientation>(val);
		}
		else if (t == prop::dimensions)
		{
			core::xy32 xy{};
			read_val(xy);
			md->width = static_cast<uint16_t>(xy.x);
			md->height = static_cast<uint16_t>(xy.y);
		}
		else if (t == prop::year) read_val(md->year);
		else if (t == prop::rating)
		{
			read_val(md->rating);
			if (md->rating < -1 || md->rating > 5) md->rating = 0;
		}
		else if (t == prop::audio_sample_rate) read_val_compatible(md->audio_sample_rate);
		else if (t == prop::audio_sample_rate_full) read_val(md->audio_sample_rate);
		else if (t == prop::audio_sample_type) read_val(md->audio_sample_type);
		else if (t == prop::audio_channels) read_val(md->audio_channels);
		else if (t == prop::season) read_val_widening(md->season);
		else if (t == prop::episode) read_val(md->episode);
		else if (t == prop::disk_num) read_val(md->disk);
		else if (t == prop::track_num) read_val(md->track);
		else if (t == prop::duration) read_val(md->duration);
		else if (t == prop::created_utc)
		{
			// A row written before the date pack existed, or the copy this build writes beside the pack
			// so an older one can still read it. Ranked as legacy so the background re-scan replaces it.
			read_val(legacy_created);
		}
		else if (t == prop::created_exif)
		{
			read_val(legacy_original);
		}
		else if (t == prop::created_digitized)
		{
			read_val(legacy_digitized);
		}
		else if (t == prop::dates_packed)
		{
			// Whether the pack was READ, not whether one was present: a pack this build refuses -
			// truncated, or written to an older pack version - must fall through to the legacy copies
			// beside it, or the row answers with no date at all until a rescan reaches the file.
			has_date_pack = read_date_pack(md->dates);
		}
		else if (t == prop::panorama)
		{
			// A stored number this build does not know still means the file declared a panorama,
			// so it is kept as one rather than discarded back to `none`.
			uint8_t val = 0;
			read_val(val);
			md->panorama = val > static_cast<uint8_t>(prop::panorama_projection::unspecified)
			                   ? prop::panorama_projection::unspecified
			                   : static_cast<prop::panorama_projection>(val);
		}
		else if (t == prop::exposure_time) read_val(md->exposure_time);
		else if (t == prop::f_number) read_val(md->f_number);
		else if (t == prop::focal_length) read_val(md->focal_length);
		else if (t == prop::focal_length_35mm_equivalent) read_val(md->focal_length_35mm_equivalent);
		else if (t == prop::iso_speed) read_val(md->iso_speed);
		else if (t == prop::latitude) read_val(md->coordinate._latitude);
		else if (t == prop::longitude) read_val(md->coordinate._longitude);
		else if (t == prop::altitude) read_val(md->altitude);
		else if (t == prop::gps_speed) read_val(md->gps_speed);
		else if (t == prop::location_country) read_val(md->location_country);
		else if (t == prop::location_state) read_val(md->location_state);
		else if (t == prop::location_place) read_val(md->location_place);
		else if (t == prop::camera_manufacturer) read_val(md->camera_manufacturer);
		else if (t == prop::camera_model) read_val(md->camera_model);
		else if (t == prop::lens) read_val(md->lens);
		else if (t == prop::video_codec) read_val(md->video_codec);
		else if (t == prop::audio_codec) read_val(md->audio_codec);
		else if (t == prop::album_artist) read_val(md->album_artist);
		else if (t == prop::artist) read_val(md->artist);
		else if (t == prop::album) read_val(md->album);
		else if (t == prop::show) read_val(md->show);
		else if (t == prop::tag) read_val(md->tags);
		else if (t == prop::game) read_val(md->game);
		else if (t == prop::system) read_val(md->system);
		else if (t == prop::label) read_val(md->label);
		else if (t == prop::doc_id) read_val(md->doc_id);
		else if (t == prop::color_profile) read_val(md->color_profile);
		else if (t == prop::hdr)
		{
			// A number this build does not know still says the file is HDR, so it is kept rather than dropped
			// back to none; it is named by nothing more than that.
			uint8_t val = 0;
			read_val(val);
			md->hdr = static_cast<prop::hdr_kind>(val);
		}
		else if (t == prop::bit_depth) read_val(md->bit_depth);
		else if (t == prop::frame_rate) read_val(md->frame_rate);
		else if (t == prop::picture_flags) read_val(md->picture_flags);
		else if (t == prop::contents) read_val(md->contents);
		else if (t == prop::person) read_val(md->people);
		else if (t == prop::face_regions) read_val(md->face_regions);
		else if (t == prop::icc_profile) read_val(md->icc_profile);
		else if (t == prop::colour_coding)
		{
			// A byte each, in the order they were added - primaries, then transfer - so a later release can add more.
			uint64_t coding = 0;
			read_val_widening(coding);
			md->colour_primaries = static_cast<uint8_t>(coding & 0xff);
			md->colour_transfer = static_cast<uint8_t>(coding >> 8 & 0xff);
		}
		else skip_val(); // written by a newer build - step over it rather than truncate the record
	}

	// What the colour a file states is called, and whether it makes the file HDR, is read here rather than kept.
	if (md->has_stated_colour()) md->read_colour();

	// Only where no pack was read, which means a row written before the pack existed or one this
	// build refuses. Where a pack was read these records are the copy written for an older build and
	// say nothing it does not.
	if (!has_date_pack)
	{
		md->dates.add(prop::date_source::legacy_original, legacy_original);
		md->dates.add_utc(prop::date_source::legacy_created, legacy_created);
		md->dates.add(prop::date_source::legacy_created, legacy_digitized);
	}
}

void database::load_index_values() const
{
	core::assert_true(is_db_thread());

	core::measure_ms ms(_state.stats.index_load_ms);

	core::folder_path last_group_name;
	db_items_t cached_items;
	cached_items.reserve(1000);
	const auto load_faces = _state.faces().is_enabled();

	const db_statement items(
		_db.get(),
		"select folder, name, properties, crc, media_position, last_scanned, phash, phash90, phash180, phash270 from item_properties order by folder"s);

	if (!items.is_valid())
	{
		// Reading no rows here is indistinguishable from an empty collection, and the index would
		// go on to re-scan everything and then let clean() delete the rows it could not read.
		throw app_exception(std::format("Failed to read the index: {}\n\nPath: {}",
		                                core::utf8_cast(sqlite3_errmsg(_db.get())), _db_path));
	}

	while (items.read() && !platform::is_closing())
	{
		const auto folder = core::folder_path(items.text(0));
		const auto name = core::cache(items.text(1));
		const auto properties = items.data(2);
		const auto crc = static_cast<uint32_t>(items.int32(3));
		const auto media_position = items.int32(4);
		const auto last_scanned = core::date_t(items.int64(5));
		const auto phash = static_cast<uint64_t>(items.int64(6));
		const crypto::phash_rotations rotations{phash, static_cast<uint64_t>(items.int64(7)),
		                                        static_cast<uint64_t>(items.int64(8)),
		                                        static_cast<uint64_t>(items.int64(9))};

		if (last_group_name != folder)
		{
			if (!cached_items.empty())
			{
				std::ranges::sort(cached_items, [](const db_item_t& left, const db_item_t& right)
				{ return icmp(left.path, right.path) < 0; });
				_state.merge_folder(last_group_name, cached_items);
			}

			cached_items.clear();
			last_group_name = folder;
		}

		const auto* const ft = files::file_type_from_name(name);

		if (ft->can_cache())
		{
			metadata_unpacker unpacker(properties);

			db_item_t i;
			i.path = name;
			i.metadata_scanned = last_scanned;
			i.crc32c = static_cast<uint32_t>(crc);
			i.phash = rotations;

			const auto has_properties = properties.size > 0;
			const auto has_med_pos = media_position != 0;

			if (has_properties || has_med_pos)
			{
				i.metadata = std::make_shared<prop::item_metadata>();

				if (has_properties)
				{
					unpacker.unpack(i.metadata);
				}

				if (has_med_pos)
				{
					i.metadata->media_position = media_position;
				}
			}

			// docs/faces.md#52-the-face-store: a picture's faces are loaded with it, only while face search is on.
			if (load_faces && has_properties)
			{
				try
				{
					if (const auto record = metadata_find_blob_property(properties, prop::cache::faces))
						_state.faces().load(core::file_path(folder, name), {record->data, record->size});
				}
				catch (const metadata_property_error& e)
				{
					core::log(__FUNCTION__, e.what());
				}
			}

			cached_items.emplace_back(std::move(i));
		}
	}

	if (!cached_items.empty())
	{
		std::ranges::sort(cached_items, [](const db_item_t& left, const db_item_t& right)
		{ return icmp(left.path, right.path) < 0; });
		_state.merge_folder(last_group_name, cached_items);
		cached_items.clear();
	}

	if (load_faces) _state.faces().loaded();
	_state.cache_load_complete();
	// The full-table scan touched every page of item_properties; release SQLite's temporary cache pages
	// now that the index is held in memory.
	sqlite3_db_release_memory(_db.get());
}

void database::load_face_records(faces::face_search& faces) const
{
	core::assert_true(is_db_thread());
	if (!is_open()) return;

	const db_statement items(_db.get(),
	                         "select folder, name, properties from item_properties where properties IS NOT NULL"s);
	if (!items.is_valid()) return;

	while (items.read() && !platform::is_closing())
	{
		const auto properties = items.data(2);

		try
		{
			if (const auto record = metadata_find_blob_property(properties, prop::cache::faces))
				faces.load(core::file_path(core::folder_path(items.text(0)), items.text(1)),
				           {record->data, record->size});
		}
		catch (const metadata_property_error& e)
		{
			core::log(__FUNCTION__, e.what());
		}
	}

	sqlite3_db_release_memory(_db.get());
}

void database::delete_face_records() const
{
	core::assert_true(is_db_thread());
	if (!is_open()) return;

	// A batch of rows at a time, by rowid, each read and then written, so the records rewritten are held a batch at a
	// time rather than the whole collection's at once; and all in one transaction, so data the user deleted is deleted
	// whole, or left whole to delete. Not cut short when Diffractor closes, for the same reason.
	constexpr int batch = 1000;
	const db_statement items(_db.get(), std::format("select rowid, properties from item_properties where rowid > ? and "
	                                                "properties IS NOT NULL order by rowid limit {}",
	                                                batch));
	const db_statement update(_db.get(), "update item_properties set properties = ? where rowid = ?"s);
	if (!items.is_valid() || !update.is_valid()) return;

	// docs/faces.md#11-privacy-and-recovery: what the rows give up is overwritten, not left in the file's free space,
	// and the checkpoint after carries the overwritten pages from the log into the file.
	db_exec(_db.get(), "PRAGMA secure_delete = ON;"s);
	const core::scope_exit restore([this]
	{
		db_exec(_db.get(), "PRAGMA secure_delete = OFF;"s);
		db_exec(_db.get(), "PRAGMA wal_checkpoint(TRUNCATE);"s);
	});

	transaction t(_db.get());
	int64_t after = 0;

	for (auto read = batch; read == batch;)
	{
		std::vector<std::pair<int64_t, core::blob>> rewritten;
		read = 0;
		items.bind(1, after);

		while (items.read())
		{
			++read;
			after = items.int64(0);
			const auto properties = items.data(1);

			try
			{
				if (metadata_find_blob_property(properties, prop::cache::faces))
				{
					rewritten.emplace_back(after, metadata_replace_blob_property(properties, prop::cache::faces,
					                                                             std::nullopt));
				}
			}
			catch (const metadata_property_error& e)
			{
				core::log(__FUNCTION__, e.what());
			}
		}

		items.reset();

		for (const auto& [rowid, properties] : rewritten)
		{
			update.bind(1, core::cspan{properties.data(), properties.size()});
			update.bind(2, rowid);
			update.exec();
			update.reset();
		}
	}

	t.commit();
}

namespace
{
	// One name for each face database, which every Diffractor process on the profile asks for.
	std::string face_writer_lock_name(const core::file_path path)
	{
		return std::format("Diffractor.Faces.{}", crypto::to_sha256(core::to_lower(path.str())));
	}
}

void database::open_faces(const core::file_path path)
{
	// The face book is opened before the index, on the thread that serves both.
	_db_thread_id = core::current_thread_id();
	_face_db = std::make_unique<face_database>();
	_face_path = path;
	auto& faces = _state.faces();
	auto claim = platform::try_lock_instance(face_writer_lock_name(path));

	if (!claim.lock && claim.already_running)
	{
		// docs/faces.md#64-the-face-database: another Diffractor window writes this profile's face book. This one
		// reads it, and takes it over once that window closes.
		const auto read = _face_db->open(path, face_database::access::read) && _face_db->load(faces.book());
		if (!read) _face_db->close();
		faces.book_opened(path, faces::book_keeping::shared);
		return;
	}

	if (!claim.lock)
		core::log(__FUNCTION__, std::format("The face database's writer could not be claimed: {}", claim.error));
	_face_writer = std::move(claim.lock);
	const auto kept = _face_db->open(path) && _face_db->load(faces.book());
	if (!kept) _face_db->close();
	_face_unsaved = false;
	_face_written = 0;
	faces.book_opened(path, kept ? faces::book_keeping::kept : faces::book_keeping::memory);
}

void database::write_faces(const faces::book_write& write)
{
	core::assert_true(is_db_thread());
	if (!_face_db || !_face_db->is_open() || _face_db->is_read_only()) return;
	// Already in the file: a write of the whole book made after it held it.
	if (write.generation && write.generation <= _face_written) return;
	if (!_face_unsaved && _face_db->write(write)) return;

	// This change, or one before it, could not be written. A change written alone after a lost one could refer to
	// what was lost, so the book is written whole instead, replacing what the file holds.
	write_faces_whole();
}

void database::write_faces_whole()
{
	core::assert_true(is_db_thread());
	auto& faces = _state.faces();
	const auto whole = faces.book().whole();

	if (_face_db->write(whole))
	{
		if (_face_unsaved) core::log(__FUNCTION__, "The face book was written whole after a failed write");
		_face_unsaved = false;
		_face_written = whole.generation;
		faces.book_written(true);
		return;
	}

	if (!_face_unsaved) core::log(__FUNCTION__, "A change to the face book could not be written to the face database");
	_face_unsaved = true;
	faces.book_written(false);
}

void database::poll_faces()
{
	core::assert_true(is_db_thread());
	auto& faces = _state.faces();

	if (_face_unsaved)
	{
		if (_face_db && _face_db->is_open() && !_face_db->is_read_only()) write_faces_whole();
		return;
	}

	if (faces.book_state() != faces::book_keeping::shared || !_face_db) return;

	if (auto claim = platform::try_lock_instance(face_writer_lock_name(_face_path)); claim.lock)
	{
		// The window that wrote the face book has closed: this one writes it from now on, as that window left it.
		_face_db->close();
		_face_writer = std::move(claim.lock);
		const auto kept = _face_db->open(_face_path) && _face_db->load(faces.book());
		if (!kept) _face_db->close();
		_face_unsaved = false;
		_face_written = 0;
		faces.book_opened(_face_path, kept ? faces::book_keeping::kept : faces::book_keeping::memory);
		return;
	}

	// Still written elsewhere: what that window changed is read again, so this one shows the book as it stands.
	if (!_face_db->is_open() && !_face_db->open(_face_path, face_database::access::read)) return;
	if (_face_db->changed_elsewhere() && _face_db->load(faces.book()))
		faces.book_opened(_face_path, faces::book_keeping::shared);
}

database::db_thumbnail database::load_thumbnail(const core::file_path id) const
{
	core::assert_true(is_db_thread());

	db_thumbnail result;

	// close() clears the cached statements and open() can throw before recreating them, so a
	// failed reopen after a reset must degrade to no cached thumbnail rather than crash.
	if (!find_thumbnail) return result;

	find_thumbnail->bind(1, id.folder().text());
	find_thumbnail->bind(2, id.name());

	if (find_thumbnail->read())
	{
		result.thumb = load_image_file(find_thumbnail->blob(0));
		result.cover_art = load_image_file(find_thumbnail->blob(1));
		result.last_indexed = core::date_t(find_thumbnail->int64(2));
	}

	find_thumbnail->reset();
	return result;
}

database::db_thumbnail database::load_folder_thumbnail(const core::cached folder) const
{
	core::assert_true(is_db_thread());

	db_thumbnail result;

	if (!find_folder_thumbnail) return result;

	find_folder_thumbnail->bind(1, folder);

	if (find_folder_thumbnail->read())
	{
		result.thumb = load_image_file(find_folder_thumbnail->blob(0));
		result.cover_art = load_image_file(find_folder_thumbnail->blob(1));
		result.last_indexed = core::date_t(find_folder_thumbnail->int64(2));
	}

	find_folder_thumbnail->reset();
	return result;
}

std::string database::web_service_cache(const std::string_view key) const
{
	core::assert_true(is_db_thread());

	std::string result;

	if (!find_web_request) return result;

	find_web_request->bind(1, key);

	while (find_web_request->read())
	{
		result = find_web_request->text(0);
	}

	find_web_request->reset();

	return result;
}

void database::web_service_cache(const std::string_view key, const std::string_view value) const
{
	core::assert_true(is_db_thread());

	if (!is_open()) return;

	const auto today = core::utc_now().to_days();
	transaction t(_db.get());

	const db_statement insert_web_request(
		_db.get(), "insert or replace into web_service_cache (key, value, created_date) values (?, ?, ?)"s);
	insert_web_request.bind(1, key);
	insert_web_request.bind(2, value);
	insert_web_request.bind(3, today);
	insert_web_request.exec();

	// Rows only age out when the day changes, so this pass is pure overhead on every other write.
	if (_web_cache_pruned_day != today)
	{
		_web_cache_pruned_day = today;

		const db_statement delete_old_cache(_db.get(), "DELETE FROM web_service_cache where created_date < ?"s);
		delete_old_cache.bind(1, today - 7);
		delete_old_cache.exec();
	}

	// The row cap is a hard bound, so it is enforced on every write.
	db_exec(
		_db.get(),
		"DELETE FROM web_service_cache WHERE rowid IN (SELECT rowid FROM web_service_cache ORDER BY created_date DESC, rowid DESC LIMIT -1 OFFSET 1000);"s);
}

// The import history, read and added to by the index's own connection and by one of its own for an import without the
// index (import_history): every row, false where the query cannot be made; and rows added in the transaction the caller
// holds, answering how many were.
static bool read_item_imports(sqlite3* db, item_import_set& results)
{
	const db_statement items(db, "select name, modified, size, imported from item_imports"s);
	if (!items.is_valid()) return false;

	while (items.read() && !platform::is_closing())
	{
		item_import i;
		i.name = core::cache(items.text(0));
		i.modified = core::date_t(items.int64(1));
		i.size = core::file_size(items.int64(2));
		i.imported = core::date_t(items.int64(3));

		results.emplace(i);
	}

	return true;
}

static size_t insert_item_imports(sqlite3* db, const item_import_set& imports)
{
	const auto before = sqlite3_total_changes(db);
	const db_statement insert_properties(
		db, "insert or replace into item_imports (name, modified, size, imported) values (?, ?, ?, ?)"s);

	for (const auto& i : imports)
	{
		insert_properties.bind(1, i.name);
		insert_properties.bind(2, i.modified.to_int64());
		insert_properties.bind(3, i.size.to_int64());
		insert_properties.bind(4, i.imported.to_int64());
		insert_properties.exec();
		insert_properties.reset();
	}

	return static_cast<size_t>(sqlite3_total_changes(db) - before);
}

item_import_set database::load_item_imports() const
{
	core::assert_true(is_db_thread());

	item_import_set results;
	if (is_open()) read_item_imports(_db.get(), results);
	return results;
}

void database::writes_item_imports(const item_import_set& writes) const
{
	core::assert_true(is_db_thread());

	if (!is_open()) return;

	transaction t(_db.get());
	insert_item_imports(_db.get(), writes);
}

// A scheduled import is in no hurry: it waits this long for whoever is writing - the window's index, or another
// import - before it gives up.
constexpr int import_history_busy_ms = 10'000;

import_history::~import_history()
{
	close();
}

std::string import_history::last_error() const
{
	return _db == nullptr ? "the database is not open"s : std::string(core::utf8_cast(sqlite3_errmsg(_db.get())));
}

std::string import_history::open(const core::file_path path)
{
	close();
	sqlite3_initialize();

	// A profile no window has used yet has no folder for its cache.
	(void)platform::create_folder(path.folder());

	sqlite3* opened = nullptr;
	const auto rc = sqlite3_open(std::bit_cast<const char*>(path.str().c_str()), &opened);
	_db.reset(opened);

	if (rc != SQLITE_OK)
	{
		const auto why = last_error();
		close();
		return why;
	}

	sqlite3_busy_timeout(_db.get(), import_history_busy_ms);

	// Where the history is the first thing the file holds, it is made with the index's tables, as the window makes it.
	if (db_exec(_db.get(), load_create_sql()) != SQLITE_OK)
	{
		const auto why = last_error();
		close();
		return why;
	}

	return {};
}

void import_history::close()
{
	_db.reset();
}

std::string import_history::load(item_import_set& imports) const
{
	if (_db == nullptr || !read_item_imports(_db.get(), imports)) return last_error();
	return {};
}

std::string import_history::add(const item_import_set& imports) const
{
	if (imports.empty()) return {};
	if (_db == nullptr) return last_error();

	transaction t(_db.get());
	if (!t.acquired()) return last_error();

	// What was added stays added, though another row could not be.
	auto why = insert_item_imports(_db.get(), imports) == imports.size() ? std::string{} : last_error();
	if (!t.commit()) return "the history could not be committed"s;
	return why;
}

bool database::is_db_thread() const
{
	return _db_thread_id == core::current_thread_id();
}

database::thumbnail_request::thumbnail_request(std::weak_ptr<df::item_element> lifetime_in, core::file_path path_in,
                                               core::folder_path folder_in, const uint64_t generation_in,
                                               const bool is_folder_in, const bool has_thumbnail_in) noexcept :
	lifetime(std::move(lifetime_in)), path(path_in), folder(folder_in), generation(generation_in),
	is_folder(is_folder_in), has_thumbnail(has_thumbnail_in)
{
}

database::thumbnail_request database::make_thumbnail_request(const df::item_element_ptr& item,
                                                             const uint64_t generation)
{
	return {item, item->path(), item->folder(), generation, item->is_folder(), item->has_thumb()};
}

database::thumbnail_requests database::make_thumbnail_requests(const df::item_set& items)
{
	core::assert_true(platform::is_ui_thread());
	thumbnail_requests requests;
	requests.reserve(items.size());

	for (const auto& item : items.items())
	{
		requests.emplace_back(make_thumbnail_request(item, item->thumbnail_request_generation()));
	}

	return requests;
}

void database::load_thumbnails(const index_state& index, const thumbnail_requests& requests) const
{
	core::assert_true(is_db_thread());
	core::bump(df::db_perf.read_batches);
	core::perf_timer timer(df::db_perf.read_us, &df::db_perf.read_max_us);
	bool cover_art_loaded = false;
	index_state::thumbnail_results results;
	results.reserve(requests.size());

	for (const auto& request : requests)
	{
		if (platform::is_closing()) break;

		// Every file asked about is answered, found or not: the answer is what releases a scan held back for
		// it. So a read that fails answers that nothing was found, and a folder that fails cannot stop the
		// files after it being answered.
		try
		{
			if (request.is_folder)
			{
				database_test_seams::visit_folder_thumbnail_candidates(request.folder,
				                                                       [&](const core::folder_path& folder)
				{
					auto loaded = load_folder_thumbnail(folder.text());

					if (is_valid(loaded.thumb) || is_valid(loaded.cover_art))
					{
						cover_art_loaded |= df::is_valid(loaded.cover_art);
						results.emplace_back(request.lifetime, request.path, std::move(loaded.thumb),
						                     std::move(loaded.cover_art), loaded.last_indexed, request.generation);
						return false;
					}

					return !request.has_thumbnail;
				}, [](const core::folder_path& folder)
				{
					std::vector<core::folder_path> result;
					for (const auto& f : platform::select_folders(core::item_selector(folder), setting.show_hidden))
					{
						result.emplace_back(folder.combine(f.name));
					}
					return result;
				});
			}
			else
			{
				auto loaded = load_thumbnail(request.path);
				cover_art_loaded |= df::is_valid(loaded.cover_art);
				results.emplace_back(request.lifetime, request.path, std::move(loaded.thumb),
				                     std::move(loaded.cover_art), loaded.last_indexed, request.generation);
			}
		}
		catch (const std::exception& e)
		{
			core::log(__FUNCTION__, e.what());
			if (find_thumbnail) find_thumbnail->reset();
			if (find_folder_thumbnail) find_folder_thumbnail->reset();

			if (!request.is_folder)
			{
				results.emplace_back(request.lifetime, request.path, nullptr, nullptr, core::date_t{},
				                     request.generation);
			}
		}
	}

	core::bump(df::db_perf.thumbnails_read, results.size());
	index.publish_thumbnails(std::move(results), cover_art_loaded);
}

void database::perform_writes()
{
	core::assert_true(is_db_thread());

	// Dequeued even with nothing to write to. These carry encoded thumbnails, so leaving them to
	// pile up while the index scans would spend memory on writes that can never be made.
	perform_writes(_state.db_writes().take_all());

	// The face book's changes, in the order they were made, to the face database's own file.
	for (const auto& write : _state.faces().take_book_writes()) write_faces(write);

	// SQLite documents this for connections that stay open, which this one does for the whole
	// session: statistics gathered when the index was empty would otherwise be all the planner ever
	// sees. It is nearly a no-op on the days it finds nothing to re-analyse.
	if (is_open())
	{
		const auto today = core::utc_now().to_days();

		if (_optimized_day != today)
		{
			_optimized_day = today;
			db_exec(_db.get(), "PRAGMA optimize;"s);
		}
	}
}

void database::perform_writes(std::deque<item_db_write> writes) const
{
	// The worker calls this on every pass, so most calls find nothing. Opening a transaction and
	// compiling the write statements is the idle cost of the whole database layer.
	if (!is_open() || writes.empty()) return;

	const auto today = core::utc_now().to_days();
	core::bump(df::db_perf.write_batches);
	core::bump(df::db_perf.items_written, writes.size());
	core::perf_timer timer(df::db_perf.write_us, &df::db_perf.write_max_us);

	transaction t(_db.get());
	// A metadata write is a partial update: it carries properties and scan state, and only
	// sometimes a CRC or a playback position. Upserting the named columns keeps the ones this
	// write knows nothing about, where `insert or replace` used to overwrite them with zero.
	const db_statement insert_properties(
		_db.get(),
		"insert into item_properties (folder, name, properties, crc, media_position, last_scanned, last_indexed, phash, phash90, phash180, phash270) values (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
		"on conflict(folder, name) do update set properties = excluded.properties, "
		"crc = coalesce(excluded.crc, item_properties.crc), "
		"phash = coalesce(excluded.phash, item_properties.phash), "
		"phash90 = coalesce(excluded.phash90, item_properties.phash90), "
		"phash180 = coalesce(excluded.phash180, item_properties.phash180), "
		"phash270 = coalesce(excluded.phash270, item_properties.phash270), "
		"media_position = coalesce(excluded.media_position, item_properties.media_position), "
		"last_scanned = excluded.last_scanned, last_indexed = excluded.last_indexed"s);
	const db_statement update_metadata_scanned(
		_db.get(), "update item_properties set last_scanned = ?, last_indexed = ? where folder = ? and name = ?"s);
	const db_statement previous_properties(_db.get(),
	                                       "select properties from item_properties where folder=? and name=?"s);
	const db_statement update_hash(_db.get(), "update item_properties set hash = ? where folder=? and name=?"s);
	const db_statement update_crc(_db.get(), "update item_properties set crc = ? where folder=? and name=?"s);
	const db_statement update_phash(
		_db.get(),
		"update item_properties set phash = ?, phash90 = ?, phash180 = ?, phash270 = ? where folder=? and name=?"s);
	const db_statement clear_hashes(
		_db.get(),
		"update item_properties set crc = null, phash = null, phash90 = null, phash180 = null, phash270 = null where folder=? and name=?"s);
	const db_statement
		update_media_position(_db.get(), "update item_properties set media_position = ? where folder=? and name=?"s);
	const db_statement insert_thumbnails(
		_db.get(),
		"insert or replace into item_thumbnails (folder, name, bitmap, cover_art, last_scanned) values (?, ?, ?, ?, ?)"s);
	const db_statement update_properties(_db.get(),
	                                     "update item_properties set properties = ? where folder = ? and name = ?"s);
	metadata_packer packer;

	for (auto&& write : writes)
	{
		const auto path = write.path;

		// First, so a write that also carries a fresh hash for the new bytes still lands it.
		if (write.clear_hashes)
		{
			clear_hashes.bind(1, path.folder().text());
			clear_hashes.bind(2, path.name());
			clear_hashes.exec();
			clear_hashes.reset();
		}

		if (write.md.has_value())
		{
			const auto md = write.md.value();

			// Reset public metadata even for a null pointer; opaque cache values belong to this item,
			// not to the metadata snapshot or to the item the packer previously wrote.
			packer.reset_to_header();

			if (md)
			{
				packer.pack(md);
			}

			previous_properties.bind(1, path.folder().text());
			previous_properties.bind(2, path.name());
			if (previous_properties.read_checked())
				metadata_preserve_unknown_properties(packer, previous_properties.data_checked(0));
			previous_properties.reset();

			insert_properties.bind(1, path.folder().text());
			insert_properties.bind(2, path.name());
			insert_properties.bind(3, packer.cdata());

			if (write.crc32c.has_value()) insert_properties.bind(4, static_cast<int>(write.crc32c.value()));
			else insert_properties.bind_null(4);

			const auto media_position = write.media_position.has_value()
			                                ? write.media_position
			                                : (md && md->media_position != 0.0 ? std::optional{md->media_position}
			                                                                   : std::nullopt);

			if (media_position.has_value()) insert_properties.bind(5, static_cast<int>(media_position.value()));
			else insert_properties.bind_null(5);

			insert_properties.bind(6, write.metadata_scanned.value_or(core::date_t()).to_int64());
			insert_properties.bind(7, today);

			if (write.phash.has_value())
			{
				const auto& rotations = write.phash.value();
				for (auto turn = 0; turn < 4; ++turn)
				{
					insert_properties.bind(8 + turn, static_cast<int64_t>(rotations[turn]));
				}
			}
			else
			{
				for (auto turn = 0; turn < 4; ++turn) insert_properties.bind_null(8 + turn);
			}

			insert_properties.exec();
			insert_properties.reset();

			write.crc32c.reset();
			write.phash.reset();
			write.metadata_scanned.reset();
			write.media_position.reset();

			++_state.stats.items_saved;
		}

		// After the metadata above, which carries the record it found forward: docs/faces.md#51-the-face-record. A
		// row with no properties yet has nothing to carry a record, which the scan makes again once it has. A record
		// face search wrote in a session since ended - turned off, or its data deleted - is not written, so nothing
		// queued before a delete undoes it.
		const auto write_faces = write.faces.has_value() && write.faces_session == _state.faces().session();

		if (write_faces || write.restamp_faces.has_value())
		{
			previous_properties.bind(1, path.folder().text());
			previous_properties.bind(2, path.name());
			core::blob current;
			if (previous_properties.read_checked())
			{
				const auto data = previous_properties.data_checked(0);
				current.assign(data.data, data.data + data.size);
			}
			previous_properties.reset();

			if (!current.empty())
			{
				try
				{
					core::blob updated;
					updated.assign(current.begin(), current.end());
					auto changed = false;

					if (write_faces)
					{
						updated = metadata_replace_blob_property(updated, prop::cache::faces,
						                                         write.faces->empty()
						                                             ? std::nullopt
						                                             : std::optional{core::cspan{write.faces->data(),
						                                                                         write.faces->size()}});
						changed = true;
					}

					if (write.restamp_faces.has_value())
					{
						if (const auto found = metadata_find_blob_property(updated, prop::cache::faces))
						{
							auto record = faces::unpack_record({found->data, found->size});
							const auto& restamp = *write.restamp_faces;

							if (record && record->stamp == restamp.from)
							{
								record->stamp = restamp.to;
								if (restamp.orientation_from != restamp.orientation_to)
									*record = faces::turn_record(std::move(*record), restamp.orientation_from,
									                             restamp.orientation_to);
								const auto repacked = faces::pack_record(*record);
								updated = metadata_replace_blob_property(updated, prop::cache::faces,
								                                         core::cspan{repacked.data(), repacked.size()});
								changed = true;
							}
						}
					}

					if (changed)
					{
						update_properties.bind(1, core::cspan{updated.data(), updated.size()});
						update_properties.bind(2, path.folder().text());
						update_properties.bind(3, path.name());
						update_properties.exec();
						update_properties.reset();
					}
				}
				catch (const metadata_property_error& e)
				{
					core::log(__FUNCTION__, e.what());
				}
			}
		}

		if (write.metadata_scanned.has_value())
		{
			update_metadata_scanned.bind(1, write.metadata_scanned.value().to_int64());
			update_metadata_scanned.bind(2, today);
			update_metadata_scanned.bind(3, path.folder().text());
			update_metadata_scanned.bind(4, path.name());
			update_metadata_scanned.exec();
			update_metadata_scanned.reset();
		}

		if (write.crc32c.has_value())
		{
			update_crc.bind(1, static_cast<int>(write.crc32c.value()));
			update_crc.bind(2, path.folder().text());
			update_crc.bind(3, path.name());
			update_crc.exec();
			update_crc.reset();
		}

		if (write.phash.has_value())
		{
			const auto& rotations = write.phash.value();
			for (auto turn = 0; turn < 4; ++turn)
			{
				update_phash.bind(1 + turn, static_cast<int64_t>(rotations[turn]));
			}
			update_phash.bind(5, path.folder().text());
			update_phash.bind(6, path.name());
			update_phash.exec();
			update_phash.reset();

			// The update inserts no row of its own, so a file with no properties row silently keeps no
			// hash and is decoded again on the next pass that asks about it.
			if (sqlite3_changes(_db.get()) == 0) core::bump(df::index_perf.phash_unwritten);
		}

		if (write.media_position.has_value())
		{
			update_media_position.bind(1, static_cast<int>(write.media_position.value()));
			update_media_position.bind(2, path.folder().text());
			update_media_position.bind(3, path.name());
			update_media_position.exec();
			update_media_position.reset();
		}

		if (write.thumb.has_value() && is_valid(write.thumb.value()))
		{
			insert_thumbnails.bind(1, path.folder().text());
			insert_thumbnails.bind(2, path.name());
			insert_thumbnails.bind(3, write.thumb.value()->data());
			insert_thumbnails.bind(4, write.cover_art.has_value() && is_valid(write.cover_art.value())
			                              ? write.cover_art.value()->data()
			                              : core::cspan{});
			insert_thumbnails.bind(5, write.thumb_scanned.has_value() ? write.thumb_scanned.value().to_int64() : 0);
			insert_thumbnails.exec();
			insert_thumbnails.reset();

			core::bump(df::db_perf.thumbs_written);
			++_state.stats.thumbs_saved;
		}
	}

	_state.stats.database_size = core::file_size{platform::file_attributes(_db_path).size};
}

bool database::has_errors() const
{
	return db_fails.load() > 0 && _state.indexing == 0;
}

void database::maintenance(const bool is_reset)
{
	core::assert_true(is_db_thread());

	if (is_reset)
	{
		close();

		const auto delete_result = delete_database_files();

		if (delete_result.failed())
		{
			// Reopening the database that could not be deleted leaves the user where they started,
			// which is the honest outcome. Reporting success would hide an index that never reset.
			open();

			throw app_exception(
				delete_result.format_error(std::format("Failed to reset the index\n\nPath: {}", _db_path)));
		}

		db_fails.store(0);

		// Writes queued against the old database carry the scan timestamps the rebuild is
		// about to invalidate. Flushing them would let a rebuild interrupted by shutdown
		// leave those files looking scanned on the next launch.
		_state.db_writes().take_all();

		open();
	}

	if (_db == nullptr)
	{
		throw app_exception(std::format("Index database is not open\n\nPath: {}", _db_path));
	}

	db_exec(_db.get(), "vacuum;"s);
	_state.stats.database_size = core::file_size{platform::file_attributes(_db_path).size};

	close();
	open();
}
