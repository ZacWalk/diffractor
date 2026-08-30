// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: How Diffractor writes a movie. df::create_movie_writer is the seam every caller uses: on Windows it is
// the system's, Media Foundation's H.264 and AAC through libdesktop, and on Linux, where the system has no encoder to
// ask, it is FFmpeg's own writer - AV1 by libaom and AAC by FFmpeg's encoder, in an MP4 - which av_movie_writer.cpp
// implements for libdesktop's movie_writer contract. docs/movie.md owns what a render and a recording write.

#pragma once

namespace df
{
	// Whether this system can write a movie. Asked of the running system rather than fixed at build time, and the
	// answer cached, as libdesktop's is: the first call belongs on a worker.
	bool can_write_movies();

	// A writer for the movie the request describes, or null where none can be made; why is in the log.
	platform::movie_writer_ptr create_movie_writer(const platform::movie_writer_request& request);
}

// FFmpeg's writer, whose encoders are those of the FFmpeg the build configured: the Linux configuration has
// libaom's AV1 and AAC, and the Windows one none, so there it is never offered.
bool av_can_write_movies();
platform::movie_writer_ptr av_create_movie_writer(const platform::movie_writer_request& request);

// The video bitrate a request that gives none is written at: the bits a pixel a frame Movie mixer derives its own
// from, so a file is about the size the Windows writer makes of the same movie.
int av_default_movie_bitrate(sizei extent, int frame_rate);
