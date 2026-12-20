// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Lets an app-private typed slot use the shared slot's address-selected lock.

#ifndef DF_SHARED_SLOT_INTERNAL_H
#define DF_SHARED_SLOT_INTERNAL_H

#include <stdint.h>

/* Hold across the pointer access and any retain that depends on it, not across a release. */
uint32_t* df_shared_slot_lock(const void* address);
void df_shared_slot_unlock(uint32_t* lock);

#endif
