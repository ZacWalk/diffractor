// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Application entry point. Kept apart from app.c so the test program, tests/test_main.c, links the
// application with a main of its own.

#include "app.h"

#include "libdesktop/platform/app.h"

int main(void)
{
	pf_config config;
	pf_app app;
	df_app_config(&config, &app, NULL);
	return pf_run(&config, &app);
}
