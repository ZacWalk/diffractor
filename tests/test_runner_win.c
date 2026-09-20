// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows platform test suite list for test_runner.c.

#include "test_fixtures.h"
#include "test_runner.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

size_t df_test_platform_capture_stack(void** frames, size_t max)
{
	return (size_t)CaptureStackBackTrace(2, (DWORD)(max < 62 ? max : 62), frames, NULL);
}

df_test_suite_list df_test_platform_suites(void)
{
	static const dd_test_suite* const suites[] = {
		&df_test_platform_win_suite,
	};
	df_test_suite_list list;
	list.p = suites;
	list.len = sizeof suites / sizeof suites[0];
	return list;
}

bool df_test_create_directory_symlink(dd_string target, dd_string link_path)
{
	wchar_t wtarget[DF_PATH_CAP];
	wchar_t wlink[DF_PATH_CAP];
	const int nt = MultiByteToWideChar(CP_UTF8, 0, (const char*)target.p, (int)target.len, wtarget, DF_PATH_CAP - 1);
	const int nl = MultiByteToWideChar(CP_UTF8, 0, (const char*)link_path.p, (int)link_path.len, wlink, DF_PATH_CAP - 1);
	if (nt <= 0 || nl <= 0)
	{
		return false;
	}
	wtarget[nt] = L'\0';
	wlink[nl] = L'\0';
	const DWORD flags = SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
	return CreateSymbolicLinkW(wlink, wtarget, flags) != 0;
}
