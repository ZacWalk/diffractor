// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's part in its crash reports, which libdesktop writes and sends (sys/crash.h, web/crash.h):
// what a run tells its report of itself, the crash-loop protection a report a crashed run left earns, the
// hand-off that sends it once the window is up, and where reports go.

#ifndef DF_APP_CRASH_REPORT_H
#define DF_APP_CRASH_REPORT_H

#include "df_base.h"
#include "libdesktop/web/crash.h"

struct df_crash_files_db;
struct df_crash_files_scratch;

/* Where Diffractor's crash reports go, and how its zip is compressed. */
web_crash_destination df_crash_report_destination(void);

/* Whether this run may report to diffractor.com at all. */
bool df_run_reports_to_diffractor(void);

/* Formats what the run tells a crash report of itself into out and returns a view of it. */
dd_string df_crash_report_text(dd_slice_u8 out);

/* Writes df_crash_report_text into sys_crash_set_text. */
void df_keep_crash_report_text(void);

dd_status df_read_crash_reports(dd_string folder, web_crash_reports* reports);

/* Records the files the runs that wrote these reports had open when they crashed, for this release line. */
size_t df_record_reported_crash_files(struct df_crash_files_db* files, const web_crash_reports* reports,
                                      struct df_crash_files_scratch* scratch);

/* Startup hand-off: records crash files, then holds reports and policy until df_send_collected_crash_reports
   runs on a worker. Takes ownership of *reports and zeroes *reports. */
void df_collect_crash_reports(struct df_crash_files_db* files, web_crash_reports* reports,
                              const web_crash_policy* policy, struct df_crash_files_scratch* scratch);

/* Sends collected crash reports (once) and frees them. Returns how many were sent. */
size_t df_send_collected_crash_reports(void);

/* Overrides the crash report HTTP transport for tests. Pass NULL to restore default network transport. */
void df_crash_report_set_transport_for_test(int32_t (*post)(void* ctx, const web_request* request), void* ctx);

#endif
