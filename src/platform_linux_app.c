// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's Linux glue: no hardware video decode for FFmpeg to use - the counterpart
// of platform_win_av.c - the movie writer, which is FFmpeg's own here, libaom's AV1 and FFmpeg's AAC in an MP4
// (av_movie_writer.c), since the system has no encoder to ask, the screen recorder - the counterpart of
// platform_win_record.c - which films the window's own pixels. The entry point and generated icon-font
// registration are shared in app.c, which calls libdesktop's UI runner on both platforms.

#include "app_record.h"
#include "av_format.h"
#include "av_movie_writer.h"
#include "libdesktop/platform/window.h"

/* ---- Media --------------------------------------------------------------------------------------------------- */

/* No hardware decode until there is a renderer to present its surfaces. VAAPI belongs here, and
   only once the GPU backend can import an NV12 surface - a decoder whose output cannot be shown
   is slower than software, not faster. */
df_av_hw_decode_target df_av_platform_hw_decode_target(void)
{
	df_av_hw_decode_target target;
	target.device_type = 0;
	target.pix_fmt = AV_PIX_FMT_NONE;
	return target;
}

/* Never asked while df_av_platform_hw_decode_target answers that there is no hardware path. */
bool df_av_platform_hw_decode_supported(struct AVBufferRef* device, enum AVCodecID codec, int32_t bit_depth,
                                        int32_t width, int32_t height)
{
	(void)device;
	(void)codec;
	(void)bit_depth;
	(void)width;
	(void)height;
	return false;
}

bool df_av_platform_hw_device_usable(struct AVBufferRef* device)
{
	(void)device;
	return false;
}

/* Never asked while df_av_platform_hw_decode_target answers that there is no hardware path. */
struct AVBufferRef* df_av_platform_create_hw_device(int32_t device_type)
{
	(void)device_type;
	return NULL;
}

/* No hardware picture is decoded here, so there is none to copy into memory. */
int32_t df_av_platform_download_queue(df_av_hw_download* download, const struct AVFrame* frame)
{
	(void)download;
	(void)frame;
	return -1;
}

bool df_av_platform_download_map(df_av_hw_download* download, int32_t slot, const struct AVFrame* frame,
                                 struct AVFrame* view)
{
	(void)download;
	(void)slot;
	(void)frame;
	(void)view;
	return false;
}

void df_av_platform_download_unmap(df_av_hw_download* download, int32_t slot, const struct AVFrame* frame)
{
	(void)download;
	(void)slot;
	(void)frame;
}

void df_av_platform_download_release(df_av_hw_download* download)
{
	(void)download;
}

/* ---- Movies. FFmpeg's own writer: the system offers no encoder to write one with. ---------------------------- */

bool df_can_write_movies(void)
{
	return df_av_can_write_movies();
}

df_movie_writer* df_create_movie_writer(const df_movie_writer_request* request)
{
	return df_av_create_movie_writer(request);
}

/* ---- Recording. There is no desktop to ask for what the window shows with whatever is over it, so the window
   is recorded as it draws itself: its own pixels, read on the UI thread as the software renderer left them. ---- */

static const df_image* capture_linux_window(void* ctx)
{
	const uint64_t window = (uint64_t)(uintptr_t)ctx;
	pf_window_info ws;
	memset(&ws, 0, sizeof ws);
	if (pf_window_get(window, &ws) != DD_OK || ws.size.width <= 0 || ws.size.height <= 0)
	{
		return NULL;
	}

	df_image* img = df_image_create(DD_PIXEL_BGRA8, ws.size.width, ws.size.height);
	if (img == NULL)
	{
		return NULL;
	}

	if (pf_window_screenshot(window, img->pixels) != DD_OK)
	{
		df_image_release(img);
		return NULL;
	}

	return img;
}

df_screen_recording* df_start_screen_recording(const df_screen_recording_request* request)
{
	if (!df_can_write_movies() || request == NULL)
	{
		return NULL;
	}

	if (request->present_window)
	{
		df_log(df_cs("df_start_screen_recording"),
		       df_cs("a window is not held above others here: it is recorded as it is"));
	}

	return df_start_window_recording(request, capture_linux_window, (void*)(uintptr_t)request->window);
}
