// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's Linux glue: no hardware video decode for FFmpeg to use - the counterpart
// of platform_win_av.cpp - the movie writer, which is FFmpeg's own here, libaom's AV1 and FFmpeg's AAC in an MP4
// (av_movie_writer.cpp), since the system has no encoder to ask, the screen recorder - the counterpart of
// platform_win_record.cpp - which films the window's own pixels, and the registration of the Linux platform tests,
// test_platform_linux.cpp, in place of the Windows-only subject file. The entry point and generated icon-font
// registration are shared in app.cpp, which calls libdesktop's UI runner on both platforms.

#include "pch.h"
#include "app_record.h"
#include "av_format.h"
#include "av_movie_writer.h"
#include "model.h"
#include "test_runner.h"

///////////////////////////////////////////////////////////////////////////////////////////////////
// Media
///////////////////////////////////////////////////////////////////////////////////////////////////

// No hardware decode until there is a renderer to present its surfaces. VAAPI belongs here, and
// only once the GPU backend can import an NV12 surface - a decoder whose output cannot be shown
// is slower than software, not faster.
av_hw_decode_target av_platform_hw_decode_target()
{
	return {};
}

// Never asked while av_platform_hw_decode_target answers that there is no hardware path.
bool av_platform_hw_decode_supported(AVBufferRef*, AVCodecID, int, int, int)
{
	return false;
}

bool av_platform_hw_device_usable(AVBufferRef*)
{
	return false;
}

// Never asked while av_platform_hw_decode_target answers that there is no hardware path.
AVBufferRef* av_platform_create_hw_device(int)
{
	return nullptr;
}

// No hardware picture is decoded here, so there is no device lock to lend.
void av_platform_decode_lock(const AVHWFramesContext*, render::video_picture&)
{
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Movies. FFmpeg's own writer: the system offers no encoder to write one with.
///////////////////////////////////////////////////////////////////////////////////////////////////

bool df::can_write_movies()
{
	return av_can_write_movies();
}

platform::movie_writer_ptr df::create_movie_writer(const platform::movie_writer_request& request)
{
	return av_create_movie_writer(request);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Recording. There is no desktop to ask for what the window shows with whatever is over it, so the window is
// recorded as it draws itself: its own pixels, read on the UI thread as the software renderer left them.
///////////////////////////////////////////////////////////////////////////////////////////////////

std::unique_ptr<screen_recording> start_screen_recording(const screen_recording_request& request)
{
	if (!df::can_write_movies()) return nullptr;

	if (request.present_window)
	{
		core::log(__FUNCTION__, "a window is not held above others here: it is recorded as it is");
	}

	return start_window_recording(request,
	                              [window = request.window] { return platform::capture_window_surface(window); });
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Tests. The Windows-only subject file is not built here; its counterpart is test_platform_linux.cpp.
///////////////////////////////////////////////////////////////////////////////////////////////////

void register_platform_tests(view_state& state, test_registry& tests)
{
#ifdef __linux__
	register_platform_linux_tests(state, tests);
	register_platform_linux_mtp_tests(state, tests);
#else
	(void)state;
	(void)tests;
#endif
}
