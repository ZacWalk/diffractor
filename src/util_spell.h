// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Spell checking integration over libdesktop's system spell checker (pf_spell_*).

#ifndef DF_UTIL_SPELL_H
#define DF_UTIL_SPELL_H

#include "df_base.h"

/* Opens the system spell checker for language (a BCP 47 tag like "en-US", or empty for the user's own).
   UI thread. */
dd_status df_spell_open(dd_string language);

/* Ensures the default user-language checker has been opened if the platform supports PF_CAP_SPELLING.
   UI thread. */
void df_spell_lazy_load(void);

/* Whether a system spell checker handle is open and ready. */
bool df_spell_is_ready(void);

/* The language tag passed to df_spell_open (or empty for user default). */
dd_string df_spell_language(void);

/* Whether word is valid according to the open checker. Where no system checker exists, every word passes.
   UI thread. */
bool df_spell_check(dd_string word);

/* Up to PF_SPELL_SUGGESTIONS suggestions for word, written into storage and returned as views in out.
   UI thread. */
dd_status df_spell_suggest(dd_string word, dd_slice_u8 storage, dd_slice_string out, size_t* count);

/* Adds word to the user's system dictionary. UI thread. */
dd_status df_spell_add(dd_string word);

/* Resets module state (for tests). */
void df_spell_reset(void);

#endif
