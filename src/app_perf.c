// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The session's performance counters and the summary of them written to the log at exit.

#include "app_perf.h"

#include "app_version.h"
#include "df_async.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"

#include <stdio.h>

/* One moment's memory, noted while the application still holds it. */
typedef struct df_perf_memory
{
	sys_memory_usage process;
	sys_heap_usage heap;
	df_memory_usage tags[DF_MEMORY_TAG_COUNT];
	uint64_t intern_bytes;
	bool process_known;
} df_perf_memory;

typedef struct df_perf_state
{
	df_thumbnail_counters thumbnail;
	df_db_counters db;
	df_query_counters query;
	df_file_counters file;
	df_hash_counters hash;
	df_index_counters index;
	uint64_t start_ns;
	sys_mutex lock;
	df_perf_memory memory;
} df_perf_state;

static df_perf_state state;

df_thumbnail_counters* df_thumbnail_perf(void)
{
	return &state.thumbnail;
}

df_db_counters* df_db_perf(void)
{
	return &state.db;
}

df_query_counters* df_query_perf(void)
{
	return &state.query;
}

df_file_counters* df_file_perf(void)
{
	return &state.file;
}

df_hash_counters* df_hash_perf(void)
{
	return &state.hash;
}

df_index_counters* df_index_perf(void)
{
	return &state.index;
}

void df_perf_start(void)
{
	state.start_ns = sys_monotonic_ns();
}

void df_perf_note_memory(void)
{
	df_perf_memory* m = &state.memory;
	m->process_known = sys_memory_usage_now(&m->process);
	m->heap = sys_heap_usage_now();
	for (int i = 0; i < DF_MEMORY_TAG_COUNT; ++i)
	{
		m->tags[i] = df_memory_usage_now((df_memory_tag)i);
	}
	m->intern_bytes = df_intern_bytes();
}

static dd_string format_us(uint64_t us, dd_slice_u8 out)
{
	char buf[32];
	int n = 0;
	if (us >= UINT64_C(10000000))
	{
		n = snprintf(buf, sizeof buf, "%.1fs", (double)us / 1000000.0);
	}
	else if (us >= UINT64_C(1000000))
	{
		n = snprintf(buf, sizeof buf, "%.2fs", (double)us / 1000000.0);
	}
	else if (us >= UINT64_C(100000))
	{
		n = snprintf(buf, sizeof buf, "%.0fms", (double)us / 1000.0);
	}
	else if (us >= UINT64_C(10000))
	{
		n = snprintf(buf, sizeof buf, "%.1fms", (double)us / 1000.0);
	}
	else if (us >= UINT64_C(1000))
	{
		n = snprintf(buf, sizeof buf, "%.2fms", (double)us / 1000.0);
	}
	else
	{
		n = snprintf(buf, sizeof buf, "%" PRIu64 "us", us);
	}
	if (n <= 0)
	{
		return df_text_copy(out, df_cs("0us"));
	}
	const size_t len = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1u;
	return df_text_copy(out, (dd_string){(const uint8_t*)buf, len});
}

static dd_string format_avg_us(uint64_t total_us, uint64_t count, dd_slice_u8 out)
{
	if (count == 0)
	{
		return df_text_copy(out, df_cs("0us"));
	}
	return format_us(total_us / count, out);
}

static dd_string format_count(uint64_t n, dd_slice_u8 out)
{
	char raw[32];
	const int len_i = snprintf(raw, sizeof raw, "%" PRIu64, n);
	if (len_i <= 0)
	{
		return df_text_copy(out, df_cs("0"));
	}
	const size_t len = (size_t)len_i;
	char grouped[48];
	size_t g = 0;
	for (size_t i = 0; i < len; i++)
	{
		if (i > 0 && ((len - i) % 3u) == 0 && g + 1u < sizeof grouped)
		{
			grouped[g++] = ',';
		}
		if (g + 1u < sizeof grouped)
		{
			grouped[g++] = raw[i];
		}
	}
	grouped[g] = 0;
	return df_text_copy(out, (dd_string){(const uint8_t*)grouped, g});
}

static dd_string format_size_bytes(uint64_t bytes, dd_slice_u8 out)
{
	const txt_number_size sz = txt_number_round_size(bytes);
	char buf[32];
	int n = 0;
	if (sz.div <= 1u)
	{
		n = snprintf(buf, sizeof buf, "%" PRIu64 " B", bytes);
	}
	else if (sz.dec == 0)
	{
		n = snprintf(buf, sizeof buf, "%" PRIu64 " %.*s", sz.n, (int)sz.unit.len, (const char*)sz.unit.p);
	}
	else
	{
		n = snprintf(buf, sizeof buf, "%" PRIu64 ".%" PRIu64 " %.*s", sz.n, sz.dec, (int)sz.unit.len,
		             (const char*)sz.unit.p);
	}
	if (n <= 0)
	{
		return df_text_copy(out, df_cs("0 B"));
	}
	const size_t len = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1u;
	return df_text_copy(out, (dd_string){(const uint8_t*)buf, len});
}

static void append_row(txt_str_out* out, dd_string area, dd_string op, dd_string runs, dd_string total, dd_string avg,
                       dd_string max_str, dd_string detail)
{
	txt_str_out_add(out, df_cs("| "));
	txt_str_out_add(out, area);
	txt_str_out_add(out, df_cs(" | "));
	txt_str_out_add(out, op);
	txt_str_out_add(out, df_cs(" | "));
	txt_str_out_add(out, runs);
	txt_str_out_add(out, df_cs(" | "));
	txt_str_out_add(out, total);
	txt_str_out_add(out, df_cs(" | "));
	txt_str_out_add(out, avg);
	txt_str_out_add(out, df_cs(" | "));
	txt_str_out_add(out, max_str);
	txt_str_out_add(out, df_cs(" | "));
	txt_str_out_add(out, detail.len > 0 ? detail : df_cs("-"));
	txt_str_out_add(out, df_cs(" |\n"));
}

/* Always in megabytes, so the memory totals can be compared and added up. */
static dd_string format_megabytes(uint64_t bytes, dd_slice_u8 out)
{
	const int n = snprintf((char*)out.p, out.len, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
	return (dd_string){out.p, n > 0 && (size_t)n < out.len ? (size_t)n : 0};
}

/* One consumer's share of the heap. blocks and peak are 0 where they are not counted. */
static void append_heap_part(txt_str_out* out, dd_string name, uint64_t live, uint64_t blocks, uint64_t peak,
                             uint64_t heap_live)
{
	char b1[48], b2[48], b3[48], b4[48], detail[64];
	const dd_string dash = df_cs("-");
	const int dn = snprintf(detail, sizeof detail, "heap-share=%.1f%%",
	                        heap_live != 0 ? (double)live * 100.0 / (double)heap_live : 0.0);
	append_row(out, df_cs("Memory"), name, blocks != 0 ? format_count(blocks, dd_slice_of(b1, sizeof b1)) : dash,
	           format_megabytes(live, dd_slice_of(b2, sizeof b2)),
	           blocks != 0 ? format_size_bytes(live / blocks, dd_slice_of(b3, sizeof b3)) : dash,
	           peak != 0 ? format_megabytes(peak, dd_slice_of(b4, sizeof b4)) : dash,
	           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
}

/* The memory noted by df_perf_note_memory: the process, its heap, and what holds the heap. */
static void append_memory_rows(txt_str_out* out)
{
	const df_perf_memory* m = &state.memory;
	char b1[48], b2[48], b3[48], b4[48], detail[256];

	if (m->process_known)
	{
		const sys_memory_usage* p = &m->process;
		int dn = 0;
		detail[0] = 0;
		/* Windows answers neither. */
		if (p->private_working_set > 0 || p->shared_working_set > 0)
		{
			const dd_string priv = format_megabytes((uint64_t)p->private_working_set, dd_slice_of(b1, sizeof b1));
			const dd_string shared = format_megabytes((uint64_t)p->shared_working_set, dd_slice_of(b2, sizeof b2));
			dn = snprintf(detail, sizeof detail, "private=%.*s; shared=%.*s", (int)priv.len, (const char*)priv.p,
			              (int)shared.len, (const char*)shared.p);
		}
		append_row(out, df_cs("Memory"), df_cs("Working set"), df_cs("-"),
		           format_megabytes((uint64_t)p->working_set, dd_slice_of(b3, sizeof b3)), df_cs("-"),
		           format_megabytes((uint64_t)p->peak_working_set, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});

		const uint64_t commit = p->commit > 0 ? (uint64_t)p->commit : 0;
		const uint64_t outside = commit > m->heap.live_bytes ? commit - m->heap.live_bytes : 0;
		const dd_string out_text = format_megabytes(outside, dd_slice_of(b1, sizeof b1));
		dn = snprintf(detail, sizeof detail, "outside-heap=%.*s (graphics driver; SQLite; stacks; free heap space)",
		              (int)out_text.len, (const char*)out_text.p);
		append_row(out, df_cs("Memory"), df_cs("Commit"), df_cs("-"),
		           format_megabytes(commit, dd_slice_of(b2, sizeof b2)), df_cs("-"), df_cs("-"),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	const uint64_t live = m->heap.live_bytes;
	{
		const sys_heap_usage after = sys_heap_usage_now();
		const dd_string left = format_megabytes(after.live_bytes, dd_slice_of(b4, sizeof b4));
		const int dn = snprintf(detail, sizeof detail, "after-close=%.*s; refused=%" PRIu64, (int)left.len,
		                        (const char*)left.p, after.refused);
		append_row(out, df_cs("Memory"), df_cs("Heap"), format_count(m->heap.live_count, dd_slice_of(b1, sizeof b1)),
		           format_megabytes(live, dd_slice_of(b2, sizeof b2)), df_cs("-"),
		           format_megabytes(m->heap.peak_bytes, dd_slice_of(b3, sizeof b3)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	uint64_t known = 0;
	for (int i = 0; i < DF_MEMORY_TAG_COUNT; ++i)
	{
		const df_memory_usage* u = &m->tags[i];
		append_heap_part(out, df_memory_tag_name((df_memory_tag)i), u->live_bytes, u->live_blocks, u->peak_bytes, live);
		known += u->live_bytes;
	}
	append_heap_part(out, df_cs("Interned strings"), m->intern_bytes, 0, 0, live);
	append_heap_part(out, df_cs("Search index"), state.index.search_index_bytes, 0, 0, live);
	known += m->intern_bytes + state.index.search_index_bytes;
	append_heap_part(out, df_cs("Other"), live > known ? live - known : 0, 0, 0, live);
}

void df_log_perf_summary(void)
{
	const df_thumbnail_counters* t = &state.thumbnail;
	const df_db_counters* d = &state.db;
	const df_query_counters* q = &state.query;
	const df_file_counters* f = &state.file;
	const df_hash_counters* h = &state.hash;
	const df_index_counters* x = &state.index;

	bool has_queue_work = false;
	for (uint32_t i = 0; i < (uint32_t)DF_QUEUE_COUNT; i++)
	{
		if (df_async_stats((df_queue)i).tasks != 0)
		{
			has_queue_work = true;
			break;
		}
	}

	if (f->scans == 0 && f->loads == 0 && f->decodes == 0 && d->read_batches == 0 && d->write_batches == 0 &&
	    q->queries == 0 && q->counts == 0 && h->computed == 0 && x->phash_computed == 0 && t->stage_requests == 0 &&
	    t->plan_requests == 0 && !has_queue_work)
	{
		return;
	}

	const dd_allocator* alloc = df_alloc();
	const size_t report_cap = 24576u;
	uint8_t* report_buf = (uint8_t*)alloc->alloc(alloc->ctx, report_cap);
	if (report_buf == NULL)
	{
		return;
	}

	txt_str_out out = txt_str_out_make(dd_slice_of(report_buf, report_cap));
	txt_str_out_add(&out, df_cs("\n### Diffractor performance results\n\n"
	                            "| Area | Operation | Runs | Total | Average | Maximum | Detail |\n"
	                            "|---|---|---:|---:|---:|---:|---|\n"));

	char b1[48], b2[48], b3[48], b4[48], detail[256];
	const uint64_t now_ns = sys_monotonic_ns();
	const uint64_t uptime_us = state.start_ns != 0 && now_ns >= state.start_ns ? (now_ns - state.start_ns) / 1000u : 0;

	char ver_buf[64];
	const dd_string ver = df_format_version(true, dd_slice_of(ver_buf, sizeof ver_buf));
	int dn = snprintf(detail, sizeof detail, "version=%.*s", (int)ver.len, (const char*)ver.p);
	append_row(&out, df_cs("Session"), df_cs("Uptime"), df_cs("1"), format_us(uptime_us, dd_slice_of(b1, sizeof b1)),
	           df_cs("-"), df_cs("-"), (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});

	append_memory_rows(&out);

	for (uint32_t i = 0; i < (uint32_t)DF_QUEUE_COUNT; i++)
	{
		const df_queue_stats qs = df_async_stats((df_queue)i);
		if (qs.tasks == 0)
		{
			continue;
		}
		const uint64_t total_us = qs.total_ns / 1000u;
		const uint64_t max_us = qs.max_ns / 1000u;
		append_row(&out, df_cs("Queue busy"), df_queue_name((df_queue)i),
		           format_count(qs.tasks, dd_slice_of(b1, sizeof b1)), format_us(total_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(total_us, qs.tasks, dd_slice_of(b3, sizeof b3)),
		           format_us(max_us, dd_slice_of(b4, sizeof b4)), df_cs("-"));
	}

	if (d->read_batches != 0)
	{
		const dd_string tr = format_count(d->thumbnails_read, dd_slice_of(detail, sizeof detail));
		char d2[128];
		dn = snprintf(d2, sizeof d2, "thumbnails=%.*s", (int)tr.len, (const char*)tr.p);
		append_row(&out, df_cs("Database"), df_cs("Thumbnail reads"),
		           format_count(d->read_batches, dd_slice_of(b1, sizeof b1)),
		           format_us(d->read_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(d->read_us, d->read_batches, dd_slice_of(b3, sizeof b3)),
		           format_us(d->read_max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)d2, dn > 0 ? (size_t)dn : 0});
	}

	if (d->write_batches != 0)
	{
		char p1[32], p2[32];
		const dd_string iw = format_count(d->items_written, dd_slice_of(p1, sizeof p1));
		const dd_string tw = format_count(d->thumbs_written, dd_slice_of(p2, sizeof p2));
		dn = snprintf(detail, sizeof detail, "items=%.*s; thumbnails=%.*s", (int)iw.len, (const char*)iw.p, (int)tw.len,
		              (const char*)tw.p);
		append_row(&out, df_cs("Database"), df_cs("Writes"), format_count(d->write_batches, dd_slice_of(b1, sizeof b1)),
		           format_us(d->write_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(d->write_us, d->write_batches, dd_slice_of(b3, sizeof b3)),
		           format_us(d->write_max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	if (q->queries != 0)
	{
		char p1[32];
		const dd_string qi = format_count(q->query_items, dd_slice_of(p1, sizeof p1));
		dn = snprintf(detail, sizeof detail, "items=%.*s", (int)qi.len, (const char*)qi.p);
		append_row(&out, df_cs("Query"), df_cs("Match"), format_count(q->queries, dd_slice_of(b1, sizeof b1)),
		           format_us(q->query_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(q->query_us, q->queries, dd_slice_of(b3, sizeof b3)),
		           format_us(q->query_max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	if (q->materializations != 0)
	{
		char p1[32];
		const dd_string mi = format_count(q->materialize_items, dd_slice_of(p1, sizeof p1));
		dn = snprintf(detail, sizeof detail, "items=%.*s", (int)mi.len, (const char*)mi.p);
		append_row(&out, df_cs("Query"), df_cs("Materialize"),
		           format_count(q->materializations, dd_slice_of(b1, sizeof b1)),
		           format_us(q->materialize_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(q->materialize_us, q->materializations, dd_slice_of(b3, sizeof b3)),
		           format_us(q->materialize_max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	if (q->counts != 0)
	{
		append_row(&out, df_cs("Query"), df_cs("Count"), format_count(q->counts, dd_slice_of(b1, sizeof b1)),
		           format_us(q->count_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(q->count_us, q->counts, dd_slice_of(b3, sizeof b3)), df_cs("-"), df_cs("-"));
	}

	if (q->index_answers != 0)
	{
		char p1[32];
		const dd_string sf = format_count(q->index_scanned_folders, dd_slice_of(p1, sizeof p1));
		dn = snprintf(detail, sizeof detail, "changed-folders-scanned=%.*s", (int)sf.len, (const char*)sf.p);
		append_row(&out, df_cs("Query"), df_cs("Search index"),
		           format_count(q->index_answers, dd_slice_of(b1, sizeof b1)), df_cs("-"), df_cs("-"), df_cs("-"),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	if (x->search_index_builds != 0)
	{
		char p1[32], p2[32];
		const dd_string docs = format_count(x->search_index_docs, dd_slice_of(p1, sizeof p1));
		const dd_string bytes = format_size_bytes(x->search_index_bytes, dd_slice_of(p2, sizeof p2));
		dn = snprintf(detail, sizeof detail, "items=%.*s; memory=%.*s", (int)docs.len, (const char*)docs.p,
		              (int)bytes.len, (const char*)bytes.p);
		append_row(&out, df_cs("Index"), df_cs("Search index build"),
		           format_count(x->search_index_builds, dd_slice_of(b1, sizeof b1)),
		           format_us(x->search_index_build_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(x->search_index_build_us, x->search_index_builds, dd_slice_of(b3, sizeof b3)),
		           format_us(x->search_index_build_max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	if (f->scans != 0)
	{
		char p1[32];
		const dd_string me = format_count(f->metadata_errors, dd_slice_of(p1, sizeof p1));
		dn = snprintf(detail, sizeof detail, "metadata-errors=%.*s", (int)me.len, (const char*)me.p);
		append_row(&out, df_cs("Files"), df_cs("Scan"), format_count(f->scans, dd_slice_of(b1, sizeof b1)),
		           format_us(f->scan_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(f->scan_us, f->scans, dd_slice_of(b3, sizeof b3)),
		           format_us(f->scan_max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	if (f->loads != 0)
	{
		append_row(&out, df_cs("Files"), df_cs("Load"), format_count(f->loads, dd_slice_of(b1, sizeof b1)),
		           format_us(f->load_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(f->load_us, f->loads, dd_slice_of(b3, sizeof b3)),
		           format_us(f->load_max_us, dd_slice_of(b4, sizeof b4)), df_cs("-"));
	}

	if (f->decodes != 0)
	{
		char p1[32];
		const dd_string db = format_size_bytes(f->decode_bytes, dd_slice_of(p1, sizeof p1));
		dn = snprintf(detail, sizeof detail, "bytes=%.*s", (int)db.len, (const char*)db.p);
		append_row(&out, df_cs("Files"), df_cs("Decode"), format_count(f->decodes, dd_slice_of(b1, sizeof b1)),
		           format_us(f->decode_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(f->decode_us, f->decodes, dd_slice_of(b3, sizeof b3)),
		           format_us(f->decode_max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	if (h->computed != 0 || h->failed != 0 || x->pass_files != 0)
	{
		char p1[32], p2[32];
		const dd_string hb = format_size_bytes(h->bytes, dd_slice_of(p1, sizeof p1));
		const dd_string hf = format_count(h->failed, dd_slice_of(p2, sizeof p2));
		dn = snprintf(detail, sizeof detail, "bytes=%.*s; failed=%.*s", (int)hb.len, (const char*)hb.p, (int)hf.len,
		              (const char*)hf.p);
		append_row(&out, df_cs("Hash"), df_cs("CRC"), format_count(h->computed, dd_slice_of(b1, sizeof b1)),
		           format_us(h->us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(h->us, h->computed, dd_slice_of(b3, sizeof b3)),
		           format_us(h->max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});

		const uint64_t files_walked = x->pass_files;
		const uint64_t crc_held = x->pass_crc_held;
		const int32_t crc_pct = files_walked == 0 ? 0 : (int32_t)((crc_held * 100u) / files_walked);
		const dd_string ch = format_count(crc_held, dd_slice_of(p1, sizeof p1));
		const dd_string dg = format_count(x->pass_dup_groups, dd_slice_of(p2, sizeof p2));
		dn = snprintf(detail, sizeof detail, "held=%.*s (%" PRId32 "%%); duplicate-groups=%.*s", (int)ch.len,
		              (const char*)ch.p, crc_pct, (int)dg.len, (const char*)dg.p);
		append_row(&out, df_cs("Hash"), df_cs("CRC last pass"), format_count(files_walked, dd_slice_of(b1, sizeof b1)),
		           df_cs("-"), df_cs("-"), df_cs("-"), (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	if (x->phash_computed != 0 || x->pass_pictures != 0)
	{
		char p1[32];
		const dd_string pb = format_size_bytes(x->phash_bytes, dd_slice_of(p1, sizeof p1));
		dn = snprintf(detail, sizeof detail,
		              "bytes=%.*s; usable=%" PRIu64 "; declined=%" PRIu64 "; unreadable=%" PRIu64 "; "
		              "unpersisted=%" PRIu64 "; unwritten=%" PRIu64 "; presence=%" PRIu64,
		              (int)pb.len, (const char*)pb.p, x->phash_usable, x->phash_declined, x->phash_unreadable,
		              x->phash_unpersisted, x->phash_unwritten, x->phash_presence);
		append_row(&out, df_cs("Hash"), df_cs("Perceptual"),
		           format_count(x->phash_computed, dd_slice_of(b1, sizeof b1)),
		           format_us(x->phash_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(x->phash_us, x->phash_computed, dd_slice_of(b3, sizeof b3)),
		           format_us(x->phash_max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	if (t->stage_requests != 0 || t->plan_requests != 0)
	{
		const int32_t dropped_pct = t->plan_requests == 0 ? 0 : (int32_t)((t->plan_dropped * 100u) / t->plan_requests);
		const int32_t discarded_pct = t->stage_decodes == 0 ? 0
		                                                    : (int32_t)((t->stage_discarded * 100u) / t->stage_decodes);

		dn = snprintf(detail, sizeof detail,
		              "requested=%" PRIu64 "; dropped=%" PRIu64 " (%" PRId32 "%%); peak=%" PRIu32 "; "
		              "scanned=%" PRIu64 "; stale=%" PRIu64,
		              t->plan_requests, t->plan_dropped, dropped_pct, t->plan_peak, t->scan_thumbs_scanned,
		              t->scan_completions_stale);
		append_row(&out, df_cs("Thumbnails"), df_cs("Plan"), format_count(t->plans, dd_slice_of(b1, sizeof b1)),
		           df_cs("-"), df_cs("-"), df_cs("-"), (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});

		char p1[32];
		const dd_string sb = format_size_bytes(t->source_bytes, dd_slice_of(p1, sizeof p1));
		dn = snprintf(detail, sizeof detail, "bytes=%.*s; peak-backlog=%" PRIu32 "; decoders-full=%" PRIu64,
		              (int)sb.len, (const char*)sb.p, t->decode_backlog_peak, t->reader_waits);
		append_row(&out, df_cs("Thumbnails"), df_cs("Read"), format_count(t->source_reads, dd_slice_of(b1, sizeof b1)),
		           format_us(t->source_read_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(t->source_read_us, t->source_reads, dd_slice_of(b3, sizeof b3)),
		           format_us(t->source_read_max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});

		dn = snprintf(detail, sizeof detail, "surfaces-adopted=%" PRIu64, t->surfaces_adopted);
		append_row(&out, df_cs("Thumbnails"), df_cs("Decode"),
		           format_count(t->source_reads, dd_slice_of(b1, sizeof b1)),
		           format_us(t->decode_us, dd_slice_of(b2, sizeof b2)),
		           format_avg_us(t->decode_us, t->source_reads, dd_slice_of(b3, sizeof b3)),
		           format_us(t->decode_max_us, dd_slice_of(b4, sizeof b4)),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});

		dn = snprintf(detail, sizeof detail,
		              "skipped=%" PRIu64 "; coalesced=%" PRIu64 "; decodes=%" PRIu64 "; discarded=%" PRIu64 " (%" PRId32
		              "%%); published-db=%" PRIu64 "; published-shell=%" PRIu64 "; retries=%" PRIu64
		              "; failures=%" PRIu64,
		              t->stage_skipped, t->stage_coalesced, t->stage_decodes, t->stage_discarded, discarded_pct,
		              t->published_db, t->published_shell, t->shell_retries, t->load_failures);
		append_row(&out, df_cs("Thumbnails"), df_cs("Stage"),
		           format_count(t->stage_requests, dd_slice_of(b1, sizeof b1)), df_cs("-"), df_cs("-"), df_cs("-"),
		           (dd_string){(const uint8_t*)detail, dn > 0 ? (size_t)dn : 0});
	}

	const size_t final_len = out.len < report_cap ? out.len : report_cap - 1u;
	df_log(df_cs("perf results"), (dd_string){report_buf, final_len});
	alloc->free(alloc->ctx, report_buf, report_cap);
}
