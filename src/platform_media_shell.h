// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor-specific platform integrations: portable devices (MTP/PTP), WIA scanner, CD burning,
// desktop wallpaper, and Windows Shell media properties/tags/thumbnails.

#pragma once

#include "libdesktop/platform.h"

namespace df
{
	constexpr uint32_t max_thumbnails_to_display = 5u;

	// Encoded thumbnails held across the whole result set. Fixed rather than scaled to the machine:
	// what it buys is scroll-back without a database hop, and one screen of scroll-back is the same
	// amount of work everywhere. At the 320x256 thumbnail size this is a few thousand items.
	constexpr size_t max_thumbnail_bytes = 32ull * 1024ull * 1024ull;

	// Portable devices (MTP/PTP phones and cameras)
	struct portable_device_t
	{
		std::string id;
		std::string name;
		std::string unavailable{};
	};

	using portable_devices_t = std::vector<portable_device_t>;
	portable_devices_t portable_devices();

	struct portable_file_t
	{
		std::string id;
		std::string folder;
		std::string name;
		core::file_size size;
		uint64_t modified = 0;
		uint64_t created = 0;
	};

	std::vector<portable_file_t> portable_device_files(std::string_view device_id,
	                                                   const std::vector<std::string_view>& top_folders,
	                                                   const core::cancel_token& token);

	struct portable_copy_t
	{
		std::string id;
		core::file_path destination;
		uint64_t modified = 0;
		uint64_t created = 0;
	};

	struct portable_copy_result
	{
		core::file_paths copied;
		std::vector<std::pair<size_t, std::string>> unreadable;
		platform::file_op_result stopped{platform::file_op_result_code::ok};
	};

	portable_copy_result copy_from_portable_device(std::string_view device_id,
	                                               const std::vector<portable_copy_t>& files,
	                                               const core::cancel_token& token,
	                                               const std::function<void(size_t tried)>& progress = {});

	// Desktop wallpaper, optical burning, and WIA scanning
	bool can_set_desktop_wallpaper();
	void set_desktop_wallpaper(core::file_path path);
	bool has_burner();
	bool burn_to_cd(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders);

	struct scan_result
	{
		bool success = false;
		core::file_path saved_file_path;
		std::string error_message;
	};

	bool can_scan();
	scan_result scan(core::folder_path save_path);

	// Shell metadata, tags, and cloud-placeholder thumbnails. What Explorer shows of a file, as its property store reads
	// it - for a JPEG or TIFF, through Windows' photo handler and its policies over EXIF, IPTC and XMP. The rating is
	// the shell's, 1 to 99, and the date taken local time, as Explorer shows them.
	struct metadata_result
	{
		std::optional<std::string> title;
		std::optional<std::string> comment;
		std::optional<std::string> subject;
		std::vector<std::string> authors;
		std::optional<std::string> copyright;
		std::vector<std::string> tags;
		std::optional<int> rating;
		std::optional<core::date_t> date_taken;
	};

	platform::file_op_result write_shell_tags(core::file_path path, const std::vector<std::string>& tags);
	// Writes through the same store, as an edit in Explorer's Details does: each value given, an empty text taking its
	// property out, and the authors and tags where there are any.
	platform::file_op_result write_shell_metadata(core::file_path path, const metadata_result& values);
	metadata_result read_shell_metadata(core::file_path path);

	enum class get_cached_file_properties_response
	{
		ok,
		fail,
		pending
	};

	struct shell_properties
	{
		std::optional<std::string> album_artist;
		std::optional<std::string> artist;
		std::optional<std::string> title;
		std::optional<std::string> genre;
		std::optional<std::string> album;
		std::optional<std::string> comment;
		std::optional<uint32_t> year;
		std::optional<uint32_t> track;
		std::optional<uint32_t> width;
		std::optional<uint32_t> height;
		std::optional<uint16_t> orientation;
		std::optional<uint64_t> date_taken;
		std::vector<std::string> keywords;
		std::optional<double> latitude;
		std::optional<double> longitude;
		core::blob thumbnail;
	};

	get_cached_file_properties_response read_shell_properties(core::file_path path, shell_properties& properties_out);

	struct bgra_pixels
	{
		uint32_t width = 0;
		uint32_t height = 0;
		std::vector<uint8_t> pixels;
	};

	get_cached_file_properties_response get_shell_thumbnail(core::file_path path, core::sizei requested_extent,
	                                                        bool allow_network, bgra_pixels& thumbnail_out);
}
