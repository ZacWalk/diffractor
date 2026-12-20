// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: C linkage for the entry point of libheif's FFmpeg decoder plugin, so that Diffractor's C can register it.
// Forced into decoder_ffmpeg.cc ahead of its own header (cmake/DiffractorHeif.cmake): the plugin's later declaration and
// its definition take the linkage of this first declaration.

#ifndef DIFFRACTOR_DECODER_FFMPEG_C_H
#define DIFFRACTOR_DECODER_FFMPEG_C_H

struct heif_decoder_plugin;

extern "C" const struct heif_decoder_plugin* get_decoder_plugin_ffmpeg(void);

#endif
