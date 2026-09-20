// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: How Movie shows and hears an audio clip, which has no picture of its own. Each frame is the file as
// Diffractor plays it - a SID tune's or a tracker module's monitor, or the visualizer's bars beside its cover art -
// under its title, on a landscape frame or a Short's upright one. Frames are drawn by the software renderer on
// whichever one worker asks, into a display and monitor of their own that no view shares, so the preview and the
// render make the same pictures. Also how long such a clip lasts, which tunes a SID file holds, and how its sound is
// opened.

#ifndef DF_VIEW_MOVIE_AUDIO_H
#define DF_VIEW_MOVIE_AUDIO_H

#include "av_format.h"
#include "model_movie.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Whether Movie shows this file as an audio clip, drawn rather than decoded. Reads path. */
bool df_is_movie_audio(dd_string path);

/* The tunes an audio file holds, and the one it starts on, from 1: a SID file's, and a single tune for anything
   else. None for a SID file lib64 cannot play. Also the rate the clip's pictures move at, which a YouTube Short is
   made at: the frame rate of the machine a SID tune was written for, a tracker module's 50, and otherwise
   DF_MOVIE_AUDIO_FRAME_RATE. Reads the file, so it belongs on a worker. */
typedef struct df_movie_audio_tunes
{
	int32_t count;
	int32_t start;
	double picture_rate;
} df_movie_audio_tunes;

df_movie_audio_tunes df_movie_audio_songs(dd_string path);

/* How long Movie plays an audio file: a SID tune to the end its scan finds, fading as it starts again where it
   repeats, or for the span the player gives a tune it cannot tell; anything else for as long as its decoder says.
   Zero for a file nothing here can play. song is the tune of a SID file, from 1, or 0 for the one it starts on.
   Runs the tune or opens the file, so it belongs on a worker. */
double df_movie_audio_seconds(dd_string path, int32_t song);

/* Where a SID tune starts again, in seconds from its start, when its scan found it to repeat; zero for one that
   falls silent or that the scan could not tell, and for any other file. Belongs on a worker, as the scan does. */
double df_movie_audio_loop_seconds(dd_string path, int32_t song);

/* Opens an audio clip for the sound Movie mixes from it. A SID tune plays the tune asked for and ends where
   df_movie_audio_seconds says, one render shared by every reader; anything else opens as the decoder opens it.
   Reads path, writes decoder. Any worker thread. */
bool df_open_movie_audio(df_av_format_decoder* decoder, dd_string path, df_media_intent intent, int32_t song);

/* Releases any idle shared SID renders kept in the module's map. Call at shutdown or test teardown. */
void df_movie_audio_shutdown(void);

/* The pictures of one audio clip, for one thread at a time. The tune, or the bars, carry on from one frame to the
   next, so frames asked for in order cost only the time between them; a jump starts again just before it lands. */
typedef struct df_movie_audio_frames df_movie_audio_frames;

/* Creates a frame generator for path and song (from 1, or 0 for a SID file's start song). Returns NULL on allocation
   failure. Caller owns the returned object and must free it with df_movie_audio_frames_destroy. */
df_movie_audio_frames* df_movie_audio_frames_create(dd_string path, int32_t song);

/* Destroys self and releases all resources it holds. NULL is ignored. */
void df_movie_audio_frames_destroy(df_movie_audio_frames* self);

/* Returns the interned path of self. Valid while process lives. */
dd_string df_movie_audio_frames_path(const df_movie_audio_frames* self);

/* Returns the song index of self. */
int32_t df_movie_audio_frames_song(const df_movie_audio_frames* self);

/* The picture at `seconds` into the source, in the shape of `shape` - {DF_MOVIE_AUDIO_EXTENT_CX,
   DF_MOVIE_AUDIO_EXTENT_CY} for a movie, and an upright Short's own frame, which it fills, a SID monitor as large as
   that holds - as large as fits max_dim. Returns a retained df_image* (caller releases with df_image_release), or NULL
   for a file that cannot be played or once abandoned (cancel != NULL && df_cancelled(cancel, cancel_gen)). */
const df_image* df_movie_audio_frames_frame(df_movie_audio_frames* self, double seconds, ld_size max_dim,
                                            const df_cancel* abandon, uint32_t abandon_gen, ld_size shape);

#ifdef __cplusplus
}
#endif

#endif
