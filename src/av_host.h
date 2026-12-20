// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The two things a media session asks of the application that hosts it - repaint, and run
// this on the UI thread. Kept apart from av_player.h so the application's strategies can implement
// it without compiling the player.

#ifndef DF_AV_HOST_H
#define DF_AV_HOST_H

#include "df_async.h"
#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Non-virtual handle for the two callbacks a media session asks of its host.
   invalidate_view may be called from any thread (or UI thread as the host allows);
   post_ui brings a parcel to the UI thread and never fails to, as df_ui_post_parcel does, which it defaults to. */
typedef struct df_av_host
{
	void (*invalidate_view)(void* ctx, uint32_t invalid);
	void (*post_ui)(void* ctx, df_ui_parcel* parcel, df_ui_parcel_fn* fn);
	void* ctx;
} df_av_host;

static inline void df_av_host_invalidate_view(const df_av_host* host, uint32_t invalid)
{
	if (host != NULL && host->invalidate_view != NULL)
	{
		host->invalidate_view(host->ctx, invalid);
	}
}

static inline void df_av_host_post_ui(const df_av_host* host, df_ui_parcel* parcel, df_ui_parcel_fn* fn)
{
	if (host != NULL && host->post_ui != NULL)
	{
		host->post_ui(host->ctx, parcel, fn);
		return;
	}
	df_ui_post_parcel(parcel, fn);
}

#ifdef __cplusplus
}
#endif

#endif
