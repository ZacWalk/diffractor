// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SID tunes as audio the player plays like any other file: lib64's render read as PCM through the WAV
// stream, and described as the index describes the file.

#include "av_sid.h"
#include "av_format.h"
#include "files.h"

#include "lib64/roms.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/sync.h"

#include <string.h>

struct df_av_sid_render
{
	df_shared shared;
	c64_sid_render* render;
	sys_mutex render_mutex;
	sys_mutex data_mutex;
	sys_mutex desc_mutex;
	bool has_description;
	df_av_media_info description;
};

static void sid_lock_cb(void* ctx, bool exclusive)
{
	sys_mutex* m = (sys_mutex*)ctx;
	if (exclusive)
	{
		sys_mutex_lock_exclusive(m);
	}
	else
	{
		sys_mutex_lock_shared(m);
	}
}

static void sid_unlock_cb(void* ctx, bool exclusive)
{
	sys_mutex* m = (sys_mutex*)ctx;
	if (exclusive)
	{
		sys_mutex_unlock_exclusive(m);
	}
	else
	{
		sys_mutex_unlock_shared(m);
	}
}

static void sid_render_shared_release(df_shared* s)
{
	df_av_sid_render* self = (df_av_sid_render*)(void*)s;
	if (self->render != NULL)
	{
		c64_sid_render_destroy(self->render, self->shared.alloc);
		self->render = NULL;
	}
	if (self->has_description)
	{
		df_av_media_info_free(&self->description);
		self->has_description = false;
	}
}

df_av_sid_render* df_own_sid_render(dd_string path, int32_t song, double seconds)
{
	if (path.p == NULL || path.len == 0)
	{
		return NULL;
	}

	df_av_sid_render* self = (df_av_sid_render*)(void*)df_shared_alloc(sizeof(*self), DF_SHARED_SID_RENDER,
	                                                                   sid_render_shared_release);
	if (self == NULL)
	{
		return NULL;
	}

	c64_sid_render_config cfg;
	memset(&cfg, 0, sizeof(cfg));
	cfg.roms = c64_roms_builtin();
	cfg.path = path;
	cfg.song = song > 0 ? (uint32_t)song : 0u;
	cfg.seconds = seconds;
	cfg.alloc = self->shared.alloc;
	cfg.rendering.lock = sid_lock_cb;
	cfg.rendering.unlock = sid_unlock_cb;
	cfg.rendering.ctx = &self->render_mutex;
	cfg.data.lock = sid_lock_cb;
	cfg.data.unlock = sid_unlock_cb;
	cfg.data.ctx = &self->data_mutex;

	const dd_status st = c64_sid_render_create(&cfg, self->shared.alloc, &self->render);
	if (st != DD_OK || self->render == NULL)
	{
		df_shared_release(&self->shared);
		return NULL;
	}

	return self;
}

const df_av_sid_render* df_av_sid_render_retain(const df_av_sid_render* render)
{
	if (render == NULL)
	{
		return NULL;
	}
	return (const df_av_sid_render*)(const void*)df_shared_retain(&render->shared);
}

void df_av_sid_render_release(const df_av_sid_render* render)
{
	if (render != NULL)
	{
		df_shared_release(&render->shared);
	}
}

bool df_av_sid_render_is_shared(const df_av_sid_render* render)
{
	return sys_atomic_load_u32(&render->shared.refs) > 1u;
}

c64_sid_render* df_av_sid_render_handle(df_av_sid_render* render)
{
	return render != NULL ? render->render : NULL;
}

typedef struct sid_cancel_ctx
{
	const df_cancel* cancel;
	uint32_t generation;
} sid_cancel_ctx;

static bool sid_progress_cb(void* ctx, uint64_t done, uint64_t total)
{
	(void)done;
	(void)total;
	const sid_cancel_ctx* c = (const sid_cancel_ctx*)ctx;
	if (c->cancel == NULL)
	{
		return true;
	}
	return !df_cancelled(c->cancel, c->generation);
}

bool df_finish_sid_length(df_av_sid_render* render, const df_cancel* cancel, uint32_t generation)
{
	if (render == NULL || render->render == NULL)
	{
		return false;
	}

	const dd_string path = c64_sid_render_path(render->render);
	const uint32_t song = c64_sid_render_requested_song(render->render);

	sys_file file;
	memset(&file, 0, sizeof(file));
	sys_open_mode mode;
	memset(&mode, 0, sizeof(mode));
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;

	if (sys_file_open(path, mode, &file, NULL) != DD_OK)
	{
		return false;
	}

	const dd_file_reader reader = sys_file_reader(&file);
	const c64_roms roms = c64_roms_builtin();

	sid_cancel_ctx cctx;
	cctx.cancel = cancel;
	cctx.generation = generation;
	dd_progress progress;
	progress.report = sid_progress_cb;
	progress.ctx = &cctx;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 256u * 1024u);
	c64_sid_length length;
	memset(&length, 0, sizeof(length));

	const dd_status st = c64_sid_find_length(NULL, &reader, song, &roms, &progress, &scratch, &length);
	dd_arena_free(&scratch);
	sys_file_close(&file);

	if (st != DD_OK)
	{
		return false;
	}

	c64_sid_render_set_length(render->render, length);
	return length.how != C64_SID_END_UNKNOWN;
}

static bool sid_pcm_load(void* ctx)
{
	df_av_sid_render* self = (df_av_sid_render*)ctx;
	const dd_string path = c64_sid_render_path(self->render);

	sys_file file;
	memset(&file, 0, sizeof(file));
	sys_open_mode mode;
	memset(&mode, 0, sizeof(mode));
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;

	if (sys_file_open(path, mode, &file, NULL) != DD_OK)
	{
		return false;
	}

	const dd_file_reader reader = sys_file_reader(&file);
	const dd_status load_st = c64_sid_render_load(self->render, &reader);
	if (load_st != DD_OK)
	{
		sys_file_close(&file);
		return false;
	}

	uint8_t* head = (uint8_t*)self->shared.alloc->alloc(self->shared.alloc->ctx, C64_SID_FILE_MAX);
	if (head != NULL)
	{
		size_t got = 0;
		const dd_status read_st = sys_file_read_at(&file, 0, dd_slice_of(head, C64_SID_FILE_MAX), &got, NULL);
		if (read_st == DD_OK && got > 0)
		{
			df_file_scan_result sr = df_files_scan_sid(dd_view_of(head, got));
			df_av_media_info desc;
			df_av_media_info_init(&desc);
			df_file_scan_result_to_info(&sr, &desc);
			df_file_scan_result_free(&sr);
			sys_mutex_lock_exclusive(&self->desc_mutex);
			if (self->has_description)
			{
				df_av_media_info_free(&self->description);
			}
			self->description = desc;
			self->has_description = true;
			sys_mutex_unlock_exclusive(&self->desc_mutex);
		}
		self->shared.alloc->free(self->shared.alloc->ctx, head, C64_SID_FILE_MAX);
	}

	sys_file_close(&file);
	return true;
}

static df_rendered_audio_format sid_pcm_format(const void* ctx)
{
	(void)ctx;
	df_rendered_audio_format fmt;
	fmt.sample_rate = C64_SID_SAMPLE_RATE;
	fmt.channels = 1;
	return fmt;
}

static uint64_t sid_pcm_sample_count(void* ctx)
{
	const df_av_sid_render* self = ctx;
	return c64_sid_render_sample_count(self->render);
}

static size_t sid_pcm_read(void* ctx, uint64_t first, dd_slice_u8 out)
{
	df_av_sid_render* self = (df_av_sid_render*)ctx;
	size_t got = 0;
	const size_t count = out.len / sizeof(int16_t);
	const dd_status st = c64_sid_render_read(self->render, first, dd_slice_i16_make((int16_t*)(void*)out.p, count),
	                                         &got);
	if (st != DD_OK)
	{
		df_log(df_cs("df_sid_pcm_read"), dd_status_name(st));
	}
	return got;
}

static dd_string sid_pcm_path(const void* ctx)
{
	const df_av_sid_render* self = (const df_av_sid_render*)ctx;
	return c64_sid_render_path(self->render);
}

static void sid_pcm_describe(void* ctx, df_av_media_info* info)
{
	df_av_sid_render* self = ctx;

	df_av_media_info desc = {0};
	bool have = false;
	sys_mutex_lock_shared(&self->desc_mutex);
	if (self->has_description)
	{
		desc = self->description;
		have = true;
	}
	sys_mutex_unlock_shared(&self->desc_mutex);

	if (!have)
	{
		return;
	}

	const c64_sid_details details = c64_sid_render_details(self->render);
	const dd_string chip = c64_sid_chip_name(details.chip_8580);
	info->audio_codec = df_intern(chip);
	info->bitrate = 0;

	for (size_t i = 0; i < info->metadata.count; ++i)
	{
		df_metadata_block_free((df_metadata_block*)df_array_at(&info->metadata, i));
	}
	df_array_clear(&info->metadata);
	for (size_t i = 0; i < desc.metadata.count; ++i)
	{
		const df_metadata_block* src = (const df_metadata_block*)df_array_at(&desc.metadata, i);
		df_metadata_block* dst = (df_metadata_block*)df_array_push(&info->metadata);
		if (dst != NULL)
		{
			df_metadata_block_init(dst, src->standard);
			for (size_t j = 0; j < src->values.items.count; ++j)
			{
				const df_metadata_kv* kv = (const df_metadata_kv*)df_array_at(&src->values.items, j);
				(void)df_metadata_kv_list_add(&dst->values, kv);
			}
			dst->parsed = src->parsed;
		}
	}

	for (size_t i = 0; i < info->streams.count; ++i)
	{
		df_av_stream_info* st = (df_av_stream_info*)df_array_at(&info->streams, i);
		if (st->type == DF_AV_STREAM_AUDIO)
		{
			st->codec = info->audio_codec;
		}
	}
}

static void sid_pcm_release(void* ctx)
{
	df_av_sid_render_release((const df_av_sid_render*)ctx);
}

df_rendered_audio_stream* df_open_sid_audio_stream(df_av_sid_render* render)
{
	if (render == NULL)
	{
		return NULL;
	}

	df_pcm_render_ops ops;
	memset(&ops, 0, sizeof(ops));
	ops.load = sid_pcm_load;
	ops.format = sid_pcm_format;
	ops.sample_count = sid_pcm_sample_count;
	ops.read = sid_pcm_read;
	ops.path = sid_pcm_path;
	ops.describe = sid_pcm_describe;
	ops.release = sid_pcm_release;

	(void)df_av_sid_render_retain(render);
	df_rendered_audio_stream* stream = df_rendered_audio_stream_create(&ops, render, DF_PCM_SAMPLE_I16);
	if (stream == NULL)
	{
		df_av_sid_render_release(render);
	}
	return stream;
}
