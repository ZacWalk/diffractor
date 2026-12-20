// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows movie writing through the Media Foundation sink writer -- H.264 video and AAC
// audio in MP4, using whatever hardware encoder the machine has, which is the system's to supply: no
// video encoder ships with this layer.

#include "av_movie_writer.h"

#if defined(_WIN32)

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN

#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/encoding.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <objbase.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

/* Media Foundation counts in 100-nanosecond units everywhere. */
static const int64_t DF_MF_HNS_PER_SECOND = 10000000;

static HRESULT mf_set_attribute_u32_pair(IMFAttributes* attrs, REFGUID key, UINT32 high, UINT32 low)
{
	return IMFAttributes_SetUINT64(attrs, key, ((UINT64)high << 32) | (UINT64)low);
}

static int64_t to_hns(double seconds)
{
	return (int64_t)llround(seconds * (double)DF_MF_HNS_PER_SECOND);
}

static void format_hresult(const char* what, HRESULT hr, char* out, size_t out_cap)
{
	LPWSTR text = NULL;
	const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
	                                        FORMAT_MESSAGE_IGNORE_INSERTS,
	                                    NULL, (DWORD)hr, 0, (LPWSTR)(void*)&text, 0, NULL);

	dd_string trimmed = df_string_empty();
	uint8_t arena_buf[2048];
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_of(arena_buf, sizeof arena_buf));

	if (length > 0 && text != NULL)
	{
		dd_string utf8 = df_string_empty();
		if (sys_utf16_to_utf8(dd_view_u16_make((const uint16_t*)text, (size_t)length), &arena, &utf8) == DD_OK)
		{
			trimmed = txt_str_trim(utf8);
		}
	}
	if (text != NULL)
	{
		LocalFree(text);
	}

	if (trimmed.len == 0)
	{
		(void)snprintf(out, out_cap, "%s failed (0x%08x)", what, (uint32_t)hr);
	}
	else
	{
		(void)snprintf(out, out_cap, "%s failed (0x%08x): %.*s", what, (uint32_t)hr, (int)trimmed.len,
		               (const char*)trimmed.p);
	}
}

/* MFStartup and MFShutdown are refcounted by hand because a render and a capability probe can
   overlap, and the second MFShutdown would pull the platform out from under the first. */
static sys_mutex mf_session_mutex;
static int32_t mf_session_count = 0;

static bool mf_session_acquire(void)
{
	sys_mutex_lock_exclusive(&mf_session_mutex);

	if (mf_session_count == 0)
	{
		const HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
		if (FAILED(hr))
		{
			char msg[DF_MESSAGE_CAP];
			format_hresult("MFStartup", hr, msg, sizeof msg);
			df_log(df_cs("mf_session_acquire"), df_cs(msg));
			sys_mutex_unlock_exclusive(&mf_session_mutex);
			return false;
		}
	}

	++mf_session_count;
	sys_mutex_unlock_exclusive(&mf_session_mutex);
	return true;
}

static void mf_session_release(void)
{
	sys_mutex_lock_exclusive(&mf_session_mutex);

	if (mf_session_count > 0 && --mf_session_count == 0)
	{
		MFShutdown();
	}

	sys_mutex_unlock_exclusive(&mf_session_mutex);
}

typedef struct df_win_movie_writer
{
	df_movie_writer base;
	const dd_allocator* alloc;
	df_movie_writer_request request;
	char path_buf[DF_PATH_CAP];
	dd_string path;
	IMFSinkWriter* writer;
	DWORD video_stream;
	DWORD audio_stream;
	char error_buf[DF_MESSAGE_CAP];
	size_t error_len;
	bool session;
	bool created_file;
	bool writing;
} df_win_movie_writer;

static void win_record_error(df_win_movie_writer* w, const char* msg)
{
	const size_t len = strlen(msg);
	const size_t copy_len = len < sizeof w->error_buf - 1u ? len : sizeof w->error_buf - 1u;
	memcpy(w->error_buf, msg, copy_len);
	w->error_buf[copy_len] = '\0';
	w->error_len = copy_len;
}

/* One place records the failure, so a render that stops has a reason to report rather than
   just an absent file. */
static bool win_check(df_win_movie_writer* w, HRESULT hr, const char* what)
{
	if (SUCCEEDED(hr))
	{
		return true;
	}

	char msg[DF_MESSAGE_CAP];
	format_hresult(what, hr, msg, sizeof msg);
	win_record_error(w, msg);
	df_log(df_cs("df_win_movie_writer"), df_cs(msg));
	return false;
}

static void win_release_session(df_win_movie_writer* w)
{
	if (!w->session)
	{
		return;
	}
	w->session = false;
	mf_session_release();
}

static bool win_open_video(df_win_movie_writer* w)
{
	IMFMediaType* out = NULL;
	if (!win_check(w, MFCreateMediaType(&out), "MFCreateMediaType"))
	{
		return false;
	}

	IMFMediaType_SetGUID(out, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
	IMFMediaType_SetGUID(out, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
	IMFMediaType_SetUINT32(out, &MF_MT_AVG_BITRATE, (UINT32)df_max_i32(1, w->request.video_bitrate));
	IMFMediaType_SetUINT32(out, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
	mf_set_attribute_u32_pair((IMFAttributes*)out, &MF_MT_FRAME_SIZE, (UINT32)w->request.extent.width,
	                          (UINT32)w->request.extent.height);
	mf_set_attribute_u32_pair((IMFAttributes*)out, &MF_MT_FRAME_RATE, (UINT32)w->request.frame_rate, 1u);
	mf_set_attribute_u32_pair((IMFAttributes*)out, &MF_MT_PIXEL_ASPECT_RATIO, 1u, 1u);

	const HRESULT add_hr = IMFSinkWriter_AddStream(w->writer, out, &w->video_stream);
	IMFMediaType_Release(out);
	if (!win_check(w, add_hr, "AddStream(video)"))
	{
		return false;
	}

	IMFMediaType* in = NULL;
	if (!win_check(w, MFCreateMediaType(&in), "MFCreateMediaType"))
	{
		return false;
	}

	IMFMediaType_SetGUID(in, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
	IMFMediaType_SetGUID(in, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
	IMFMediaType_SetUINT32(in, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
	/* A positive stride declares top-down. RGB32 defaults to bottom-up in Media Foundation,
	   and without this every frame of the movie is upside down. */
	IMFMediaType_SetUINT32(in, &MF_MT_DEFAULT_STRIDE, (UINT32)(w->request.extent.width * 4));
	mf_set_attribute_u32_pair((IMFAttributes*)in, &MF_MT_FRAME_SIZE, (UINT32)w->request.extent.width,
	                          (UINT32)w->request.extent.height);
	mf_set_attribute_u32_pair((IMFAttributes*)in, &MF_MT_FRAME_RATE, (UINT32)w->request.frame_rate, 1u);
	mf_set_attribute_u32_pair((IMFAttributes*)in, &MF_MT_PIXEL_ASPECT_RATIO, 1u, 1u);

	const HRESULT set_hr = IMFSinkWriter_SetInputMediaType(w->writer, w->video_stream, in, NULL);
	IMFMediaType_Release(in);
	return win_check(w, set_hr, "SetInputMediaType(video)");
}

static bool win_open_audio(df_win_movie_writer* w)
{
	const UINT32 channels = (UINT32)df_max_i32(1, w->request.channels);
	const UINT32 rate = (UINT32)df_max_i32(8000, w->request.sample_rate);

	IMFMediaType* out = NULL;
	if (!win_check(w, MFCreateMediaType(&out), "MFCreateMediaType"))
	{
		return false;
	}

	IMFMediaType_SetGUID(out, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
	IMFMediaType_SetGUID(out, &MF_MT_SUBTYPE, &MFAudioFormat_AAC);
	IMFMediaType_SetUINT32(out, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16u);
	IMFMediaType_SetUINT32(out, &MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
	IMFMediaType_SetUINT32(out, &MF_MT_AUDIO_NUM_CHANNELS, channels);
	IMFMediaType_SetUINT32(out, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
	                       (UINT32)(df_max_i32(1, w->request.audio_bitrate) / 8));

	const HRESULT add_hr = IMFSinkWriter_AddStream(w->writer, out, &w->audio_stream);
	IMFMediaType_Release(out);
	if (!win_check(w, add_hr, "AddStream(audio)"))
	{
		return false;
	}

	IMFMediaType* in = NULL;
	if (!win_check(w, MFCreateMediaType(&in), "MFCreateMediaType"))
	{
		return false;
	}

	IMFMediaType_SetGUID(in, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
	IMFMediaType_SetGUID(in, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
	IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16u);
	IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
	IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_NUM_CHANNELS, channels);
	IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BLOCK_ALIGNMENT, channels * 2u);
	IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * channels * 2u);
	IMFMediaType_SetUINT32(in, &MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);

	const HRESULT set_hr = IMFSinkWriter_SetInputMediaType(w->writer, w->audio_stream, in, NULL);
	IMFMediaType_Release(in);
	return win_check(w, set_hr, "SetInputMediaType(audio)");
}

static bool win_begin(df_win_movie_writer* w)
{
	if (!win_check(w, IMFSinkWriter_BeginWriting(w->writer), "IMFSinkWriter::BeginWriting"))
	{
		return false;
	}
	w->writing = true;
	return true;
}

static bool win_open(df_win_movie_writer* w)
{
	if (w->request.extent.width <= 0 || w->request.extent.height <= 0 || w->request.frame_rate <= 0)
	{
		win_record_error(w, "invalid movie geometry");
		return false;
	}

	if (!mf_session_acquire())
	{
		win_record_error(w, "Media Foundation is unavailable");
		return false;
	}

	w->session = true;

	IMFAttributes* attributes = NULL;
	if (!win_check(w, MFCreateAttributes(&attributes, 1), "MFCreateAttributes"))
	{
		return false;
	}

	/* Without this the sink writer uses the software encoder even where a GPU one exists,
	   which is the difference between minutes and tens of minutes on a long movie. */
	IMFAttributes_SetUINT32(attributes, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
	/* Throttling is left on: WriteSample then waits while the encoder catches up. Turned off, a
	   render whose frames are composed faster than they are encoded queues every uncompressed
	   frame -- 33 MB each at 4K -- for as long as it runs. Measured, waiting costs nothing: the
	   compositor is the slower side whenever the encoder keeps up. */

	dd_arena arena;
	dd_arena_init_growable(&arena, w->alloc, 4096);
	size_t capacity = 0;
	uint16_t* path = dd_add_size(txt_utf8_to_utf16_size(w->path), 1, &capacity)
	                     ? dd_arena_array(&arena, capacity, sizeof *path, _Alignof(uint16_t))
	                     : NULL;
	size_t length = 0;
	if (path == NULL || txt_utf8_to_utf16(w->path, dd_slice_u16_make(path, capacity - 1), &length) != DD_OK)
	{
		dd_arena_free(&arena);
		IMFAttributes_Release(attributes);
		win_record_error(w, "invalid movie path");
		return false;
	}
	path[length] = 0;

	const HRESULT create_hr = MFCreateSinkWriterFromURL((LPCWSTR)path, NULL, attributes, &w->writer);
	dd_arena_free(&arena);
	IMFAttributes_Release(attributes);

	if (!win_check(w, create_hr, "MFCreateSinkWriterFromURL"))
	{
		return false;
	}

	w->created_file = true;

	return win_open_video(w) && (!w->request.with_audio || win_open_audio(w)) && win_begin(w);
}

static bool win_write_sample(df_win_movie_writer* w, DWORD stream, IMFMediaBuffer* buffer, int64_t time,
                             int64_t duration)
{
	IMFSample* sample = NULL;
	if (!win_check(w, MFCreateSample(&sample), "MFCreateSample"))
	{
		return false;
	}

	bool ok = win_check(w, IMFSample_AddBuffer(sample, buffer), "IMFSample::AddBuffer") &&
	          win_check(w, IMFSample_SetSampleTime(sample, time), "IMFSample::SetSampleTime") &&
	          win_check(w, IMFSample_SetSampleDuration(sample, duration), "IMFSample::SetSampleDuration") &&
	          win_check(w, IMFSinkWriter_WriteSample(w->writer, stream, sample), "IMFSinkWriter::WriteSample");

	IMFSample_Release(sample);
	return ok;
}

static bool win_movie_writer_write_frame(df_movie_writer* base, const df_image* image, double time)
{
	df_win_movie_writer* w = (df_win_movie_writer*)(void*)base;
	if (w == NULL || !w->writing || image == NULL || image->pixels.pixels == NULL)
	{
		return false;
	}

	const int32_t width = image->pixels.width;
	const int32_t height = image->pixels.height;
	if (width != w->request.extent.width || height != w->request.extent.height)
	{
		win_record_error(w, "frame does not match the movie geometry");
		return false;
	}

	const DWORD row_bytes = (DWORD)width * 4u;
	const DWORD total = row_bytes * (DWORD)height;

	IMFMediaBuffer* buffer = NULL;
	if (!win_check(w, MFCreateMemoryBuffer(total, &buffer), "MFCreateMemoryBuffer"))
	{
		return false;
	}

	BYTE* dest = NULL;
	if (!win_check(w, IMFMediaBuffer_Lock(buffer, &dest, NULL, NULL), "IMFMediaBuffer::Lock"))
	{
		IMFMediaBuffer_Release(buffer);
		return false;
	}

	/* Copied row by row because the surface stride is its own; the buffer is packed. */
	for (int32_t y = 0; y < height; ++y)
	{
		memcpy(dest + (size_t)y * (size_t)row_bytes, image->pixels.pixels + (size_t)y * (size_t)image->pixels.stride,
		       row_bytes);
	}

	IMFMediaBuffer_Unlock(buffer);

	if (!win_check(w, IMFMediaBuffer_SetCurrentLength(buffer, total), "IMFMediaBuffer::SetCurrentLength"))
	{
		IMFMediaBuffer_Release(buffer);
		return false;
	}

	const int64_t duration = DF_MF_HNS_PER_SECOND / (int64_t)w->request.frame_rate;
	const bool ok = win_write_sample(w, w->video_stream, buffer, to_hns(time), duration);
	IMFMediaBuffer_Release(buffer);
	return ok;
}

static bool win_movie_writer_write_audio(df_movie_writer* base, dd_view_i16 samples, double time)
{
	df_win_movie_writer* w = (df_win_movie_writer*)(void*)base;
	if (w == NULL || !w->writing || !w->request.with_audio || samples.p == NULL || samples.len == 0)
	{
		return false;
	}

	const DWORD total = (DWORD)(samples.len * sizeof(int16_t));

	IMFMediaBuffer* buffer = NULL;
	if (!win_check(w, MFCreateMemoryBuffer(total, &buffer), "MFCreateMemoryBuffer"))
	{
		return false;
	}

	BYTE* dest = NULL;
	if (!win_check(w, IMFMediaBuffer_Lock(buffer, &dest, NULL, NULL), "IMFMediaBuffer::Lock"))
	{
		IMFMediaBuffer_Release(buffer);
		return false;
	}

	memcpy(dest, samples.p, total);
	IMFMediaBuffer_Unlock(buffer);

	if (!win_check(w, IMFMediaBuffer_SetCurrentLength(buffer, total), "IMFMediaBuffer::SetCurrentLength"))
	{
		IMFMediaBuffer_Release(buffer);
		return false;
	}

	const size_t channels = (size_t)df_max_i32(1, w->request.channels);
	const size_t frames = samples.len / channels;
	const int64_t duration = (int64_t)frames * DF_MF_HNS_PER_SECOND / (int64_t)df_max_i32(1, w->request.sample_rate);

	const bool ok = win_write_sample(w, w->audio_stream, buffer, to_hns(time), duration);
	IMFMediaBuffer_Release(buffer);
	return ok;
}

static bool win_movie_writer_close(df_movie_writer* base)
{
	df_win_movie_writer* w = (df_win_movie_writer*)(void*)base;
	if (w == NULL || w->writer == NULL || !w->writing)
	{
		return false;
	}

	w->writing = false;
	const bool ok = win_check(w, IMFSinkWriter_Finalize(w->writer), "IMFSinkWriter::Finalize");

	IMFSinkWriter_Release(w->writer);
	w->writer = NULL;

	if (ok)
	{
		w->created_file = false; /* The file is the caller's now. */
	}
	win_release_session(w);
	return ok;
}

static void win_movie_writer_abandon(df_movie_writer* base)
{
	df_win_movie_writer* w = (df_win_movie_writer*)(void*)base;
	if (w == NULL)
	{
		return;
	}

	w->writing = false;
	if (w->writer != NULL)
	{
		IMFSinkWriter_Release(w->writer);
		w->writer = NULL;
	}

	if (w->created_file)
	{
		w->created_file = false;
		(void)sys_path_delete(w->path, NULL);
	}

	win_release_session(w);
}

static void win_movie_writer_destroy(df_movie_writer* base)
{
	if (base == NULL)
	{
		return;
	}
	df_win_movie_writer* w = (df_win_movie_writer*)(void*)base;
	win_movie_writer_abandon(base);
	const dd_allocator* alloc = w->alloc;
	alloc->free(alloc->ctx, w, sizeof(*w));
}

static dd_string win_movie_writer_last_error(df_movie_writer* base, dd_slice_u8 out)
{
	const df_win_movie_writer* w = (const df_win_movie_writer*)(const void*)base;
	if (w == NULL || out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)w->error_buf, w->error_len));
}

static const df_movie_writer_ops win_movie_writer_ops = {
	.destroy = win_movie_writer_destroy,
	.write_frame = win_movie_writer_write_frame,
	.write_audio = win_movie_writer_write_audio,
	.close = win_movie_writer_close,
	.abandon = win_movie_writer_abandon,
	.last_error = win_movie_writer_last_error,
};

df_movie_writer* df_create_movie_writer(const df_movie_writer_request* request)
{
	if (request == NULL)
	{
		return NULL;
	}

	const dd_allocator* alloc = df_alloc();
	df_win_movie_writer* w = (df_win_movie_writer*)alloc->alloc(alloc->ctx, sizeof(*w));
	if (w == NULL)
	{
		return NULL;
	}

	memset(w, 0, sizeof(*w));
	w->base.ops = &win_movie_writer_ops;
	w->alloc = alloc;
	w->request = *request;
	w->path = df_path_copy(dd_slice_of((uint8_t*)w->path_buf, sizeof w->path_buf), request->path);
	w->request.path = w->path;

	if (!win_open(w))
	{
		const dd_string name = sys_path_file_name(w->path);
		char msg[DF_MESSAGE_CAP];
		(void)snprintf(msg, sizeof msg, "cannot write %.*s: %s", (int)name.len,
		               name.p != NULL ? (const char*)name.p : "", w->error_buf);
		df_log(df_cs("df_create_movie_writer"), df_cs(msg));
		win_movie_writer_abandon(&w->base);
		alloc->free(alloc->ctx, w, sizeof(*w));
		return NULL;
	}

	return &w->base;
}

static bool has_mf_encoder(GUID category, GUID major, GUID subtype)
{
	IMFActivate** activates = NULL;
	UINT32 count = 0;
	MFT_REGISTER_TYPE_INFO output;
	output.guidMajorType = major;
	output.guidSubtype = subtype;

	const HRESULT hr = MFTEnumEx(category,
	                             MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT |
	                                 MFT_ENUM_FLAG_SORTANDFILTER,
	                             NULL, &output, &activates, &count);
	const bool found = SUCCEEDED(hr) && count > 0;

	for (UINT32 i = 0; i < count; ++i)
	{
		IMFActivate_Release(activates[i]);
	}
	CoTaskMemFree(activates);
	return found;
}

bool df_can_write_movies(void)
{
	/* Probed rather than assumed: the H.264 and AAC encoders are Windows components that an N
	   edition or a stripped image can be missing, and the answer belongs to the machine, not the
	   build. Enumeration avoids opening a destination file on the UI thread. */
	static sys_mutex probe_mutex;
	static uint32_t probed = 0;
	static bool answer = false;

	if (sys_atomic_load_u32(&probed) != 0)
	{
		return answer;
	}

	sys_mutex_lock_exclusive(&probe_mutex);
	if (probed == 0)
	{
		bool ok = false;
		if (mf_session_acquire())
		{
			const bool has_h264 = has_mf_encoder(MFT_CATEGORY_VIDEO_ENCODER, MFMediaType_Video, MFVideoFormat_H264);
			const bool has_aac = has_mf_encoder(MFT_CATEGORY_AUDIO_ENCODER, MFMediaType_Audio, MFAudioFormat_AAC);
			mf_session_release();

			if (!has_h264 || !has_aac)
			{
				char msg[128];
				(void)snprintf(msg, sizeof msg, "required movie encoders unavailable (H.264: %d, AAC: %d)",
				               (int)has_h264, (int)has_aac);
				df_log(df_cs("df_can_write_movies"), df_cs(msg));
			}

			ok = has_h264 && has_aac;
		}
		answer = ok;
		sys_atomic_store_u32(&probed, 1u);
	}
	sys_mutex_unlock_exclusive(&probe_mutex);
	return answer;
}

#endif
