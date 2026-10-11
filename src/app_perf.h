// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Session-aggregate performance diagnostics: what thumbnails, the database, queries, files, the
// index and the worker queues cost this session, summarised once at exit.

#ifndef DF_APP_PERF_H
#define DF_APP_PERF_H

#include "df_base.h"
#include "libdesktop/sys/atomic.h"

typedef struct df_thumbnail_counters
{
	uint32_t plans;
	uint64_t plan_requests;
	uint64_t plan_dropped;
	uint32_t plan_peak;
	uint64_t scan_thumbs_scanned;
	uint64_t scan_completions_stale;
	uint64_t source_reads;
	uint64_t source_bytes;
	uint64_t source_read_us;
	uint32_t source_read_max_us;
	uint64_t decode_us;
	uint32_t decode_max_us;
	uint32_t decode_backlog_peak;
	uint64_t reader_waits;
	uint64_t surfaces_adopted;
	uint64_t stage_requests;
	uint64_t stage_skipped;
	uint64_t stage_coalesced;
	uint64_t stage_decodes;
	uint64_t stage_discarded;
	uint64_t published_db;
	uint64_t published_shell;
	uint64_t shell_retries;
	uint64_t load_failures;
} df_thumbnail_counters;

typedef struct df_db_counters
{
	uint64_t read_batches;
	uint64_t thumbnails_read;
	uint64_t read_us;
	uint32_t read_max_us;
	uint64_t write_batches;
	uint64_t items_written;
	uint64_t thumbs_written;
	uint64_t write_us;
	uint32_t write_max_us;
} df_db_counters;

typedef struct df_query_counters
{
	uint64_t queries;
	uint64_t query_us;
	uint32_t query_max_us;
	uint64_t query_items;
	uint64_t materializations;
	uint64_t materialize_us;
	uint32_t materialize_max_us;
	uint64_t materialize_items;
	uint64_t counts;
	uint64_t count_us;
	uint64_t index_answers;
	uint64_t index_scanned_folders;
} df_query_counters;

typedef struct df_file_counters
{
	uint64_t scans;
	uint64_t scan_us;
	uint32_t scan_max_us;
	uint64_t loads;
	uint64_t load_us;
	uint32_t load_max_us;
	uint64_t decodes;
	uint64_t decode_us;
	uint32_t decode_max_us;
	uint64_t decode_bytes;
	uint64_t metadata_errors;
} df_file_counters;

typedef struct df_hash_counters
{
	uint64_t computed;
	uint64_t failed;
	uint64_t bytes;
	uint64_t us;
	uint32_t max_us;
} df_hash_counters;

typedef struct df_index_counters
{
	uint64_t phash_computed;
	uint64_t phash_usable;
	uint64_t phash_declined;
	uint64_t phash_unreadable;
	uint64_t phash_unpersisted;
	uint64_t phash_unwritten;
	uint64_t phash_presence;
	uint64_t phash_bytes;
	uint64_t phash_us;
	uint32_t phash_max_us;

	uint32_t pass_files;
	uint32_t pass_crc_held;
	uint32_t pass_dup_groups;
	uint32_t pass_pictures;
	uint32_t pass_buckets;
	uint32_t pass_candidates;
	uint32_t pass_wanted;
	uint32_t pass_usable_held;
	uint32_t pass_declined_held;
	uint32_t pass_uninvited;
	uint32_t pass_matched;
	uint32_t pass_crowded;

	uint32_t pass_dims_unknown;
	uint32_t pass_aspect_solo;
	uint32_t pass_aspect_solo_swap;
	uint32_t pass_matched_cross_aspect;

	uint64_t search_index_builds;
	uint64_t search_index_build_us;
	uint32_t search_index_build_max_us;
	uint64_t search_index_docs;
	uint64_t search_index_bytes;
} df_index_counters;

/* Process-wide counter blocks. Fields are updated atomically or under the owning queue. */
df_thumbnail_counters* df_thumbnail_perf(void);
df_db_counters* df_db_perf(void);
df_query_counters* df_query_perf(void);
df_file_counters* df_file_perf(void);
df_hash_counters* df_hash_perf(void);
df_index_counters* df_index_perf(void);

/* Marks the session start time for uptime reporting; called once at startup. */
void df_perf_start(void);

/* Notes what memory the application holds for df_log_perf_summary's memory rows. df_app_stop calls it before it takes
   anything down, since by the time the summary is written much of it has been freed. */
void df_perf_note_memory(void);

/* Updates a 32-bit maximum atomically. */
static inline void df_perf_max_u32(uint32_t* slot, uint32_t value)
{
	uint32_t cur = sys_atomic_load_u32(slot);
	while (value > cur && !sys_atomic_compare_exchange_u32(slot, &cur, value))
	{
	}
}

/* Writes the whole-session summary as one grouped block, or nothing at all when the app did no
   measurable work, so an idle run adds no log noise. */
void df_log_perf_summary(void);

#endif
