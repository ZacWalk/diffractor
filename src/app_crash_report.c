// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's part in its crash reports, over libdesktop's sys/crash.h and web/crash.h.

#include "app_crash_report.h"

#include "app_command_line.h"
#include "app_version.h"
#include "crypto.h"
#include "df_async.h"
#include "libdesktop/sys/crash.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/web/client.h"
#include "util_crash_files_db.h"
#include "util_interfaces.h"
#include "util_zip.h"

#include <stdio.h>

static sys_mutex g_collected_mutex;
static web_crash_reports g_collected_reports;
static web_crash_policy g_collected_policy;
static int32_t (*g_test_transport_post)(void* ctx, const web_request* request);
static void* g_test_transport_ctx;

void df_crash_report_set_transport_for_test(int32_t (*post)(void* ctx, const web_request* request), void* ctx)
{
	sys_mutex_lock_exclusive(&g_collected_mutex);
	g_test_transport_post = post;
	g_test_transport_ctx = ctx;
	sys_mutex_unlock_exclusive(&g_collected_mutex);
}

static void crash_log(void* ctx, dd_string line)
{
	(void)ctx;
	df_log(df_cs("crash reports"), line);
}

web_crash_destination df_crash_report_destination(void)
{
	web_crash_destination dest;
	memset(&dest, 0, sizeof dest);
	dest.host = df_cs("diffractor.com");
	dest.product = df_cs("Diffractor");
	dest.app_stem = df_cs("diffractor");
	dest.release_field = df_cs("diffractor");
	dest.deflate.compress = df_deflate_raw;
	dest.log.write = crash_log;
	dest.alloc = df_alloc();
	dest.cancel = df_async_web_cancel();
	sys_mutex_lock_shared(&g_collected_mutex);
	dest.transport.post = g_test_transport_post;
	dest.transport.ctx = g_test_transport_ctx;
	sys_mutex_unlock_shared(&g_collected_mutex);
	return dest;
}

bool df_run_reports_to_diffractor(void)
{
	if (df_store_build())
	{
		return false;
	}
	const df_command_line* cl = df_command_line_get();
	return cl->profile_folder[0] == 0 && !cl->console_test &&
	       !(ui_agent_command_line_wanted(&cl->agent) && cl->agent.session && !df_network_allowed());
}

dd_string df_crash_report_text(dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return df_string_empty();
	}

	const char* config = df_debug_build() ? "debug" : "release";
	size_t run_len = 0;
	char run_buf[512];
	if (web_crash_run_text(df_app_version_text(), df_app_build_text(), df_run_reports_to_diffractor(),
	                       dd_slice_of(run_buf, sizeof run_buf), &run_len) != DD_OK)
	{
		run_len = 0;
	}

	char ver_buf[64];
	const dd_string ver = df_format_version(true, dd_slice_of(ver_buf, sizeof ver_buf));

	const dd_string os_name = sys_os_name();
	char user_buf[256];
	dd_string user_name = df_string_empty();
	(void)sys_user_name(dd_slice_of(user_buf, sizeof user_buf), &user_name);
	const uint32_t id_crc = df_crc32c(dd_string_bytes(user_name));

	char full_buf[1024];
	const int n = snprintf(full_buf, sizeof full_buf, "%.*s\nVersion: %.*s\nWindows: %.*s %zu-bit %s\nId: %08" PRIx32,
	                       (int)run_len, run_buf, (int)ver.len, (const char*)ver.p, (int)os_name.len,
	                       (const char*)os_name.p, sizeof(void*) * 8u, config, id_crc);
	if (n <= 0)
	{
		return df_text_copy(out, df_string_empty());
	}
	const size_t len = (size_t)n < sizeof full_buf ? (size_t)n : sizeof full_buf - 1u;
	return df_text_copy(out, (dd_string){(const uint8_t*)full_buf, len});
}

void df_keep_crash_report_text(void)
{
	if (df_store_build())
	{
		return;
	}
	char buf[1024];
	const dd_string text = df_crash_report_text(dd_slice_of(buf, sizeof buf));
	sys_crash_set_text(text);
}

dd_status df_read_crash_reports(dd_string folder, web_crash_reports* reports)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16384);
	const dd_status status = web_crash_read_pending(folder, df_cs("diffractor"), &scratch, df_alloc(), reports, NULL);
	dd_arena_free(&scratch);
	return status;
}

static bool is_path_like_str(dd_string s)
{
	if (s.len == 0)
	{
		return false;
	}
	if (s.len >= 2u && s.p[1] == ':')
	{
		return true;
	}
	for (size_t i = 0; i < s.len; i++)
	{
		if (s.p[i] == '/' || s.p[i] == '\\')
		{
			return true;
		}
	}
	return false;
}

size_t df_record_reported_crash_files(df_crash_files_db* files, const web_crash_reports* reports,
                                      df_crash_files_scratch* scratch)
{
	LD_CHECK(files != NULL);
	LD_CHECK(reports != NULL);

	if (df_store_build() || reports->len == 0)
	{
		return 0;
	}

	char cur_tag_buf[32];
	const dd_string cur_tag = df_crash_files_release_tag(df_app_version_text(),
	                                                     dd_slice_of(cur_tag_buf, sizeof cur_tag_buf));

	size_t recorded = 0;
	df_array open;
	df_array_init(&open, sizeof(df_crash_reported_open_file));

	for (size_t r = 0; r < reports->len; r++)
	{
		const sys_crash_report* report = reports->p[r];
		if (report == NULL)
		{
			continue;
		}
		const dd_string text = dd_block_string(&report->block, report->text);
		const web_crash_run run = web_crash_read_run(text);
		if (run.release.len == 0)
		{
			continue;
		}

		char rep_tag_buf[32];
		const dd_string rep_tag = df_crash_files_release_tag(run.release, dd_slice_of(rep_tag_buf, sizeof rep_tag_buf));
		if (!dd_string_eq(rep_tag, cur_tag))
		{
			continue;
		}

		df_array_clear(&open);
		size_t work_count = 0;
		const sys_crash_work_rec* work = sys_crash_report_work(&report->block, &work_count);
		for (size_t w = 0; w < work_count; w++)
		{
			const dd_string wtext = dd_block_string(&report->block, work[w].text);
			size_t tab = SIZE_MAX;
			for (size_t i = 0; i < wtext.len; i++)
			{
				if (wtext.p[i] == '\t')
				{
					tab = i;
					break;
				}
			}
			if (tab != SIZE_MAX)
			{
				const dd_string path = {wtext.p + tab + 1u, wtext.len - tab - 1u};
				if (is_path_like_str(path))
				{
					df_crash_reported_open_file* dst = (df_crash_reported_open_file*)df_array_push(&open);
					if (dst != NULL)
					{
						dst->path = path;
						dst->thread_id = work[w].thread;
					}
				}
			}
		}

		recorded += df_crash_files_record_reported(files, &open, report->thread, scratch);
	}

	df_array_free(&open);
	return recorded;
}

void df_collect_crash_reports(df_crash_files_db* files, web_crash_reports* reports, const web_crash_policy* policy,
                              df_crash_files_scratch* scratch)
{
	LD_CHECK(files != NULL);
	LD_CHECK(reports != NULL);
	LD_CHECK(policy != NULL);

	if (df_store_build() || reports->len == 0)
	{
		return;
	}

	const size_t recorded = df_record_reported_crash_files(files, reports, scratch);
	char msg[256];
	const int n = snprintf(msg, sizeof msg,
	                       "%zu crash report(s) were left by earlier runs, and %zu file(s) they had open are skipped",
	                       reports->len, recorded);
	if (n > 0)
	{
		const size_t len = (size_t)n < sizeof msg ? (size_t)n : sizeof msg - 1u;
		df_log(df_cs("df_collect_crash_reports"), (dd_string){(const uint8_t*)msg, len});
	}

	sys_mutex_lock_exclusive(&g_collected_mutex);
	web_crash_reports_free(&g_collected_reports);
	g_collected_reports = *reports;
	memset(reports, 0, sizeof *reports);
	g_collected_policy = *policy;
	sys_mutex_unlock_exclusive(&g_collected_mutex);
}

size_t df_send_collected_crash_reports(void)
{
	if (df_store_build())
	{
		return 0;
	}

	web_crash_reports reports;
	web_crash_policy policy;

	sys_mutex_lock_exclusive(&g_collected_mutex);
	reports = g_collected_reports;
	memset(&g_collected_reports, 0, sizeof g_collected_reports);
	policy = g_collected_policy;
	sys_mutex_unlock_exclusive(&g_collected_mutex);

	if (reports.len == 0)
	{
		return 0;
	}

	const web_crash_destination dest = df_crash_report_destination();
	if (dest.transport.post == NULL)
	{
		policy.online = web_is_online();
	}
	size_t sent = 0;
	const dd_status status = web_crash_send(&reports, &policy, &dest, &sent, NULL);
	if (status != DD_OK)
	{
		crash_log(NULL, dd_status_name(status));
	}
	web_crash_reports_free(&reports);
	return sent;
}
