// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Linux platform test suite list for test_runner.c.

#include "test_fixtures.h"
#include "test_runner.h"

#include <execinfo.h>
#include <unistd.h>

size_t df_test_platform_capture_stack(void** frames, size_t max)
{
	void* all[64];
	const int n = backtrace(all, (int)(max + 2 < 64 ? max + 2 : 64));
	const size_t kept = n > 2 ? (size_t)n - 2 : 0;
	for (size_t i = 0; i < kept; ++i)
	{
		frames[i] = all[i + 2];
	}
	return kept;
}

df_test_suite_list df_test_platform_suites(void)
{
	static const dd_test_suite* const suites[] = {
		&df_test_platform_linux_suite,
		&df_test_platform_linux_mtp_suite,
	};
	df_test_suite_list list;
	list.p = suites;
	list.len = sizeof suites / sizeof suites[0];
	return list;
}

bool df_test_create_directory_symlink(dd_string target, dd_string link_path)
{
	char tbuf[DF_PATH_CAP];
	char lbuf[DF_PATH_CAP];
	if (target.len >= sizeof tbuf || link_path.len >= sizeof lbuf)
	{
		return false;
	}
	const dd_string ts = df_text_copy(dd_slice_of((uint8_t*)tbuf, sizeof tbuf), target);
	const dd_string ls = df_text_copy(dd_slice_of((uint8_t*)lbuf, sizeof lbuf), link_path);
	(void)ts;
	(void)ls;
	return symlink(tbuf, lbuf) == 0;
}
