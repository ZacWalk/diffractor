// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Utility functions for file operations. Includes rename templating, import/sync
// analysis, collection management, preparation of files to share, and file operation helpers.

#pragma once

#include "model_db.h"

#include <optional>

struct folder_scan_item;

static constexpr auto doc_template_url = "https://www.diffractor.com/docs/template";

// The encoding a command that rewrites pixels uses: the user's save settings, as the editor uses them.
inline file_encode_params make_file_encode_params()
{
	file_encode_params result;
	result.jpeg_save_quality = setting.jpeg_save_quality;
	result.webp_quality = setting.webp_quality;
	result.webp_lossless = setting.webp_lossless;
	result.jxl_quality = setting.jxl_quality;
	result.jxl_lossless = setting.jxl_lossless;
	result.avif_quality = setting.avif_quality;
	result.avif_lossless = setting.avif_lossless;
	return result;
}

inline bool failed_write_needs_forced_rescan(const file_update_result& result)
{
	return result.failed() && result.live_file_maybe_changed;
}

// What a metadata write does, as the session's recent changes name it: "Tag: +beach -winter", or the title given.
std::string describe_edits(const metadata_edits& edits, std::string_view title);

inline bool update_result_revalidates_folder(const file_update_result& result)
{
	return result.success() || result.live_file_maybe_changed;
}

inline void preserve_failed_update_error(std::string& first_error, const file_update_result& result)
{
	if (!result.success() && first_error.empty()) first_error = result.format_error();
}

template <typename FolderSet>
inline item_status apply_batch_update_result(FolderSet& written, const core::folder_path folder,
                                             std::string& first_error, const file_update_result& result)
{
	if (update_result_revalidates_folder(result)) written.emplace(folder);
	preserve_failed_update_error(first_error, result);
	return result.success() ? item_status::success : item_status::fail;
}

class command_status;

using item_results_ptr = std::shared_ptr<command_status>;
using item_import_set = core::hash_set<item_import, item_import_hash, item_import_eq>;

class result_scope
{
	const df::results_ptr _r;
	const int _uncaught_exceptions = std::uncaught_exceptions();
	bool _completed = false;

public:
	explicit result_scope(df::results_ptr r) : _r(std::move(r)) {}

	~result_scope()
	{
		if (!_completed)
		{
			if (std::uncaught_exceptions() > _uncaught_exceptions)
			{
				_r->abort(tt.platform_text.error_cannot_continue);
			}
			else
			{
				_r->complete();
			}
		}
	}

	void complete(const std::string_view message = {})
	{
		_r->complete(message);
		_completed = true;
	}
};

struct rename_item
{
	core::file_path source;
	core::file_path destination;
	bool is_folder = false;
	bool destination_exists = false;
	std::vector<std::pair<core::file_path, core::file_path>> sidecars;
	std::vector<bool> sidecar_destinations_exist;
	// The file identity the review was made against. The run moves the source and, under Replace,
	// writes over the destination, so both have to still be the files the user saw - existence alone
	// cannot tell a file that was replaced in between from the one that was reviewed. Folders carry
	// none of this: a folder's contents change without the folder becoming a different folder.
	platform::file_attributes_t source_attributes;
	platform::file_attributes_t destination_attributes;
	std::vector<platform::file_attributes_t> sidecar_source_attributes;
	std::vector<platform::file_attributes_t> sidecar_destination_attributes;
	collision_policy policy = collision_policy::block_run;
	std::string original_name;
	std::string new_name;
	bool valid = false;
	bool noop = false;
	// True when the requested name already exists or duplicates another row in this plan.
	bool collides = false;
	// True when the collision policy resolved this row by leaving it alone.
	bool skipped = false;
	// True when the collision policy resolved this row by choosing a different name.
	bool renamed_to_avoid_collision = false;
};

struct rename_source
{
	core::file_path source;
	std::string original_name;
	prop::item_metadata_const_ptr metadata;
	core::date_t media_created;
	bool is_folder = false;
	std::vector<core::file_path> sidecars;
};

// A folder item's path carries an empty name and platform::exists(file_path) reports false for
// a directory, so existence for a rename row has to be tested against the right kind of path.
bool rename_path_exists(core::file_path path, bool is_folder);

// A folder source and a folder destination only compare as the same place once both are reduced to
// this form, because a folder path packs with a trailing separator and an empty name.
std::string rename_path_key(core::file_path path, bool is_folder);

// Applies the named collision policy from docs/design.md. Block Run leaves colliding rows
// invalid so can_rename_items() refuses; Skip marks them noop; Replace allows the overwrite;
// Auto-rename picks the next free " (n)" suffix. A destination held by a file the same plan renames
// away is free by the time the run reaches it, so it is not a collision.
std::vector<rename_item> calc_item_renames(const df::item_set& items, std::string_view template_name, int start,
                                           collision_policy policy);
std::vector<rename_source> snapshot_rename_sources(const df::item_set& items);
std::vector<rename_item> calc_item_renames(const std::vector<rename_source>& items, std::string_view template_name,
                                           int start, collision_policy policy);
bool can_rename_items(const std::vector<rename_item>& renames);
// Number of rows the policy had to resolve, for the Review statement.
int count_rename_collisions(const std::vector<rename_item>& renames, collision_policy policy);

std::string format_sequence(std::string_view original_name, std::string_view template_name, int seq);

struct import_options
{
	core::folder_path dest_folder;
	std::string source_filter;
	std::string dest_structure;

	bool is_move = false;
	bool set_created_date = false;
	bool rename_different_attributes = false;
	collision_policy collision = collision_policy::skip;
};

// The options Import plans with, from its settings as they stand: its view's, and an import without the window's
// (app_import_batch.h) where the call does not give its own.
import_options make_import_options();

struct import_source
{
	std::string text;
	core::folder_path path;
	bool selected = false;
	df::item_set items;
	// A phone or camera a cable connects as a device rather than a drive, whose files are staged to be analyzed.
	platform::portable_device_t device;
};

enum class import_action
{
	import,
	already_exists,
	already_imported
};

struct import_result
{
	core::folder_path folder;
	item_import_set imports;
	// Where each imported file now is.
	std::vector<core::file_path> created;
	// What a move took, from where to where, so a change made to it earlier in the session follows it.
	std::vector<std::pair<core::file_path, core::file_path>> moved;
	// Rows whose files no longer matched the review. They wrote nothing and need a fresh analysis.
	uint32_t refused = 0;
	// Rows that arrived but whose requested created date the filesystem refused. The file is there,
	// so this is not a failed import, but the user asked for the date and did not get it.
	uint32_t dates_unset = 0;
	// Each row that wrote nothing, by its source, with the system's words for why - none for a row refused because its
	// files no longer matched the review.
	std::vector<std::pair<core::file_path, std::string>> failures;
};

struct import_analysis_item
{
	core::file_path source;
	core::file_path destination;
	import_action action;
	core::date_t created_date;
	item_import import_rec;
	bool already_exists = false;
	std::string sub_folder;
	// The source and destination as they stood at analysis, read through the same query the run uses
	// so the two are directly comparable. destination_fi is only filled for Replace, the one policy
	// that writes over a file instead of proving the name is free.
	platform::file_attributes_t source_fi;
	platform::file_attributes_t destination_fi;

	// Sidecars travel with the file they describe rather than standing as rows of their own, so a
	// partial import can never leave metadata at one end and its file at the other. Each carries the
	// same pair of stamps the primary does: the run writes the group that was reviewed or none of
	// it, and a sidecar destination that appeared since the review is not a reviewed replacement.
	// Shared companions remain dependencies of every primary, including ignored rows; Move removes
	// the source only after all dependent primaries have moved successfully.
	struct sidecar_move
	{
		core::file_path source;
		core::file_path destination;
		platform::file_attributes_t source_fi;
		platform::file_attributes_t destination_fi;
	};

	std::vector<sidecar_move> sidecars;
};

using import_analysis_result = std::map<core::folder_path, std::vector<import_analysis_item>, core::path_iless>;

// Confirms a path still holds the file the user reviewed. A query that fails counts as changed:
// a run must never overwrite or delete a file it could not look at.
bool unchanged_since_analysis(core::file_path path, uint64_t modified, uint64_t size);

import_analysis_result import_analysis(const std::vector<folder_scan_item>& src_items, const import_options& options,
                                       const item_import_set& previous_imported, const core::cancel_token& token);

import_result import_copy(index_state& index, const df::results_ptr& results, const import_analysis_result& src_items,
                          const import_options& options, core::cancel_token token);

extern std::function<void(core::file_path path)> test_before_import_rollback_cleanup;
extern std::function<std::optional<platform::file_op_result>(core::file_path destination)>
	test_import_sidecar_write_override;

std::optional<import_source> calc_import_selected_source(const view_state& s);
std::vector<import_source> calc_import_sources(std::optional<import_source> selected_source);

// The folders at the top of a phone's or camera's storage that hold what it took.
inline const std::vector<std::string_view> device_media_folders = {"DCIM", "Pictures", "Movies"};

// What staging a device's files left in the staging folder, ready to analyze as any folder's are.
struct device_staging
{
	// Copied now, or by an earlier Analyze and unchanged on the device since.
	size_t staged = 0;
	// Left on the device, because an import already took them.
	size_t previously_imported = 0;
	// The names of the files the device would not give up; the rest are staged regardless.
	std::vector<std::string> unreadable;
	// Why staging stopped short, when it did: cancelled, or a copy that could not be written.
	platform::file_op_result stopped{platform::file_op_result_code::ok};
	// How much more room the drive staging is on needed for what was still to copy, which stopped it before it began.
	uint64_t short_of_space = 0;
};

using device_copier = std::function<platform::portable_copy_result(const std::vector<platform::portable_copy_t>&)>;

// Copies the files a phone or camera holds into staging, under the folders the device keeps them in, so Import can
// analyze them as it does a card's: docs/design.md#guided-operations. A file an import already took stays on the
// device; one an earlier Analyze staged, its size and time unchanged, is not copied again; and what staging holds that
// the device no longer offers - imported since, or gone from it - is removed, so the folder holds what the device
// offers now. What is still to copy must fit on staging's drive, with room to spare, or nothing is copied. The listing
// must be whole: one a cancel cut short would take the rest away.
device_staging stage_device_files(const std::vector<platform::portable_file_t>& files,
                                  const item_import_set& previous_imported, core::folder_path staging,
                                  const device_copier& copy);

// Where Import stages devices' files: a folder of the application's own in the system's temporary folder, holding a
// folder for each running instance, named by its process, which holds one for each device it reads.
core::folder_path device_staging_root();
core::folder_path device_staging_folder(const platform::portable_device_t& device);
// The lock an instance holds while it runs, so that another clears only what an instance that has ended left staged.
std::string device_staging_lock_name(uint32_t process_id);
// Clears what staging holds under root but for a running instance's: this instance's, which holds nothing as Import
// opens, an ended one's, and anything else there.
void clear_abandoned_device_staging(core::folder_path root);

// The removable drives Import offers as sources: those holding media, in drive order, at most max. The
// limit applies after the filter, so fixed drives and empty card-reader slots cannot use it up.
platform::drives import_source_drives(const platform::drives& drives, size_t max);

// A removable drive as Import lists it: its name, its label, and how much it holds - the label left out where the name
// already ends with it, as a Linux medium's folder name does.
std::string describe_import_drive(const platform::drive_t& d);

size_t count_imports(const std::vector<import_analysis_item>& items);
size_t count_imports(const import_analysis_result& items);

// Every row whose destination already exists that the plan would write but for its collision policy - not one an
// earlier import took, which nothing writes. This is what Block Run refuses on, so it must keep counting rows the
// policy already resolved away.
size_t count_import_collisions(const import_analysis_result& items);

// The subset of those the plan will actually write over. A row Skip or Block Run resolved away destroys nothing, so
// only this number belongs in a message about overwriting.
size_t count_import_colliding_writes(const import_analysis_result& items);

enum class sync_action
{
	none,
	copy_local,
	copy_remote,
	delete_local,
	delete_remote,
};

sync_action calc_sync_action(bool local_exists, bool remote_exists, uint64_t local_modified, uint64_t remote_modified,
                             uint64_t local_size, uint64_t remote_size, bool sync_local_remote, bool sync_remote_local,
                             bool sync_delete_local, bool sync_delete_remote);

struct sync_analysis_item
{
	core::file_path local_path;
	core::file_path remote_path;

	platform::file_info local_fi;
	platform::file_info remote_fi;

	core::folder_path local_root;
	core::folder_path remote_root;

	sync_action action = sync_action::none;
	// Unset when the analysis could not read the file it planned to delete. Two failed reads both
	// answering zero would otherwise compare equal and prove the content unchanged, which is how a
	// file nobody could read got deleted.
	std::optional<uint32_t> delete_crc;
};

struct sync_analysis_folder
{
	core::folder_path path;
	core::folder_path root;
	std::string relative;
};

using sync_analysis_items = std::map<std::string, sync_analysis_item, core::path_key_less>;

// Why an analysis could not be produced. Sync inputs are user supplied, so the common failures are
// ordinary configuration mistakes and must be reported as such rather than as an internal fault.
enum class sync_invalid_reason
{
	none,
	empty_paths,
	overlapping_paths,
	folder_unreadable,
	ambiguous_local_root,
};

struct sync_analysis_result : std::map<std::string, sync_analysis_items, core::path_key_less>
{
	bool valid = true;
	sync_invalid_reason reason = sync_invalid_reason::none;
	core::folder_path invalid_folder;
};

// Message describing why sync_analysis returned an invalid result. Empty when the result is valid.
std::string sync_invalid_message(const sync_analysis_result& analysis);

uint32_t count_sync_actions(const sync_analysis_result& analysis);
uint32_t count_sync_actions(const sync_analysis_result& analysis, sync_action action);

// Plans a sync between the local roots and the remote folder. A root in without_subfolders is synced without its
// subfolders, as the collection holds it, and the same folders on the remote side are left alone, as an exclusion's.
sync_analysis_result sync_analysis(const core::index_roots& local_roots, core::folder_path remote_path,
                                   bool sync_local_remote, bool sync_remote_local, bool sync_delete_local,
                                   bool sync_delete_remote, const core::cancel_token& token,
                                   const core::unique_folders& without_subfolders = {});

// Performs the reviewed sync plan. Returns the local folders it changed so the index can be
// brought back into agreement with what is now on disk.
struct sync_run_result
{
	core::unique_folders folders_changed;
	// Rows whose files no longer matched the review. They wrote nothing and need a fresh analysis.
	uint32_t refused = 0;
};

sync_run_result sync_copy(const df::results_ptr& status, const sync_analysis_result& analysis_result,
                          const core::cancel_token& token);

void toggle_collection_entry(settings_t::index_t& collection_settings, core::folder_path folder, bool is_remove);

std::vector<std::string> check_overwrite(core::folder_path write_folder, const df::item_set& items,
                                         std::string_view new_extension);

// UI-thread snapshot of one conversion source. Planning probes the filesystem, so it runs on a
// worker and must never reach through a df::item_element to do it.
struct convert_source
{
	core::file_path path;
	sizei dimensions;
	core::cached xmp;
};

std::vector<convert_source> snapshot_convert_sources(const df::item_set& items);

struct convert_item_plan
{
	convert_source source;
	core::file_path destination;
	// True when the destination existed before the policy was applied.
	bool collides = false;
	// What stood at a colliding destination when it was reviewed. A row that replaces it is held to
	// this, as every other operation that writes over a reviewed file is.
	platform::file_attributes_t destination_fi;
	// Resolved outcome of the collision policy for this row.
	bool skipped = false;
	bool renamed_to_avoid_collision = false;
};

std::vector<convert_item_plan> plan_convert_outputs(core::folder_path write_folder,
                                                    const std::vector<convert_source>& sources,
                                                    std::string_view new_extension, collision_policy policy);

// Shared by every destination-writing operation: returns the first free " (n)" variant.
core::file_path next_free_destination(core::file_path destination);

// A whole file written as a copy beside it that then takes its place, so a write that fails leaves what was there:
// a project saved, the face book exported. Empty when it was written, otherwise why not; where it must not replace a
// file, one already there is refused.
std::string save_file_replacing(core::file_path path, core::cspan bytes, bool fail_if_exists = false);
// A document read whole as text: empty where it cannot be read whole, is empty, or holds more than max_bytes - a
// refusal is better than reading a gigabyte of something that is not one.
std::string read_text_file(core::file_path path, uint64_t max_bytes);

// One vocabulary for every operation that writes to a destination.

// Review statement for a plan: names the policy and the number of rows it resolved.
std::string format_collision_summary(collision_policy policy, int count);

// What leaves the app when files are shared or emailed. A file the options leave alone goes as
// itself; one that is resized, converted or zipped goes as a copy in the staging folder, named as
// the recipient will see it.
struct outgoing_options
{
	bool zip = false;
	bool convert_to_jpeg = false;
	// The longest side a photo may keep. Zero leaves dimensions alone.
	int max_side = 0;

	bool writes_copies() const { return zip || convert_to_jpeg || max_side > 0; }
};

struct outgoing_files
{
	std::vector<core::file_path> paths;
	bool success = false;
	// Empty when the failure has no more specific description than the caller's own.
	std::string error;
};

// One share's copies at a time. The recipient reads them after the share returns, so they are
// cleared when the next share starts rather than when this one ends.
core::folder_path outgoing_staging_folder();
void clear_outgoing_staging(core::folder_path staging);

// Worker only: decodes, encodes and writes. Stops at the first failure or cancel, and never
// modifies a source.
outgoing_files prepare_outgoing_files(const std::vector<core::file_path>& sources, const outgoing_options& options,
                                      core::folder_path staging, df::status_i& status);

core::date_t adjusted_item_date(core::date_t created, core::date_t new_start, core::date_t original_start);
std::string_view adjust_date_source_name(const prop::item_metadata_const_ptr& md);

icon_index drive_icon(platform::drive_type d);
