// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Top-N tracking container. Maintains a sorted list of the
// N largest or most frequent items for statistical summaries.

#ifndef DF_UTIL_TOP_H
#define DF_UTIL_TOP_H

#include "df_base.h"
#include "util_text.h"

/* Selects up to limit most frequent words from counts (breaking ties case-insensitively), then sorts the
   selected words case-insensitively and appends their dd_string values to out (df_array of dd_string).
   The strings point into counts->arena. */
dd_status df_top_strings(const df_text_word_counts* counts, size_t limit, df_array* out);

#endif
