// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A shared in-memory WAV stream for native SID and tracker renderers, including unaligned reads.

#include "av_pcm.h"

#include "libdesktop/sys/sync.h"

#include <string.h>

struct df_rendered_audio_stream
{
	const dd_allocator* alloc;
	df_pcm_render_ops ops;
	void* ctx;
	df_pcm_sample_type sample_type;
	uint32_t sample_bytes;
	bool loaded;
	bool ok;
	uint64_t samples;
	df_rendered_audio_format format;
	uint8_t header[DF_RENDERED_AUDIO_WAV_HEADER_BYTES];
	df_array scratch;
};

static sys_mutex g_streams_mutex;
static df_array g_streams;
static bool g_streams_init = false;

static void put_le16(uint8_t* p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t* p, uint32_t v)
{
	put_le16(p, v);
	put_le16(p + 2, v >> 16);
}

static void register_stream(df_rendered_audio_stream* stream)
{
	sys_mutex_lock_exclusive(&g_streams_mutex);
	if (!g_streams_init)
	{
		df_array_init(&g_streams, sizeof(df_rendered_audio_stream*));
		g_streams.alloc = df_alloc_process();
		g_streams_init = true;
	}
	df_rendered_audio_stream** slot = (df_rendered_audio_stream**)df_array_push(&g_streams);
	if (slot != NULL)
	{
		*slot = stream;
	}
	sys_mutex_unlock_exclusive(&g_streams_mutex);
}

static void unregister_stream(const df_rendered_audio_stream* stream)
{
	sys_mutex_lock_exclusive(&g_streams_mutex);
	if (g_streams_init)
	{
		for (size_t i = 0; i < g_streams.count; ++i)
		{
			df_rendered_audio_stream** slot = (df_rendered_audio_stream**)df_array_at(&g_streams, i);
			if (*slot == stream)
			{
				df_array_remove(&g_streams, i);
				break;
			}
		}
	}
	sys_mutex_unlock_exclusive(&g_streams_mutex);
}

static void ensure_loaded(df_rendered_audio_stream* stream)
{
	if (stream->loaded)
	{
		return;
	}
	stream->loaded = true;

	if (stream->ops.load == NULL || !stream->ops.load(stream->ctx))
	{
		return;
	}

	stream->format = stream->ops.format(stream->ctx);
	stream->samples = stream->ops.sample_count(stream->ctx);

	const uint64_t sb = stream->sample_bytes;
	if (stream->format.sample_rate <= 0 || stream->format.channels < 1 || stream->format.channels > 2 ||
	    stream->samples == 0 || stream->samples > (UINT32_MAX - 36u) / (sb * (uint64_t)stream->format.channels) ||
	    (uint64_t)stream->format.sample_rate * (uint64_t)stream->format.channels * sb > UINT32_MAX)
	{
		df_log(df_cs("df_rendered_audio_stream"), df_cs("native music cannot be represented as a PCM WAV stream"));
		return;
	}

	const uint32_t bytes_per_frame = (uint32_t)stream->format.channels * stream->sample_bytes;
	const uint32_t data_bytes = (uint32_t)(stream->samples * bytes_per_frame);
	const uint16_t audio_format = stream->sample_type == DF_PCM_SAMPLE_F32 ? 3u : 1u;

	memcpy(stream->header, "RIFF", 4);
	put_le32(stream->header + 4, 36u + data_bytes);
	memcpy(stream->header + 8, "WAVEfmt ", 8);
	put_le32(stream->header + 16, 16u);
	put_le16(stream->header + 20, audio_format);
	put_le16(stream->header + 22, (uint32_t)stream->format.channels);
	put_le32(stream->header + 24, (uint32_t)stream->format.sample_rate);
	put_le32(stream->header + 28, (uint32_t)((uint64_t)stream->format.sample_rate * bytes_per_frame));
	put_le16(stream->header + 32, bytes_per_frame);
	put_le16(stream->header + 34, stream->sample_bytes * 8u);
	memcpy(stream->header + 36, "data", 4);
	put_le32(stream->header + 40, data_bytes);
	stream->ok = true;
}

df_rendered_audio_stream* df_rendered_audio_stream_create(const df_pcm_render_ops* ops, void* ctx,
                                                          df_pcm_sample_type sample_type)
{
	if (ops == NULL || ops->load == NULL || ops->format == NULL || ops->sample_count == NULL || ops->read == NULL)
	{
		return NULL;
	}

	const dd_allocator* alloc = df_alloc();
	df_rendered_audio_stream* stream = (df_rendered_audio_stream*)alloc->alloc(alloc->ctx, sizeof(*stream));
	if (stream == NULL)
	{
		return NULL;
	}

	memset(stream, 0, sizeof(*stream));
	stream->alloc = alloc;
	stream->ops = *ops;
	stream->ctx = ctx;
	stream->sample_type = sample_type;
	stream->sample_bytes = sample_type == DF_PCM_SAMPLE_F32 ? 4u : 2u;
	df_array_init(&stream->scratch, stream->sample_bytes);
	register_stream(stream);
	return stream;
}

void df_rendered_audio_stream_destroy(df_rendered_audio_stream* stream)
{
	if (stream == NULL)
	{
		return;
	}

	unregister_stream(stream);
	if (stream->ops.release != NULL)
	{
		stream->ops.release(stream->ctx);
	}
	df_array_free(&stream->scratch);
	const dd_allocator* alloc = stream->alloc;
	alloc->free(alloc->ctx, stream, sizeof(*stream));
}

uint64_t df_rendered_audio_stream_size(df_rendered_audio_stream* stream)
{
	if (stream == NULL)
	{
		return 0;
	}
	ensure_loaded(stream);
	if (!stream->ok)
	{
		return 0;
	}
	return DF_RENDERED_AUDIO_WAV_HEADER_BYTES +
	       stream->samples * (uint64_t)stream->format.channels * (uint64_t)stream->sample_bytes;
}

size_t df_rendered_audio_stream_read_at(df_rendered_audio_stream* stream, uint64_t offset, dd_slice_u8 out)
{
	if (stream == NULL || out.p == NULL || out.len == 0)
	{
		return 0;
	}

	const uint64_t total = df_rendered_audio_stream_size(stream);
	if (!stream->ok || offset >= total)
	{
		return 0;
	}

	uint64_t wanted = total - offset;
	if ((uint64_t)out.len < wanted)
	{
		wanted = (uint64_t)out.len;
	}
	if (wanted > DF_RENDERED_AUDIO_MAX_READ_BYTES)
	{
		wanted = DF_RENDERED_AUDIO_MAX_READ_BYTES;
	}

	size_t done = 0;
	if (offset < DF_RENDERED_AUDIO_WAV_HEADER_BYTES)
	{
		const uint64_t avail = DF_RENDERED_AUDIO_WAV_HEADER_BYTES - offset;
		const size_t copy_len = (size_t)(wanted < avail ? wanted : avail);
		memcpy(out.p, stream->header + offset, copy_len);
		done += copy_len;
	}

	if ((uint64_t)done < wanted)
	{
		const uint64_t frame_bytes = (uint64_t)stream->format.channels * (uint64_t)stream->sample_bytes;
		const uint64_t byte_off = offset + (uint64_t)done - DF_RENDERED_AUDIO_WAV_HEADER_BYTES;
		const uint64_t first = byte_off / frame_bytes;
		const uint64_t skip = byte_off % frame_bytes;
		const uint64_t rem = wanted - (uint64_t)done;
		const size_t count = (size_t)((skip + rem + frame_bytes - 1u) / frame_bytes);
		const size_t needed_samples = count * (size_t)stream->format.channels;

		if (df_array_reserve(&stream->scratch, needed_samples) != DD_OK)
		{
			return done;
		}
		stream->scratch.count = needed_samples;

		const size_t got = stream->ops.read(stream->ctx, first,
		                                    dd_slice_of(stream->scratch.p, needed_samples * stream->sample_bytes));
		const uint64_t avail_bytes = got * frame_bytes > skip ? got * frame_bytes - skip : 0u;
		const size_t bytes = (size_t)(rem < avail_bytes ? rem : avail_bytes);

		if (stream->sample_type == DF_PCM_SAMPLE_F32)
		{
			for (size_t i = 0; i < bytes; ++i)
			{
				const uint64_t at = skip + (uint64_t)i;
				uint32_t bits = 0;
				memcpy(&bits, stream->scratch.p + (size_t)(at / 4u) * 4u, 4u);
				out.p[done + i] = (uint8_t)((bits >> ((at % 4u) * 8u)) & 0xFFu);
			}
		}
		else
		{
			for (size_t i = 0; i < bytes; ++i)
			{
				const uint64_t at = skip + (uint64_t)i;
				uint16_t bits = 0;
				memcpy(&bits, stream->scratch.p + (size_t)(at / 2u) * 2u, 2u);
				out.p[done + i] = (uint8_t)(((uint32_t)bits >> ((at % 2u) * 8u)) & 0xFFu);
			}
		}

		done += bytes;
	}

	return done;
}

static uint64_t reader_size_cb(void* ctx)
{
	return df_rendered_audio_stream_size((df_rendered_audio_stream*)ctx);
}

static dd_status reader_read_at_cb(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	const size_t n = df_rendered_audio_stream_read_at((df_rendered_audio_stream*)ctx, offset, out);
	if (got != NULL)
	{
		*got = n;
	}
	return DD_OK;
}

dd_file_reader df_rendered_audio_stream_reader(df_rendered_audio_stream* stream)
{
	dd_file_reader r;
	r.size = reader_size_cb;
	r.read_at = reader_read_at_cb;
	r.ctx = stream;
	return r;
}

dd_string df_rendered_audio_stream_path(const df_rendered_audio_stream* stream)
{
	if (stream == NULL || stream->ops.path == NULL)
	{
		return df_string_empty();
	}
	return stream->ops.path(stream->ctx);
}

void df_rendered_audio_stream_describe(const df_rendered_audio_stream* stream, struct df_av_media_info* info)
{
	if (stream == NULL || info == NULL || stream->ops.describe == NULL)
	{
		return;
	}
	stream->ops.describe(stream->ctx, info);
}

bool df_is_rendered_audio_stream(const void* reader_ctx)
{
	if (reader_ctx == NULL)
	{
		return false;
	}

	bool found = false;
	sys_mutex_lock_shared(&g_streams_mutex);
	if (g_streams_init)
	{
		for (size_t i = 0; i < g_streams.count; ++i)
		{
			df_rendered_audio_stream* const* slot = (df_rendered_audio_stream* const*)df_array_at(&g_streams, i);
			if (*slot == reader_ctx)
			{
				found = true;
				break;
			}
		}
	}
	sys_mutex_unlock_shared(&g_streams_mutex);
	return found;
}

void df_describe_rendered_audio_stream(const void* reader_ctx, struct df_av_media_info* info)
{
	if (reader_ctx == NULL || info == NULL)
	{
		return;
	}

	const df_rendered_audio_stream* stream = NULL;
	sys_mutex_lock_shared(&g_streams_mutex);
	if (g_streams_init)
	{
		for (size_t i = 0; i < g_streams.count; ++i)
		{
			df_rendered_audio_stream* const* slot = (df_rendered_audio_stream* const*)df_array_at(&g_streams, i);
			if (*slot == reader_ctx)
			{
				stream = *slot;
				break;
			}
		}
	}
	sys_mutex_unlock_shared(&g_streams_mutex);

	if (stream != NULL)
	{
		df_rendered_audio_stream_describe(stream, info);
	}
}
