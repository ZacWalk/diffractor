// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SID tunes as audio the player plays like any other file. lib64's host library renders a tune, keeps each
// frame's SID registers beside its samples for the SID monitor, and finds how long a tune lasts by running it apart
// (lib64/host/sid_render.h); here the samples reach FFmpeg as a WAV stream, so the session's clock, pause, seeking
// and end need nothing of their own, and the stream is described as the index describes the file.

#pragma once

#include "av_pcm.h"
#include "lib64/host/sid_render.h"

// The WAV stream a session plays a tune's render through. A session's info describes that WAV - PCM at 689 kbit/s,
// and the WAV's layout - so the stream puts the tune in its place: the chip for the codec, no bit rate, and the tags
// and layout the index reads from the file, once the render has loaded.
platform::file_ptr open_rendered_audio_stream(std::shared_ptr<lib64::host::sid_tune_render> render);
