// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The duplicate report: a read-only measurement, over a real library, of what perceptual-hash duplicate
// grouping does, which the duplicate_report agent tool runs.

#ifndef DF_APP_DUP_REPORT_H
#define DF_APP_DUP_REPORT_H

#include "crypto.h"
#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct df_duplicate_report_test_photo
{
	dd_string path;
	uint64_t created_key;
	df_phash_rotations phash;
} df_duplicate_report_test_photo;

typedef struct df_duplicate_report_test_photo_view
{
	const df_duplicate_report_test_photo* p;
	size_t len;
} df_duplicate_report_test_photo_view;

typedef struct df_duplicate_report_anchor_stats
{
	size_t sets;
	size_t grouped_photos;
	size_t declined_capture_times;
} df_duplicate_report_anchor_stats;

typedef void df_dup_report_print_fn(void* ctx, dd_string line);

/* Reports to print(ctx, line) as it goes, and to output_text file too when non-empty. A run that cancel cancels
   past cancel_gen stops at its next folder or file, and reports that it stopped; cancel may be NULL.
   Returns 0 once the report is complete, 1 on error or when stopped. Any thread. */
int32_t df_run_duplicate_report(dd_string folder_text, dd_string output_text, df_dup_report_print_fn* print, void* ctx,
                                const df_cancel* cancel, uint32_t cancel_gen);

df_duplicate_report_anchor_stats df_calc_duplicate_report_anchor_stats_for_tests(
	df_duplicate_report_test_photo_view photos);

#ifdef __cplusplus
}
#endif

#endif
