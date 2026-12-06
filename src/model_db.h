// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SQLite database layer for persistent storage. Manages item thumbnails, metadata cache,
// import history, and web service cache with efficient batch writes, and on the same thread the face
// database the face book is kept in (model_db_faces.h); and the import history alone, on a connection of its
// own, for an import without the index.

#pragma once

#include "model_items.h"

struct item_db_write;
struct sqlite3;

// Closes a connection to an SQLite file, which is how whatever holds one lets it go.
struct sqlite_connection_close
{
	void operator()(sqlite3* db) const noexcept;
};

using sqlite_connection = std::unique_ptr<sqlite3, sqlite_connection_close>;

class metadata_packer;
class index_state;
class db_statement;
class face_database;

namespace faces
{
	class face_search;
	struct book_write;
}

using item_writes_t = df::handoff_queue<item_db_write>;

namespace database_test_seams
{
	bool schema_failure_allows_replacement(int sqlite_result);
	int set_journal_mode(sqlite3* db, std::string_view requested);
	int probe_journal_mode(sqlite3* db);
	void fail_next_journal_probe(int sqlite_result);
	size_t folder_thumbnail_visit_budget();
	void visit_folder_thumbnail_candidates(
		const core::folder_path& root, const std::function<bool(const core::folder_path&)>& visit,
		const std::function<std::vector<core::folder_path>(const core::folder_path&)>& enumerate);
	// The versions whose changes to the cached record an upgrade reads files again for, and the current one.
	std::vector<int> metadata_change_versions();
	int metadata_version();
}

struct item_import
{
	core::cached name = {};
	core::date_t modified = {};
	core::file_size size = {};
	core::date_t imported = {};

	int compare(const item_import& other) const
	{
		const auto cam_diff = icmp(name, other.name);
		if (cam_diff != 0) return cam_diff;
		if (modified.to_int64() < other.modified.to_int64()) return -1;
		if (modified.to_int64() > other.modified.to_int64()) return 1;
		if (size.to_int64() < other.size.to_int64()) return -1;
		if (size.to_int64() > other.size.to_int64()) return 1;
		return 0;
	}
};

struct item_import_hash
{
	size_t operator()(const item_import& i) const
	{
		return crypto::hash_gen(i.name).append(i.modified.to_int64()).append(i.size.to_int64()).result();
	}
};

struct item_import_eq
{
	bool operator()(const item_import& l, const item_import& r) const { return l.compare(r) == 0; }
};

using item_import_set = core::hash_set<item_import, item_import_hash, item_import_eq>;

// The index's database, in the profile's cache folder (app_cache_folder): its file's name, without the extension.
constexpr std::string_view index_database_name = "diffractor-cache";

// The import history alone, in the index's database: what an import without the index reads and adds to - the
// import_files tool's (app_import_batch.h). A connection of its own, used on one thread, beside the index's own in this
// process or another, so a scheduled import and the window's Import share one history.
class import_history final : public core::no_copy
{
	sqlite_connection _db;

	std::string last_error() const;

public:
	~import_history();

	// Empty once open, made with the index's tables where the file is not there yet; otherwise why not.
	std::string open(core::file_path path);
	void close();
	// What earlier imports took. Empty once read, otherwise why not.
	std::string load(item_import_set& imports) const;
	// Empty once added, otherwise why not.
	std::string add(const item_import_set& imports) const;
};

class database final : public core::no_copy
{
	index_state& _state;
	core::file_path _db_path;
	uint32_t _db_thread_id = 0;
	sqlite_connection _db;

	std::unique_ptr<db_statement> find_web_request;
	std::unique_ptr<db_statement> find_folder_thumbnail;
	std::unique_ptr<db_statement> find_thumbnail;

	// Day of the last web-service-cache age prune, so that full-table pass runs once a day
	// rather than on every cache write.
	mutable uint32_t _web_cache_pruned_day = 0;

	// Day of the last PRAGMA optimize, so a session-long connection re-analyses as the index grows.
	uint32_t _optimized_day = 0;

	// docs/faces.md#64-the-face-database: the face book's own file, which resetting the index leaves alone.
	std::unique_ptr<face_database> _face_db;
	core::file_path _face_path;
	// Held while this process writes the face database: one Diffractor process writes it, and another window on the
	// same profile reads it until this one closes.
	platform::instance_lock_ptr _face_writer;
	// A change could not be written: the book is written whole at the next chance, replacing what the file holds.
	bool _face_unsaved = false;
	// The generation of the book last written whole: changes made before it are already in the file.
	uint64_t _face_written = 0;

	void write_faces_whole();

	bool is_db_thread() const;
	bool connect();
	bool prepare_database(bool can_replace);
	platform::file_op_result delete_database_files() const;

public:
	struct thumbnail_request
	{
		std::weak_ptr<df::item_element> lifetime;
		core::file_path path;
		core::folder_path folder;
		uint64_t generation = 0;
		bool is_folder = false;
		bool has_thumbnail = false;

		thumbnail_request(std::weak_ptr<df::item_element> lifetime, core::file_path path, core::folder_path folder,
		                  const uint64_t generation, const bool is_folder, const bool has_thumbnail) noexcept;
	};

	using thumbnail_requests = std::vector<thumbnail_request>;
	static thumbnail_request make_thumbnail_request(const df::item_element_ptr& item, uint64_t generation);

	struct db_thumbnail
	{
		df::const_image_ptr thumb;
		df::const_image_ptr cover_art;
		core::date_t last_indexed;

		db_thumbnail() noexcept = default;
		db_thumbnail(const db_thumbnail&) = delete;
		db_thumbnail& operator=(const db_thumbnail&) = delete;
		db_thumbnail(db_thumbnail&&) noexcept = default;
		db_thumbnail& operator=(db_thumbnail&&) noexcept = default;
	};

	database(index_state& s);
	~database();

	bool is_open() const;
	void load_index_values() const;
	// docs/faces.md#31-turning-it-on-and-off: every picture's face record, read into face search as it is turned
	// on; and removed, as its data is deleted.
	void load_face_records(faces::face_search& faces) const;
	void delete_face_records() const;
	// docs/faces.md#64-the-face-database: opens the face database, on this thread, and reads it into the face book,
	// before the index loads so the first people and groups are made with it; and writes a change of the book.
	void open_faces(core::file_path path);
	void write_faces(const faces::book_write& write);
	// Closes the face database and gives up writing it, on the thread that opened it.
	void close_faces();
	// Asked every few seconds while the face book needs it: a window that only reads the face database takes over
	// writing it once the window that wrote it closes, and reads it again where that window changed it; a book whose
	// last change could not be written is written whole.
	void poll_faces();

	bool has_errors() const;

	std::string web_service_cache(std::string_view key) const;
	void web_service_cache(std::string_view key, std::string_view value) const;

	item_import_set load_item_imports() const;
	void writes_item_imports(const item_import_set& items) const;

	void close();

	void clean(const std::vector<core::file_path>& indexed_items) const;
	db_thumbnail load_thumbnail(core::file_path id) const;
	db_thumbnail load_folder_thumbnail(core::cached folder) const;
	static thumbnail_requests make_thumbnail_requests(const df::item_set& items);
	void load_thumbnails(const index_state& index, const thumbnail_requests& requests) const;
	void open();
	void open(core::folder_path folder, std::string_view file_name);
	void upgrade_cached_metadata();
	bool invalidate_cached_metadata() const;
	bool request_date_pack_rescan() const;
	// Asks the rows whose names a predicate admits to be re-scanned, keeping what they hold to answer meanwhile.
	bool request_rescan(const std::function<bool(std::string_view name)>& admits) const;
	// Asks the files whose cached metadata a version after stored_version changed to be re-scanned.
	bool request_rescan_since(int stored_version) const;
	static bool is_audio_or_video_metadata(std::string_view name);
	static bool is_tracker_module(std::string_view name);
	static bool is_picture_or_video(std::string_view name);
	static bool is_picture(std::string_view name);
	void perform_writes();
	void perform_writes(std::deque<item_db_write> writes) const;
	void maintenance(bool is_reset);

	friend class bucket;
	friend class db_blob_builder;
};
