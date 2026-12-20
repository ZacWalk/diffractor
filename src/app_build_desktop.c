// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Build-variant flags for standard desktop builds.

#include "app_version.h"

bool df_package_updates(void)
{
	return false;
}

bool df_store_build(void)
{
	return false;
}
