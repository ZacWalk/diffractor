// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Linux stand-ins for Diffractor's Windows-only media-shell integrations (scanner, burner, wallpaper,
// shell property store). Portable devices (MTP) live in platform_linux_mtp.cpp.

#include "pch.h"
#include "platform_media_shell.h"

bool df::can_set_desktop_wallpaper()
{
	return false;
}

void df::set_desktop_wallpaper(core::file_path)
{
}

bool df::has_burner()
{
	return false;
}

bool df::burn_to_cd(const std::vector<core::file_path>&, const std::vector<core::folder_path>&)
{
	return false;
}

bool df::can_scan()
{
	return false;
}

df::scan_result df::scan(core::folder_path)
{
	return {};
}

platform::file_op_result df::write_shell_tags(core::file_path, const std::vector<std::string>&)
{
	return {platform::file_op_result_code::failed, "shell tags are not available on this platform"};
}

platform::file_op_result df::write_shell_metadata(core::file_path, const metadata_result&)
{
	return {platform::file_op_result_code::failed, "shell properties are not available on this platform"};
}

df::metadata_result df::read_shell_metadata(core::file_path)
{
	return {};
}

df::get_cached_file_properties_response df::read_shell_properties(core::file_path, shell_properties&)
{
	return get_cached_file_properties_response::fail;
}

df::get_cached_file_properties_response df::get_shell_thumbnail(core::file_path, core::sizei, bool, bgra_pixels&)
{
	return get_cached_file_properties_response::fail;
}

#ifndef __linux__
df::portable_devices_t df::portable_devices()
{
	return {};
}

std::vector<df::portable_file_t> df::portable_device_files(std::string_view, const std::vector<std::string_view>&,
                                                           const core::cancel_token&)
{
	return {};
}

df::portable_copy_result df::copy_from_portable_device(std::string_view, const std::vector<portable_copy_t>&,
                                                       const core::cancel_token&,
                                                       const std::function<void(size_t tried)>&)
{
	return {};
}
#endif
