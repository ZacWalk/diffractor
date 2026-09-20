// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The test program's entry point. It can run audited cases before platform startup, run the usual
// console tests, or serve an agent's session while reporting a fault's stack on stderr.

#include "app.h"
#include "df_base.h"
#include "test_fixtures.h"
#include "test_runner.h"

#include "libdesktop/platform/app.h"
#include "libdesktop/sys/console.h"

#include <string.h>

static bool isolated_case(int argc, char** argv, dd_string* out)
{
	static const char name[] = "test-isolated";
	for (int i = 1; i < argc; ++i)
	{
		const char* arg = argv[i];
		if (arg[0] == '/' || arg[0] == '-')
		{
			arg += arg[0] == '-' && arg[1] == '-' ? 2 : 1;
			if (strncmp(arg, name, sizeof name - 1) == 0 &&
			    (arg[sizeof name - 1] == '\0' || arg[sizeof name - 1] == ':'))
			{
				*out = df_cs(argc == 2 && arg[sizeof name - 1] == ':' ? arg + sizeof name : "");
				return true;
			}
		}
	}
	return false;
}

static bool tracker_fixture_arg(int argc, char** argv, dd_string* out)
{
	static const char name[] = "test-tracker-fixture";
	for (int i = 1; i < argc; ++i)
	{
		const char* arg = argv[i];
		if (arg[0] == '/' || arg[0] == '-')
		{
			const char* option = arg + (arg[0] == '-' && arg[1] == '-' ? 2 : 1);
			if (strlen(option) >= sizeof name - 1 &&
			    df_text_ieq(dd_string_make((const uint8_t*)option, sizeof name - 1), df_cs(name)))
			{
				*out = df_cs(argc == 2 && arg[0] == '-' && option == arg + 1 &&
				                     strncmp(option, name, sizeof name - 1) == 0 && option[sizeof name - 1] == ':'
				                 ? option + sizeof name
				                 : "");
				return true;
			}
		}
	}
	return false;
}

int main(int argc, char** argv)
{
	/* A failed check or a fault reports its stack on stderr, in a test run and in an agent's session alike (dd_test.h);
	   a dump goes beside the program. */
	dd_test_crash_install(NULL);
	dd_string data_folder;
	const dd_status created = df_test_platform_data_create(&data_folder);
	if (created != DD_OK)
	{
		(void)sys_console_write_text(SYS_STREAM_ERR, df_cs("Could not create a private test data folder.\n"), NULL);
		return 1;
	}
	df_test_temps_use_base(data_folder);
	dd_string isolated;
	int result;
	if (tracker_fixture_arg(argc, argv, &isolated))
	{
		result = df_test_run_tracker_fixture(isolated);
		df_intern_shutdown();
	}
	else if (isolated_case(argc, argv, &isolated))
	{
		result = df_test_run_isolated(isolated);
		df_intern_shutdown();
	}
	else
	{
		pf_config config;
		pf_app app;
		df_app_config(&config, &app, df_test_run);
		config.data_place = PF_DATA_FOLDER;
		config.data_folder = data_folder;
		result = pf_run(&config, &app);
	}
	if (df_test_platform_data_remove() != 0)
	{
		(void)sys_console_write_text(SYS_STREAM_ERR, df_cs("Could not remove the private test data folder.\n"), NULL);
		return 1;
	}
	return result;
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
