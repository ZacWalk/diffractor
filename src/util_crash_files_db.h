// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Crash-loop protection. Records which media files were open when the process faulted - by the process
// itself, or where its crash is reported by the next start, from the report it left - so the next launch does not
// scan them again, and keeps that list bounded, attributed and recoverable.

#ifndef DF_UTIL_CRASH_FILES_DB_H
#define DF_UTIL_CRASH_FILES_DB_H

#include "df_base.h"
#include "libdesktop/sys/sync.h"

enum
{
	DF_CRASH_FILES_MAX_ENTRIES = 512
};

typedef struct df_crash_open_file
{
	uint64_t id;
	dd_string path;    /* interned */
	dd_string context; /* interned or static */
	uint32_t thread_id;
	uint32_t work; /* sys_crash_add_work id */
} df_crash_open_file;

typedef struct df_crash_reported_open_file
{
	dd_string path;
	uint32_t thread_id;
} df_crash_reported_open_file;

typedef struct df_crash_files_db
{
	char path[DF_PATH_CAP];
	char release_tag[32];
	bool publish_open_files;
	df_hash crash_files; /* df_hash_string_nocase(path) -> 1 */
	size_t lines_on_disk;
	df_array open_files; /* df_crash_open_file */
	uint64_t next_open_file_id;
	sys_mutex mtx;
} df_crash_files_db;

/* Computes the release line tag (e.g. "127" for "1.27.6") into out and returns a view of it. */
dd_string df_crash_files_release_tag(dd_string app_version, dd_slice_u8 out);

/* Initializes db, loading existing entries from path for release_tag. */
void df_crash_files_db_init(df_crash_files_db* db, dd_string path, dd_string release_tag, bool publish_open_files);
void df_crash_files_db_free(df_crash_files_db* db);

bool df_crash_files_is_known(const df_crash_files_db* db, dd_string path);
size_t df_crash_files_skipped_count(const df_crash_files_db* db);
bool df_crash_files_is_full(const df_crash_files_db* db);

/* Records an open file for crash attribution; returns an id to pass to df_crash_files_remove_open, or 0 when there was
   no room to record it, which df_crash_files_remove_open ignores. */
uint64_t df_crash_files_add_open(df_crash_files_db* db, dd_string path, dd_string context);
void df_crash_files_remove_open(df_crash_files_db* db, uint64_t id);

typedef struct df_crash_files_scratch
{
	uint8_t bytes[16384];
} df_crash_files_scratch;

/* Crash-handler safe: they allocate nothing and wait a bounded time for the list's lock, which the thread that crashed
   may hold, and give up with a log line. Flush appends what crashed_thread had open - or every open file where it had
   none - to the list on disk. Its caller owns scratch until the append returns. The log names each open file's type and stage. */
void df_crash_files_flush_open(df_crash_files_db* db, uint32_t crashed_thread, df_crash_files_scratch* scratch);
void df_crash_files_log_open(df_crash_files_db* db, uint32_t crashed_thread);

/* Records files from a previous run's crash report (files is a df_array of df_crash_reported_open_file). Not locked:
   called at startup, before any work reads the list. The caller owns scratch until this returns. */
size_t df_crash_files_record_reported(df_crash_files_db* db, const df_array* files, uint32_t faulting_thread,
                                      df_crash_files_scratch* scratch);

/* The process's list, made on first use from diffractor-files-that-crash.txt - beside the program if it is there, else
   in the system data folder - and read with no lock once made. Shutdown frees it after the workers stop. */
df_crash_files_db* df_crash_files(void);
void df_crash_files_shutdown(void);

/* The crash handler's calls: flush and log the process's list as made, holding it against shutdown with a bounded
   wait. They never make it; a crash before it is made had nothing open to record. */
void df_flush_open_files_to_crash_files_list(uint32_t crashed_thread);
void df_log_open_files_to_crash_files_list(uint32_t crashed_thread);

#endif
