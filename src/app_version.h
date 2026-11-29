// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's version and build, which app.cpp defines, and how they read.
//
// A version is major.minor.patch, as releases, tags and the Store name it: 1.27.4. Builds up to 1.27.4.1316 named
// themselves in two parts, the major folded into the minor - 127.4 - and they still report and expect that form, so
// diffractor.com's update check answers in it. app_version reads either, so both compare as the same version.

#pragma once

extern const std::string_view s_app_version;
extern const std::string_view g_app_build;

namespace df
{
	struct app_version
	{
		int major = 0;
		int minor = 0;
		int patch = 0;

		// "1.27.4", or the two-part "127.4" older builds and the update check use. A trailing build number - the 1316
		// of 1.27.4.1316 or 127.4.1316 - is not part of the version.
		explicit app_version(std::string_view text);

		// The release line a version belongs to - 127 for 1.27.4 - as the crash skip list has always tagged it.
		int line() const { return major * 100 + minor; }
		std::string to_string() const;

		friend auto operator<=>(const app_version&, const app_version&) = default;
	};

	std::string format_version(bool short_text);
}
