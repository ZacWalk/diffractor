// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Common map tile coordinate math, the synchronized tile cache over SQLite and libdesktop's
// web client, and the flat map's rendering, clustering, and pan/zoom engine.

#include "ui_map_common.h"

#include "app_version.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/web/client.h"
#include "util_interfaces.h"

#include <stdio.h>

/* ---- Coordinate and tile helpers ----------------------------------------------------------------------------- */

typedef struct df_tile_order_item
{
	double dist2;
	df_map_tile_id id;
} df_tile_order_item;

static int32_t tile_order_cmp(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_tile_order_item* lhs = (const df_tile_order_item*)a;
	const df_tile_order_item* rhs = (const df_tile_order_item*)b;
	if (lhs->dist2 < rhs->dist2)
	{
		return -1;
	}
	if (lhs->dist2 > rhs->dist2)
	{
		return 1;
	}
	return 0;
}

void df_order_tiles_from(df_map_tile_id_slice tiles, df_gps centre)
{
	if (tiles.len <= 1 || !df_gps_is_valid(centre))
	{
		return;
	}

	const double cx = df_lon_to_tile_x(centre.longitude, 0);
	const double cy = df_lat_to_tile_y(centre.latitude, 0);

	df_array keyed;
	df_array_init(&keyed, sizeof(df_tile_order_item));
	if (df_array_reserve(&keyed, tiles.len) != DD_OK)
	{
		df_array_free(&keyed);
		return;
	}

	for (size_t i = 0; i < tiles.len; ++i)
	{
		const df_map_tile_id t = tiles.p[i];
		const double size = 1.0 / ldexp(1.0, t.z);
		double dx = fabs(((double)t.x + 0.5) * size - cx);
		if (1.0 - dx < dx)
		{
			dx = 1.0 - dx;
		}
		const double dy = ((double)t.y + 0.5) * size - cy;
		df_tile_order_item* item = (df_tile_order_item*)df_array_push(&keyed);
		if (item == NULL)
		{
			df_array_free(&keyed);
			return;
		}
		item->dist2 = dx * dx + dy * dy;
		item->id = t;
	}

	if (df_array_sort(&keyed, tile_order_cmp, NULL) == DD_OK)
	{
		for (size_t i = 0; i < keyed.count; ++i)
		{
			const df_tile_order_item* item = (const df_tile_order_item*)df_array_at(&keyed, i);
			tiles.p[i] = item->id;
		}
	}

	df_array_free(&keyed);
}

dd_status df_get_tiles_for_view(ld_rect bounds, ld_point scroll_offset, df_gps center, int32_t zoom,
                                df_array* out_tiles)
{
	LD_CHECK(out_tiles != NULL && out_tiles->stride == sizeof(df_map_tile));

	if (!df_gps_is_valid(center) || zoom < 0 || zoom > DF_MAP_MAX_ZOOM)
	{
		return DD_OK;
	}

	const double center_tile_x_f = df_lon_to_tile_x(center.longitude, zoom);
	const double center_tile_y_f = df_lat_to_tile_y(center.latitude, zoom);

	const int32_t center_tile_x = (int32_t)floor(center_tile_x_f);
	const int32_t center_tile_y = (int32_t)floor(center_tile_y_f);

	const double offset_x = center_tile_x_f - (double)center_tile_x;
	const double offset_y = center_tile_y_f - (double)center_tile_y;

	const int32_t bounds_w = bounds.right - bounds.left;
	const int32_t bounds_h = bounds.bottom - bounds.top;

	const int32_t center_tile_screen_x = bounds.left + bounds_w / 2 - (int32_t)(offset_x * (double)DF_TILE_SIZE) +
	                                     scroll_offset.x;
	const int32_t center_tile_screen_y = bounds.top + bounds_h / 2 - (int32_t)(offset_y * (double)DF_TILE_SIZE) +
	                                     scroll_offset.y;

	int32_t start_tile_x = center_tile_x;
	int32_t start_screen_x = center_tile_screen_x;
	while (start_screen_x > bounds.left)
	{
		start_screen_x -= DF_TILE_SIZE;
		--start_tile_x;
	}

	int32_t start_tile_y = center_tile_y;
	int32_t start_screen_y = center_tile_screen_y;
	while (start_screen_y > bounds.top)
	{
		start_screen_y -= DF_TILE_SIZE;
		--start_tile_y;
	}

	const int32_t max_coord = (int32_t)(UINT32_C(1) << (uint32_t)zoom);

	for (int32_t y = start_tile_y, screen_y = start_screen_y; screen_y < bounds.bottom; ++y, screen_y += DF_TILE_SIZE)
	{
		for (int32_t x = start_tile_x, screen_x = start_screen_x; screen_x < bounds.right;
		     ++x, screen_x += DF_TILE_SIZE)
		{
			if (x >= 0 && x < max_coord && y >= 0 && y < max_coord)
			{
				df_map_tile* tile_info = (df_map_tile*)df_array_push(out_tiles);
				if (tile_info == NULL)
				{
					return DD_NO_MEMORY;
				}
				tile_info->coord = df_map_tile_id_make(x, y, zoom);
				tile_info->screen_pos.x = screen_x;
				tile_info->screen_pos.y = screen_y;
			}
		}
	}

	return DD_OK;
}

dd_string df_generate_tile_path(df_map_tile_id coord, dd_slice_u8 out)
{
	if (out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	const int n = snprintf((char*)out.p, out.len, "/%d/%d/%d.png", coord.z, coord.x, coord.y);
	if (n <= 0)
	{
		out.p[0] = 0;
		return df_string_empty();
	}
	const size_t len = (size_t)n < out.len ? (size_t)n : out.len - 1;
	out.p[len] = 0;
	return dd_string_make(out.p, len);
}

dd_string df_tile_user_agent(dd_slice_u8 out)
{
	if (out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	const dd_string ver = df_app_version_text();
	const int n = snprintf((char*)out.p, out.len, "Diffractor/%.*s (+https://diffractor.com)", (int)ver.len,
	                       ver.p != NULL ? (const char*)ver.p : "");
	if (n <= 0)
	{
		out.p[0] = 0;
		return df_string_empty();
	}
	const size_t len = (size_t)n < out.len ? (size_t)n : out.len - 1;
	out.p[len] = 0;
	return dd_string_make(out.p, len);
}

/* ---- Drawing helpers ----------------------------------------------------------------------------------------- */

static ld_rect map_px_rect(const ui_paint_event* p, int32_t x, int32_t y, int32_t w, int32_t h)
{
	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	ld_rect r;
	r.left = p->pixels.left + (int32_t)lround((double)((float)x * s));
	r.top = p->pixels.top + (int32_t)lround((double)((float)y * s));
	r.right = p->pixels.left + (int32_t)lround((double)((float)(x + w) * s));
	r.bottom = p->pixels.top + (int32_t)lround((double)((float)(y + h) * s));
	return r;
}

static ld_rect map_px_rect_edges(const ui_paint_event* p, int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	return map_px_rect(p, left, top, right - left, bottom - top);
}

static draw_font map_make_font(draw_text_cache* tc, float dips, int32_t weight, float scale)
{
	if (tc == NULL)
	{
		return 0;
	}
	uint8_t family_buf[256];
	size_t family_len = 0;
	dd_string family = df_cs("sans-serif");
	if (draw_font_family_resolve(tc, family, dd_slice_of(family_buf, sizeof family_buf), &family_len) == DD_OK &&
	    family_len > 0)
	{
		family = dd_string_make(family_buf, family_len);
	}
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = family;
	desc.size = dips * (scale > 0.0f ? scale : 1.0f);
	desc.weight = weight;
	draw_font font = 0;
	if (draw_font_make(tc, &desc, &font) != DD_OK)
	{
		return 0;
	}
	return font;
}

void df_draw_map_attribution(const ui_paint_event* p, ld_rect bounds)
{
	if (p == NULL || p->rec == NULL || p->text == NULL || p->scratch == NULL)
	{
		return;
	}

	const dd_string attribution = df_cs("\xC2\xA9 OpenStreetMap contributors");
	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	const int32_t pad = (int32_t)lround((double)(4.0f * s));
	const draw_font font = map_make_font(p->text, 11.0f, 400, s);
	if (font == 0)
	{
		return;
	}

	const ld_rect px_bounds = map_px_rect_edges(p, bounds.left, bounds.top, bounds.right, bounds.bottom);
	const int32_t bounds_w = px_bounds.right - px_bounds.left;
	if (bounds_w <= 0)
	{
		return;
	}

	const draw_text_layout* layout = NULL;
	if (draw_text_layout_build(p->text, p->scratch, font, DRAW_TEXT_SINGLE_LINE, attribution, bounds_w, 0, &layout) !=
	        DD_OK ||
	    layout == NULL)
	{
		return;
	}

	const int32_t w = layout->extent.width + pad * 2;
	const int32_t h = layout->extent.height + pad;

	ld_rect bg_rect;
	bg_rect.left = df_max_i32(px_bounds.left, px_bounds.right - w);
	bg_rect.top = df_max_i32(px_bounds.top, px_bounds.bottom - h);
	bg_rect.right = px_bounds.right;
	bg_rect.bottom = px_bounds.bottom;

	draw_color bg = {0.0f, 0.0f, 0.0f, 0.4f};
	draw_list_fill_rect(p->rec, bg_rect, bg);

	ld_point origin;
	origin.x = bg_rect.left + pad;
	origin.y = bg_rect.top + ((bg_rect.bottom - bg_rect.top) - layout->extent.height) / 2;
	draw_color fg = {1.0f, 1.0f, 1.0f, 0.9f};
	draw_list_text(p->rec, layout, origin, fg, (draw_highlight_view){NULL, 0});
}

/* ---- Synchronized tile cache --------------------------------------------------------------------------------- */

struct df_map_tile_entry
{
	df_shared shared; /* kind DF_SHARED_MAP_TILE_ENTRY */
	sys_mutex mutex;
	const df_image* surface; /* retained */
	bool in_view;
	bool requested;
	uint32_t rank;
	int64_t retry_ms;
};

typedef struct df_map_tile_cache_slot
{
	df_map_tile_id coord;
	const df_map_tile_entry* entry; /* retained */
} df_map_tile_cache_slot;

struct df_map_tile_liveness
{
	df_shared shared; /* kind DF_SHARED_MAP_TILE_LIVENESS */
	uint32_t alive;   /* atomic via sys_atomic_*_u32 */
	df_map_tile_invalidate_fn* invalidate;
	void* invalidate_ctx;
};

typedef struct df_map_tile_waiting
{
	df_map_tile_id coord;
	const df_map_tile_entry* entry; /* retained */
} df_map_tile_waiting;

struct df_map_tile_download_queue
{
	df_shared shared; /* kind DF_SHARED_MAP_TILE_DOWNLOADS */
	sys_mutex mutex;
	df_array waiting; /* df_map_tile_waiting */
	int32_t running;
	df_map_tile_download_fn* download;
	void* download_ctx;
};

static const df_map_tile_entry* tile_entry_retain(const df_map_tile_entry* e)
{
	return (const df_map_tile_entry*)df_shared_retain(e != NULL ? &e->shared : NULL);
}

static void tile_entry_release(const df_map_tile_entry* e)
{
	df_shared_release(e != NULL ? &e->shared : NULL);
}

static void tile_entry_on_release(df_shared* s)
{
	df_map_tile_entry* e = (df_map_tile_entry*)s;
	if (e->surface != NULL)
	{
		df_image_release(e->surface);
		e->surface = NULL;
	}
}

static df_map_tile_entry* tile_entry_create(void)
{
	df_map_tile_entry* e = (df_map_tile_entry*)df_shared_alloc(sizeof(df_map_tile_entry), DF_SHARED_MAP_TILE_ENTRY,
	                                                           tile_entry_on_release);
	return e;
}

static const df_map_tile_liveness* tile_liveness_retain(const df_map_tile_liveness* l)
{
	return (const df_map_tile_liveness*)df_shared_retain(l != NULL ? &l->shared : NULL);
}

static void tile_liveness_release(const df_map_tile_liveness* l)
{
	df_shared_release(l != NULL ? &l->shared : NULL);
}

static df_map_tile_liveness* tile_liveness_create(df_map_tile_invalidate_fn* invalidate, void* ctx)
{
	df_map_tile_liveness* l = (df_map_tile_liveness*)df_shared_alloc(sizeof(df_map_tile_liveness),
	                                                                 DF_SHARED_MAP_TILE_LIVENESS, NULL);
	if (l != NULL)
	{
		sys_atomic_store_u32(&l->alive, 1);
		l->invalidate = invalidate;
		l->invalidate_ctx = ctx;
	}
	return l;
}

static const df_map_tile_download_queue* tile_downloads_retain(const df_map_tile_download_queue* q)
{
	return (const df_map_tile_download_queue*)df_shared_retain(q != NULL ? &q->shared : NULL);
}

static void tile_downloads_release(const df_map_tile_download_queue* q)
{
	df_shared_release(q != NULL ? &q->shared : NULL);
}

static void tile_downloads_on_release(df_shared* s)
{
	df_map_tile_download_queue* q = (df_map_tile_download_queue*)s;
	for (size_t i = 0; i < q->waiting.count; ++i)
	{
		const df_map_tile_waiting* w = (const df_map_tile_waiting*)df_array_at(&q->waiting, i);
		tile_entry_release(w->entry);
	}
	df_array_free(&q->waiting);
}

static df_map_tile_download_queue* tile_downloads_create(df_map_tile_download_fn* download, void* ctx)
{
	df_map_tile_download_queue* q = (df_map_tile_download_queue*)df_shared_alloc(sizeof(df_map_tile_download_queue),
	                                                                             DF_SHARED_MAP_TILE_DOWNLOADS,
	                                                                             tile_downloads_on_release);
	if (q != NULL)
	{
		df_array_init(&q->waiting, sizeof(df_map_tile_waiting));
		q->download = download;
		q->download_ctx = ctx;
	}
	return q;
}

/* ---- Shared SQLite tile store on DF_QUEUE_TILE_DB ------------------------------------------------------------- */

/* The tile database thread's own, as C++'s start_tile_db kept it: opened and pruned by the thread's starting hook,
   committed after each batch, and closed by its stopping hook. */
static df_tile_cache_db g_tile_db;
static bool g_tile_db_initialized = false;
static df_tile_cache_db* g_test_tile_db = NULL;

void df_map_tile_cache_set_test_db(df_tile_cache_db* db)
{
	g_test_tile_db = db;
	df_async_set_test_tile_db(db);
}

/* The store a tile task uses: a test's, or the one the thread opened before it ran any. */
static df_tile_cache_db* tile_db_current(void)
{
	return g_test_tile_db != NULL ? g_test_tile_db : &g_tile_db;
}

static void tile_db_starting(void)
{
	df_tile_cache_db_init(&g_tile_db);
	g_tile_db_initialized = true;
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_resolve_tile_cache_db_path(dd_slice_of(path_buf, sizeof path_buf));
	if (path.len > 0)
	{
		df_tile_cache_db_open(&g_tile_db, path);
		/* A cache carried in from earlier sessions is bounded before it is served, not once a few hundred writes have
		   grown it further. */
		df_tile_cache_db_prune(&g_tile_db);
	}
}

/* One commit per batch: the stamps and stores one pan earns share a transaction, never one each. */
static void tile_db_after_batch(void)
{
	if (g_tile_db_initialized)
	{
		df_tile_cache_db_flush(&g_tile_db);
	}
}

static void tile_db_stopping(void)
{
	if (g_tile_db_initialized)
	{
		df_tile_cache_db_close(&g_tile_db);
		g_tile_db_initialized = false;
	}
}

static const df_async_database_hooks tile_db_hooks = {
	.starting = tile_db_starting,
	.after_batch = tile_db_after_batch,
	.stopping = tile_db_stopping,
};

/* Posts to the tile database, letting its thread run on the first post: a session without a map never opens or
   prunes the store, as C++'s queue_tile_db deferred it. Any thread. */
static dd_status tile_db_post(df_task_fn* fn, dd_view_u8 payload, df_task_discard_fn* discard)
{
	if (g_test_tile_db == NULL)
	{
		/* Refused only where the thread does not run - in tests, or once closing - and the post then says so. */
		(void)df_async_serve_database(DF_QUEUE_TILE_DB, &tile_db_hooks);
	}
	return df_async_post_with_discard(DF_QUEUE_TILE_DB, fn, payload, discard);
}

int64_t df_distance_squared(ld_point p, ld_rect r)
{
	int64_t dx = 0;
	if (p.x < r.left)
	{
		dx = (int64_t)r.left - (int64_t)p.x;
	}
	else if (p.x > r.right)
	{
		dx = (int64_t)p.x - (int64_t)r.right;
	}
	int64_t dy = 0;
	if (p.y < r.top)
	{
		dy = (int64_t)r.top - (int64_t)p.y;
	}
	else if (p.y > r.bottom)
	{
		dy = (int64_t)p.y - (int64_t)r.bottom;
	}
	return dx * dx + dy * dy;
}

/* ---- OSM downloader via libdesktop web_client ---------------------------------------------------------------- */

static sys_mutex g_osm_host_lock;
static web_host* g_osm_host = NULL;

static const df_bytes* download_from_osm(void* ctx, df_map_tile_id coord)
{
	(void)ctx;

	uint8_t path_buf[64];
	const dd_string path = df_generate_tile_path(coord, dd_slice_of(path_buf, sizeof path_buf));
	if (path.len == 0)
	{
		return NULL;
	}

	uint8_t ua_buf[128];
	const dd_string ua = df_tile_user_agent(dd_slice_of(ua_buf, sizeof ua_buf));

	sys_mutex_lock_exclusive(&g_osm_host_lock);
	if (g_osm_host == NULL)
	{
		web_host_config cfg;
		memset(&cfg, 0, sizeof cfg);
		cfg.name = DF_OSM_TILE_HOST;
		cfg.user_agent = ua;
		(void)web_host_create(&cfg, df_alloc(), &g_osm_host, NULL);
	}
	web_host* host = g_osm_host;
	sys_mutex_unlock_exclusive(&g_osm_host_lock);

	if (host == NULL)
	{
		return NULL;
	}

	const web_param headers[1] = {{df_cs("User-Agent"), ua}};
	web_request req;
	memset(&req, 0, sizeof req);
	req.verb = WEB_GET;
	req.path = path;
	req.headers.p = headers;
	req.headers.len = 1;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);

	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();

	const web_response* response = NULL;
	const dd_status st = web_send(host, &req, &scratch, &pack, &response, NULL);
	const df_bytes* result = NULL;

	if (st == DD_OK && response != NULL)
	{
		const dd_view_u8 body = web_response_body(response);
		if (response->status == 200 && body.len > 0)
		{
			result = df_bytes_make(body);
		}
		if (pack.allocated)
		{
			dd_block_free(&response->block, df_alloc());
		}
	}

	dd_arena_free(&scratch);
	return result;
}

void df_map_osm_host_shutdown(void)
{
	sys_mutex_lock_exclusive(&g_osm_host_lock);
	web_host_destroy(g_osm_host, df_alloc());
	g_osm_host = NULL;
	sys_mutex_unlock_exclusive(&g_osm_host_lock);
}

/* ---- Tile entry state machine -------------------------------------------------------------------------------- */

static bool tile_still_wanted(const df_map_tile_entry* ce)
{
	df_map_tile_entry* e = (df_map_tile_entry*)(uintptr_t)ce;
	sys_mutex_lock_exclusive(&e->mutex);
	const bool wanted = e->in_view && e->surface == NULL;
	if (!wanted)
	{
		e->requested = false;
	}
	sys_mutex_unlock_exclusive(&e->mutex);
	return wanted;
}

static void tile_failed(const df_map_tile_entry* ce, int64_t retry_ms)
{
	df_map_tile_entry* e = (df_map_tile_entry*)(uintptr_t)ce;
	sys_mutex_lock_exclusive(&e->mutex);
	e->requested = false;
	e->retry_ms = retry_ms;
	sys_mutex_unlock_exclusive(&e->mutex);
}

static uint32_t tile_rank_of(const df_map_tile_entry* ce)
{
	df_map_tile_entry* e = (df_map_tile_entry*)(uintptr_t)ce;
	sys_mutex_lock_exclusive(&e->mutex);
	const uint32_t r = e->rank;
	sys_mutex_unlock_exclusive(&e->mutex);
	return r;
}

typedef struct df_tile_invalidate_payload
{
	const df_map_tile_liveness* liveness;
} df_tile_invalidate_payload;

static void tile_invalidate_ui_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_tile_invalidate_payload))
	{
		return;
	}
	df_tile_invalidate_payload p;
	memcpy(&p, payload.p, sizeof p);
	if (p.liveness != NULL)
	{
		if (sys_atomic_load_u32(&p.liveness->alive) != 0 && p.liveness->invalidate != NULL)
		{
			p.liveness->invalidate(p.liveness->invalidate_ctx);
		}
		tile_liveness_release(p.liveness);
	}
}

/* An invalidation the window closed before taking: its liveness hold goes back. */
static void tile_invalidate_discard(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	if (payload.len != sizeof(df_tile_invalidate_payload))
	{
		return;
	}
	df_tile_invalidate_payload p;
	memcpy(&p, payload.p, sizeof p);
	if (p.liveness != NULL)
	{
		tile_liveness_release(p.liveness);
	}
}

static void tile_publish(const df_map_tile_entry* ce, const df_map_tile_liveness* liveness, const df_bytes* data)
{
	if (!tile_still_wanted(ce))
	{
		return;
	}

	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		tile_failed(ce, (int64_t)df_now_ms() + DF_MAP_TILE_RETRY_AFTER_MS);
		return;
	}

	df_image* surface = df_files_bytes_to_surface(&ff, df_bytes_view(data), (ld_size){0, 0}, false,
	                                              DF_DECODE_INTENT_DISPLAY);
	df_files_free(&ff);

	if (surface == NULL)
	{
		tile_failed(ce, (int64_t)df_now_ms() + DF_MAP_TILE_RETRY_AFTER_MS);
		return;
	}

	df_map_tile_entry* e = (df_map_tile_entry*)(uintptr_t)ce;
	bool published = false;
	sys_mutex_lock_exclusive(&e->mutex);
	e->requested = false;
	if (e->surface == NULL)
	{
		e->surface = surface;
		surface = NULL;
		published = e->in_view;
	}
	sys_mutex_unlock_exclusive(&e->mutex);

	if (surface != NULL)
	{
		df_image_release(surface);
	}

	if (published && liveness != NULL && sys_atomic_load_u32(&liveness->alive) != 0)
	{
		df_tile_invalidate_payload p;
		p.liveness = tile_liveness_retain(liveness);
		if (df_ui_post_with_discard(tile_invalidate_ui_task, DF_PAYLOAD(p), tile_invalidate_discard) != DD_OK)
		{
			tile_liveness_release(p.liveness);
		}
	}
}

/* ---- Async tasks --------------------------------------------------------------------------------------------- */

typedef struct df_tile_decode_payload
{
	const df_map_tile_entry* entry;
	const df_map_tile_liveness* liveness;
	const df_bytes* data;
} df_tile_decode_payload;

static void discard_tile_decode(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	df_tile_decode_payload p;
	memcpy(&p, payload.p, sizeof p);
	tile_failed(p.entry, (int64_t)df_now_ms() + DF_MAP_TILE_RETRY_AFTER_MS);
	df_bytes_release(p.data);
	tile_liveness_release(p.liveness);
	tile_entry_release(p.entry);
}

static void tile_decode_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_tile_decode_payload))
	{
		return;
	}
	df_tile_decode_payload p;
	memcpy(&p, payload.p, sizeof p);
	if (p.entry != NULL && p.data != NULL)
	{
		tile_publish(p.entry, p.liveness, p.data);
	}
	df_bytes_release(p.data);
	tile_liveness_release(p.liveness);
	tile_entry_release(p.entry);
}

typedef struct df_tile_store_payload
{
	int64_t key;
	const df_bytes* data;
} df_tile_store_payload;

static void discard_tile_store(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	df_tile_store_payload p;
	memcpy(&p, payload.p, sizeof p);
	df_bytes_release(p.data);
}

static void tile_db_store_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_tile_store_payload))
	{
		return;
	}
	df_tile_store_payload p;
	memcpy(&p, payload.p, sizeof p);
	if (p.data != NULL)
	{
		df_tile_cache_db* db = tile_db_current();
		df_tile_cache_db_store(db, p.key, df_bytes_view(p.data));
		if (db == g_test_tile_db)
		{
			/* A test's store has no thread to commit after the batch. */
			df_tile_cache_db_flush(db);
		}
		df_bytes_release(p.data);
	}
}

typedef struct df_tile_download_worker_payload
{
	const df_map_tile_download_queue* downloads;
	const df_map_tile_liveness* liveness;
} df_tile_download_worker_payload;

static void discard_tile_download(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	df_tile_download_worker_payload p;
	memcpy(&p, payload.p, sizeof p);
	df_map_tile_download_queue* q = (df_map_tile_download_queue*)(uintptr_t)p.downloads;
	df_array abandoned = {0};
	sys_mutex_lock_exclusive(&q->mutex);
	if (--q->running == 0)
	{
		/* No worker remains to take these requests; settle them outside the queue lock. */
		abandoned = q->waiting;
		df_array_init(&q->waiting, sizeof(df_map_tile_waiting));
	}
	sys_mutex_unlock_exclusive(&q->mutex);

	const int64_t retry = (int64_t)df_now_ms() + DF_MAP_TILE_RETRY_AFTER_MS;
	for (size_t i = 0; i < abandoned.count; ++i)
	{
		const df_map_tile_waiting* waiting = (const df_map_tile_waiting*)df_array_at(&abandoned, i);
		tile_failed(waiting->entry, retry);
		tile_entry_release(waiting->entry);
	}
	df_array_free(&abandoned);
	tile_liveness_release(p.liveness);
	tile_downloads_release(p.downloads);
}

static void tile_download_waiting_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_tile_download_worker_payload))
	{
		return;
	}
	df_tile_download_worker_payload wp;
	memcpy(&wp, payload.p, sizeof wp);

	df_map_tile_download_queue* q = (df_map_tile_download_queue*)(uintptr_t)wp.downloads;
	if (q == NULL)
	{
		tile_liveness_release(wp.liveness);
		return;
	}

	for (;;)
	{
		df_map_tile_id coord = {0, 0, 0};
		const df_map_tile_entry* e = NULL;
		df_map_tile_download_fn* download = NULL;
		void* download_ctx = NULL;

		sys_mutex_lock_exclusive(&q->mutex);
		size_t write_idx = 0;
		for (size_t i = 0; i < q->waiting.count; ++i)
		{
			const df_map_tile_waiting* w = (const df_map_tile_waiting*)df_array_at(&q->waiting, i);
			if (!tile_still_wanted(w->entry))
			{
				tile_entry_release(w->entry);
			}
			else
			{
				if (write_idx != i)
				{
					df_map_tile_waiting* dst = (df_map_tile_waiting*)df_array_at(&q->waiting, write_idx);
					*dst = *w;
				}
				++write_idx;
			}
		}
		q->waiting.count = write_idx;

		if (q->waiting.count == 0)
		{
			--q->running;
			sys_mutex_unlock_exclusive(&q->mutex);
			break;
		}

		size_t best_idx = 0;
		uint32_t best_rank = UINT32_MAX;
		for (size_t i = 0; i < q->waiting.count; ++i)
		{
			const df_map_tile_waiting* w = (const df_map_tile_waiting*)df_array_at(&q->waiting, i);
			const uint32_t r = tile_rank_of(w->entry);
			if (i == 0 || r < best_rank)
			{
				best_rank = r;
				best_idx = i;
			}
		}

		const df_map_tile_waiting chosen = *(const df_map_tile_waiting*)df_array_at(&q->waiting, best_idx);
		df_array_remove(&q->waiting, best_idx);
		coord = chosen.coord;
		e = chosen.entry;
		download = q->download;
		download_ctx = q->download_ctx;
		sys_mutex_unlock_exclusive(&q->mutex);

		const df_bytes* data = download != NULL ? download(download_ctx, coord) : NULL;
		if (data == NULL || data->len == 0)
		{
			if (data != NULL)
			{
				df_bytes_release(data);
			}
			tile_failed(e, (int64_t)df_now_ms() + DF_MAP_TILE_RETRY_AFTER_MS);
			tile_entry_release(e);
			continue;
		}

		df_tile_store_payload sp;
		sp.key = df_map_tile_db_key(coord.z, coord.x, coord.y);
		sp.data = (const df_bytes*)df_shared_retain(&data->shared);
		if (tile_db_post(tile_db_store_task, DF_PAYLOAD(sp), discard_tile_store) != DD_OK)
		{
			discard_tile_store(NULL, DF_PAYLOAD(sp));
		}

		tile_publish(e, wp.liveness, data);
		df_bytes_release(data);
		tile_entry_release(e);
	}

	tile_liveness_release(wp.liveness);
	tile_downloads_release(wp.downloads);
}

static void queue_tile_download(const df_map_tile_download_queue* downloads, const df_map_tile_liveness* liveness,
                                df_map_tile_id coord, const df_map_tile_entry* entry)
{
	df_map_tile_download_queue* q = (df_map_tile_download_queue*)(uintptr_t)downloads;
	bool start = false;

	sys_mutex_lock_exclusive(&q->mutex);
	df_map_tile_waiting* w = (df_map_tile_waiting*)df_array_push(&q->waiting);
	if (w != NULL)
	{
		w->coord = coord;
		w->entry = tile_entry_retain(entry);
		if (q->running < DF_MAP_TILE_MAX_DOWNLOADS)
		{
			++q->running;
			start = true;
		}
	}
	else
	{
		tile_failed(entry, (int64_t)df_now_ms() + DF_MAP_TILE_RETRY_AFTER_MS);
	}
	sys_mutex_unlock_exclusive(&q->mutex);

	if (start)
	{
		df_tile_download_worker_payload wp;
		wp.downloads = tile_downloads_retain(downloads);
		wp.liveness = tile_liveness_retain(liveness);
		if (df_async_post_with_discard(DF_QUEUE_MAP_TILE, tile_download_waiting_task, DF_PAYLOAD(wp),
		                               discard_tile_download) != DD_OK)
		{
			discard_tile_download(NULL, DF_PAYLOAD(wp));
		}
	}
}

typedef struct df_tile_fetch_payload
{
	df_map_tile_id coord;
	const df_map_tile_entry* entry;
	const df_map_tile_liveness* liveness;
	const df_map_tile_download_queue* downloads;
} df_tile_fetch_payload;

static void discard_tile_fetch(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	df_tile_fetch_payload p;
	memcpy(&p, payload.p, sizeof p);
	tile_failed(p.entry, (int64_t)df_now_ms() + DF_MAP_TILE_RETRY_AFTER_MS);
	tile_downloads_release(p.downloads);
	tile_liveness_release(p.liveness);
	tile_entry_release(p.entry);
}

static void tile_db_fetch_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_tile_fetch_payload))
	{
		return;
	}
	df_tile_fetch_payload p;
	memcpy(&p, payload.p, sizeof p);

	if (p.entry != NULL && tile_still_wanted(p.entry))
	{
		df_tile_cache_db* db = tile_db_current();
		const df_bytes* data = df_tile_cache_db_load(db, df_map_tile_db_key(p.coord.z, p.coord.x, p.coord.y));
		if (data != NULL && data->len > 0)
		{
			df_tile_decode_payload dp;
			dp.entry = tile_entry_retain(p.entry);
			dp.liveness = tile_liveness_retain(p.liveness);
			dp.data = data;
			if (df_async_post_with_discard(DF_QUEUE_MAP_TILE, tile_decode_task, DF_PAYLOAD(dp), discard_tile_decode) !=
			    DD_OK)
			{
				discard_tile_decode(NULL, DF_PAYLOAD(dp));
			}
		}
		else
		{
			if (data != NULL)
			{
				df_bytes_release(data);
			}
			if (!df_network_allowed())
			{
				tile_failed(p.entry, INT64_MAX);
			}
			else if (p.downloads != NULL)
			{
				queue_tile_download(p.downloads, p.liveness, p.coord, p.entry);
			}
		}
	}

	tile_downloads_release(p.downloads);
	tile_liveness_release(p.liveness);
	tile_entry_release(p.entry);
}

/* ---- df_map_tile_cache public API ---------------------------------------------------------------------------- */

void df_map_tile_cache_init(df_map_tile_cache* self, df_map_tile_invalidate_fn* invalidate, void* ctx, size_t capacity)
{
	memset(self, 0, sizeof *self);
	self->capacity = capacity > 0 ? capacity : DF_MAP_TILE_DEFAULT_CAPACITY;
	df_array_init(&self->entries, sizeof(df_map_tile_cache_slot));
	df_hash_init(&self->index);
	self->liveness = tile_liveness_create(invalidate, ctx);
	self->downloads = tile_downloads_create(download_from_osm, NULL);
}

void df_map_tile_cache_free(df_map_tile_cache* self)
{
	if (self->liveness != NULL)
	{
		df_map_tile_liveness* l = (df_map_tile_liveness*)(uintptr_t)self->liveness;
		sys_atomic_store_u32(&l->alive, 0);
	}
	df_map_tile_cache_clear(self);
	df_array_free(&self->entries);
	df_hash_free(&self->index);
	tile_liveness_release(self->liveness);
	self->liveness = NULL;
	tile_downloads_release(self->downloads);
	self->downloads = NULL;
}

void df_map_tile_cache_download_with(df_map_tile_cache* self, df_map_tile_download_fn* fn, void* ctx)
{
	if (self->downloads == NULL)
	{
		return;
	}
	df_map_tile_download_queue* q = (df_map_tile_download_queue*)(uintptr_t)self->downloads;
	sys_mutex_lock_exclusive(&q->mutex);
	q->download = fn != NULL ? fn : download_from_osm;
	q->download_ctx = fn != NULL ? ctx : NULL;
	sys_mutex_unlock_exclusive(&q->mutex);
}

static size_t tile_cache_find_slot(const df_map_tile_cache* self, df_map_tile_id coord)
{
	uint64_t idx = 0;
	if (df_hash_get(&self->index, df_map_tile_id_hash(coord), &idx) && idx < self->entries.count)
	{
		const df_map_tile_cache_slot* slot = (const df_map_tile_cache_slot*)df_array_at(&self->entries, (size_t)idx);
		if (df_map_tile_id_eq(slot->coord, coord))
		{
			return (size_t)idx;
		}
	}
	for (size_t i = 0; i < self->entries.count; ++i)
	{
		const df_map_tile_cache_slot* slot = (const df_map_tile_cache_slot*)df_array_at(&self->entries, i);
		if (df_map_tile_id_eq(slot->coord, coord))
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static void tile_cache_evict(df_map_tile_cache* self)
{
	if (self->entries.count <= self->capacity)
	{
		return;
	}

	size_t i = 0;
	while (i < self->entries.count && self->entries.count > self->capacity)
	{
		const df_map_tile_cache_slot* slot = (const df_map_tile_cache_slot*)df_array_at(&self->entries, i);
		df_map_tile_entry* e = (df_map_tile_entry*)(uintptr_t)slot->entry;
		sys_mutex_lock_exclusive(&e->mutex);
		const bool in_view = e->in_view;
		sys_mutex_unlock_exclusive(&e->mutex);

		if (in_view)
		{
			++i;
		}
		else
		{
			tile_entry_release(slot->entry);
			df_array_remove(&self->entries, i);
		}
	}

	df_hash_clear(&self->index);
	for (size_t j = 0; j < self->entries.count; ++j)
	{
		const df_map_tile_cache_slot* slot = (const df_map_tile_cache_slot*)df_array_at(&self->entries, j);
		(void)df_hash_put(&self->index, df_map_tile_id_hash(slot->coord), (uint64_t)j);
	}
}

void df_map_tile_cache_show(df_map_tile_cache* self, df_map_tile_id_view tiles)
{
	df_hash ranks;
	df_hash_init(&ranks);
	for (size_t i = 0; i < tiles.len; ++i)
	{
		const uint64_t h = df_map_tile_id_hash(tiles.p[i]);
		if (!df_hash_get(&ranks, h, NULL))
		{
			(void)df_hash_put(&ranks, h, (uint64_t)i);
		}
	}

	for (size_t i = 0; i < self->entries.count; ++i)
	{
		const df_map_tile_cache_slot* slot = (const df_map_tile_cache_slot*)df_array_at(&self->entries, i);
		df_map_tile_entry* e = (df_map_tile_entry*)(uintptr_t)slot->entry;
		uint64_t rank_val = 0;
		const bool in_view = df_hash_get(&ranks, df_map_tile_id_hash(slot->coord), &rank_val);
		sys_mutex_lock_exclusive(&e->mutex);
		e->in_view = in_view;
		if (in_view)
		{
			e->rank = (uint32_t)rank_val;
		}
		sys_mutex_unlock_exclusive(&e->mutex);
	}

	const int64_t now = (int64_t)df_now_ms();

	for (size_t i = 0; i < tiles.len; ++i)
	{
		const df_map_tile_id coord = tiles.p[i];
		size_t idx = tile_cache_find_slot(self, coord);
		if (idx == SIZE_MAX)
		{
			df_map_tile_entry* created = tile_entry_create();
			if (created == NULL)
			{
				continue;
			}
			df_map_tile_cache_slot* slot = (df_map_tile_cache_slot*)df_array_push(&self->entries);
			if (slot == NULL)
			{
				tile_entry_release(created);
				continue;
			}
			slot->coord = coord;
			slot->entry = created;
			idx = self->entries.count - 1;
			(void)df_hash_put(&self->index, df_map_tile_id_hash(coord), (uint64_t)idx);
		}

		const df_map_tile_cache_slot* slot = (const df_map_tile_cache_slot*)df_array_at(&self->entries, idx);
		df_map_tile_entry* e = (df_map_tile_entry*)(uintptr_t)slot->entry;
		uint64_t rank_val = (uint64_t)i;
		(void)df_hash_get(&ranks, df_map_tile_id_hash(coord), &rank_val);

		bool need_fetch = false;
		sys_mutex_lock_exclusive(&e->mutex);
		e->in_view = true;
		e->rank = (uint32_t)rank_val;
		if (e->surface == NULL && !e->requested && now >= e->retry_ms)
		{
			e->requested = true;
			need_fetch = true;
		}
		sys_mutex_unlock_exclusive(&e->mutex);

		if (need_fetch)
		{
			const df_async_mode mode = df_async_mode_now();
			if ((mode == DF_ASYNC_INLINE || mode == DF_ASYNC_DEFERRED) && df_async_test_tile_db() == NULL)
			{
				continue;
			}
			df_tile_fetch_payload fp;
			fp.coord = coord;
			fp.entry = tile_entry_retain(e);
			fp.liveness = tile_liveness_retain(self->liveness);
			fp.downloads = tile_downloads_retain(self->downloads);
			if (tile_db_post(tile_db_fetch_task, DF_PAYLOAD(fp), discard_tile_fetch) != DD_OK)
			{
				tile_failed(e, now + DF_MAP_TILE_RETRY_AFTER_MS);
				tile_downloads_release(fp.downloads);
				tile_liveness_release(fp.liveness);
				tile_entry_release(fp.entry);
			}
		}
	}

	df_hash_free(&ranks);
	tile_cache_evict(self);
}

const df_image* df_map_tile_cache_surface(const df_map_tile_cache* self, df_map_tile_id coord)
{
	const size_t idx = tile_cache_find_slot(self, coord);
	if (idx == SIZE_MAX)
	{
		return NULL;
	}
	const df_map_tile_cache_slot* slot = (const df_map_tile_cache_slot*)df_array_at(&self->entries, idx);
	df_map_tile_entry* e = (df_map_tile_entry*)(uintptr_t)slot->entry;
	sys_mutex_lock_exclusive(&e->mutex);
	const df_image* surf = df_image_retain(e->surface);
	sys_mutex_unlock_exclusive(&e->mutex);
	return surf;
}

void df_map_tile_cache_clear(df_map_tile_cache* self)
{
	for (size_t i = 0; i < self->entries.count; ++i)
	{
		const df_map_tile_cache_slot* slot = (const df_map_tile_cache_slot*)df_array_at(&self->entries, i);
		df_map_tile_entry* e = (df_map_tile_entry*)(uintptr_t)slot->entry;
		sys_mutex_lock_exclusive(&e->mutex);
		e->in_view = false;
		sys_mutex_unlock_exclusive(&e->mutex);
		tile_entry_release(slot->entry);
	}
	df_array_clear(&self->entries);
	df_hash_clear(&self->index);
}

/* ---- Marker snapshot ----------------------------------------------------------------------------------------- */

static void marker_snapshot_on_release(df_shared* s)
{
	df_map_marker_snapshot* snap = (df_map_marker_snapshot*)s;
	df_array_free(&snap->cells);
	df_kd_points_free(&snap->coords);
	df_kd_tree_free(&snap->tree);
}

const df_map_marker_snapshot* df_map_marker_snapshot_retain(const df_map_marker_snapshot* s)
{
	return (const df_map_marker_snapshot*)df_shared_retain(s != NULL ? &s->shared : NULL);
}

void df_map_marker_snapshot_release(const df_map_marker_snapshot* s)
{
	df_shared_release(s != NULL ? &s->shared : NULL);
}

typedef struct df_marker_accum
{
	ld_point key;
	double latitude;
	double longitude;
	int32_t count;
	uint32_t rep;
} df_marker_accum;

static uint64_t world_cell_hash(ld_point cell)
{
	return df_hash_bytes((dd_view_u8){(const uint8_t*)&cell, sizeof cell});
}

const df_map_marker_snapshot* df_map_engine_prepare_marker_snapshot(df_map_marker_view markers, int32_t zoom)
{
	df_map_marker_snapshot* result = (df_map_marker_snapshot*)df_shared_alloc(sizeof(df_map_marker_snapshot),
	                                                                          DF_SHARED_MAP_MARKER_SNAPSHOT,
	                                                                          marker_snapshot_on_release);
	if (result == NULL)
	{
		return NULL;
	}

	result->zoom = zoom;
	df_array_init(&result->cells, sizeof(df_map_marker_cell));
	df_kd_points_init(&result->coords);
	df_kd_tree_init(&result->tree);

	df_array accum_list;
	df_array_init(&accum_list, sizeof(df_marker_accum));
	df_hash accum_map;
	df_hash_init(&accum_map);

	for (uint32_t i = 0; i < (uint32_t)markers.len; ++i)
	{
		const df_map_marker m = markers.p[i];
		if (!df_gps_is_valid(m.coordinate) || m.count == 0)
		{
			continue;
		}
		const ld_point world_cell = df_map_marker_world_cell(m.coordinate, zoom, DF_MAP_CLUSTER_CELL_PX);
		const uint64_t h = world_cell_hash(world_cell);
		uint64_t idx = 0;
		df_marker_accum* acc = NULL;

		if (df_hash_get(&accum_map, h, &idx) && idx < accum_list.count)
		{
			df_marker_accum* candidate = (df_marker_accum*)df_array_at(&accum_list, (size_t)idx);
			if (candidate->key.x == world_cell.x && candidate->key.y == world_cell.y)
			{
				acc = candidate;
			}
		}

		if (acc == NULL)
		{
			for (size_t j = 0; j < accum_list.count; ++j)
			{
				df_marker_accum* candidate = (df_marker_accum*)df_array_at(&accum_list, j);
				if (candidate->key.x == world_cell.x && candidate->key.y == world_cell.y)
				{
					acc = candidate;
					break;
				}
			}
		}

		if (acc == NULL)
		{
			acc = (df_marker_accum*)df_array_push(&accum_list);
			if (acc == NULL)
			{
				continue;
			}
			acc->key = world_cell;
			acc->rep = UINT32_MAX;
			(void)df_hash_put(&accum_map, h, (uint64_t)(accum_list.count - 1));
		}

		acc->latitude += m.coordinate.latitude * (double)m.count;
		acc->longitude += m.coordinate.longitude * (double)m.count;
		acc->count += (int32_t)m.count;
		if (i < acc->rep)
		{
			acc->rep = i;
		}
	}

	df_hash_free(&accum_map);

	if (df_array_reserve(&result->cells, accum_list.count) == DD_OK &&
	    df_kd_points_reserve(&result->coords, accum_list.count) == DD_OK)
	{
		for (size_t i = 0; i < accum_list.count; ++i)
		{
			const df_marker_accum* acc = (const df_marker_accum*)df_array_at(&accum_list, i);
			df_map_marker_cell* cell = (df_map_marker_cell*)df_array_push(&result->cells);
			if (cell != NULL)
			{
				cell->coordinate = df_gps_make(acc->latitude / (double)acc->count, acc->longitude / (double)acc->count);
				cell->count = acc->count;
				cell->rep_index = acc->rep;
				(void)df_kd_points_push(&result->coords, (float)cell->coordinate.longitude,
				                        (float)cell->coordinate.latitude, (uint32_t)i, 0, 0, 0.0f);
			}
		}
	}

	df_array_free(&accum_list);
	result->has_markers = result->cells.count > 0;

	if (result->has_markers)
	{
		(void)df_kd_tree_build(&result->tree, &result->coords);
	}

	return result;
}

/* ---- Flat map engine ----------------------------------------------------------------------------------------- */

static int32_t cluster_radius(int32_t count)
{
	const int32_t r = 10 + (int32_t)(3.0 * log2((double)df_max_i32(1, count) + 1.0));
	return df_min_i32(r, 28);
}

static ld_point screen_from_gps(const df_map_engine* self, df_gps g, ld_size extent)
{
	const ld_point total_offset = {self->scroll_offset.x + self->temp_drag_offset.x,
	                               self->scroll_offset.y + self->temp_drag_offset.y};
	const double dx = (df_lon_to_tile_x(g.longitude, self->zoom) -
	                   df_lon_to_tile_x(self->location.longitude, self->zoom)) *
	                  (double)DF_TILE_SIZE;
	const double dy = (df_lat_to_tile_y(g.latitude, self->zoom) -
	                   df_lat_to_tile_y(self->location.latitude, self->zoom)) *
	                  (double)DF_TILE_SIZE;

	ld_point pt;
	pt.x = (int32_t)lround((double)extent.width / 2.0 + dx + (double)total_offset.x);
	pt.y = (int32_t)lround((double)extent.height / 2.0 + dy + (double)total_offset.y);
	return pt;
}

static df_gps gps_from_screen(const df_map_engine* self, ld_point p, ld_size extent)
{
	const ld_point total_offset = {self->scroll_offset.x + self->temp_drag_offset.x,
	                               self->scroll_offset.y + self->temp_drag_offset.y};
	const double tile_x = df_lon_to_tile_x(self->location.longitude, self->zoom) +
	                      ((double)p.x - (double)extent.width / 2.0 - (double)total_offset.x) / (double)DF_TILE_SIZE;
	const double tile_y = df_lat_to_tile_y(self->location.latitude, self->zoom) +
	                      ((double)p.y - (double)extent.height / 2.0 - (double)total_offset.y) / (double)DF_TILE_SIZE;

	const double scale = ldexp(1.0, self->zoom);
	const double lon = tile_x / scale * 360.0 - 180.0;
	const double n = DF_MAP_PI - 2.0 * DF_MAP_PI * tile_y / scale;
	const double lat = 180.0 / DF_MAP_PI * atan(0.5 * (exp(n) - exp(-n)));

	return df_gps_make(lat, lon);
}

static void map_clear_texture_cache(df_map_engine* self, draw_textures* textures)
{
	if (textures != NULL)
	{
		for (size_t i = 0; i < self->texture_cache.count; ++i)
		{
			const df_map_texture_entry* e = (const df_map_texture_entry*)df_array_at(&self->texture_cache, i);
			draw_textures_remove(textures, e->tex);
		}
	}
	df_array_clear(&self->texture_cache);
	df_hash_clear(&self->texture_index);
}

static draw_texture_ref map_find_texture(const df_map_engine* self, df_map_tile_id coord)
{
	uint64_t idx = 0;
	if (df_hash_get(&self->texture_index, df_map_tile_id_hash(coord), &idx) && idx < self->texture_cache.count)
	{
		const df_map_texture_entry* e = (const df_map_texture_entry*)df_array_at(&self->texture_cache, (size_t)idx);
		if (df_map_tile_id_eq(e->coord, coord))
		{
			return e->tex;
		}
	}
	for (size_t i = 0; i < self->texture_cache.count; ++i)
	{
		const df_map_texture_entry* e = (const df_map_texture_entry*)df_array_at(&self->texture_cache, i);
		if (df_map_tile_id_eq(e->coord, coord))
		{
			return e->tex;
		}
	}
	draw_texture_ref empty = {0, 0};
	return empty;
}

static void map_fetch_tiles(df_map_engine* self, ld_rect bounds, ld_point scroll_offset, draw_textures* textures)
{
	df_array tiles;
	df_array_init(&tiles, sizeof(df_map_tile));
	(void)df_get_tiles_for_view(bounds, scroll_offset, self->location, self->zoom, &tiles);

	const ld_point centre = {(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2};

	df_array keyed;
	df_array_init(&keyed, sizeof(df_tile_order_item));
	if (df_array_reserve(&keyed, tiles.count) == DD_OK)
	{
		for (size_t i = 0; i < tiles.count; ++i)
		{
			const df_map_tile* t = (const df_map_tile*)df_array_at(&tiles, i);
			const double dx = (double)(t->screen_pos.x + DF_TILE_SIZE / 2 - centre.x);
			const double dy = (double)(t->screen_pos.y + DF_TILE_SIZE / 2 - centre.y);
			df_tile_order_item* item = (df_tile_order_item*)df_array_push(&keyed);
			if (item != NULL)
			{
				item->dist2 = dx * dx + dy * dy;
				item->id = t->coord;
			}
		}
		(void)df_array_sort(&keyed, tile_order_cmp, NULL);
	}

	df_array visible;
	df_array_init(&visible, sizeof(df_map_tile_id));
	if (df_array_reserve(&visible, keyed.count) == DD_OK)
	{
		for (size_t i = 0; i < keyed.count; ++i)
		{
			const df_tile_order_item* item = (const df_tile_order_item*)df_array_at(&keyed, i);
			df_map_tile_id* dst = (df_map_tile_id*)df_array_push(&visible);
			if (dst != NULL)
			{
				*dst = item->id;
			}
		}
	}

	/* Eagerly release textures for tiles that scrolled out of view. */
	size_t i = 0;
	bool removed_any = false;
	while (i < self->texture_cache.count)
	{
		const df_map_texture_entry* e = (const df_map_texture_entry*)df_array_at(&self->texture_cache, i);
		bool still_visible = false;
		for (size_t j = 0; j < visible.count; ++j)
		{
			const df_map_tile_id* v = (const df_map_tile_id*)df_array_at(&visible, j);
			if (df_map_tile_id_eq(e->coord, *v))
			{
				still_visible = true;
				break;
			}
		}
		if (still_visible)
		{
			++i;
		}
		else
		{
			if (textures != NULL)
			{
				draw_textures_remove(textures, e->tex);
			}
			df_array_remove(&self->texture_cache, i);
			removed_any = true;
		}
	}
	if (removed_any)
	{
		df_hash_clear(&self->texture_index);
		for (size_t j = 0; j < self->texture_cache.count; ++j)
		{
			const df_map_texture_entry* e = (const df_map_texture_entry*)df_array_at(&self->texture_cache, j);
			(void)df_hash_put(&self->texture_index, df_map_tile_id_hash(e->coord), (uint64_t)j);
		}
	}

	df_map_tile_cache_show(&self->tiles, (df_map_tile_id_view){(const df_map_tile_id*)visible.p, visible.count});

	df_array_free(&visible);
	df_array_free(&keyed);
	df_array_free(&tiles);
}

static void map_recompute_clusters(df_map_engine* self, ld_size extent)
{
	df_array_clear(&self->clusters);
	self->last_cluster_work = 0;

	if (self->markers == NULL || !self->markers->has_markers || ld_size_is_empty(extent) ||
	    df_kd_tree_is_empty(&self->markers->tree))
	{
		return;
	}

	const int32_t cell = DF_MAP_CLUSTER_CELL_PX;
	const df_gps tl = gps_from_screen(self, (ld_point){-cell, -cell}, extent);
	const df_gps br = gps_from_screen(self, (ld_point){extent.width + cell, extent.height + cell}, extent);

	const float xmin = (float)(tl.longitude < br.longitude ? tl.longitude : br.longitude);
	const float xmax = (float)(tl.longitude > br.longitude ? tl.longitude : br.longitude);
	const float ymin = (float)(tl.latitude < br.latitude ? tl.latitude : br.latitude);
	const float ymax = (float)(tl.latitude > br.latitude ? tl.latitude : br.latitude);

	df_array found;
	df_array_init(&found, sizeof(df_kd_coordinates));
	(void)df_kd_tree_find_in_bounds(&self->markers->tree, &self->markers->coords, xmin, ymin, xmax, ymax, &found);
	self->last_cluster_work = found.count;
	(void)df_array_reserve(&self->clusters, found.count);

	for (size_t i = 0; i < found.count; ++i)
	{
		const df_kd_coordinates* fc = (const df_kd_coordinates*)df_array_at(&found, i);
		if (fc->offset >= self->markers->cells.count)
		{
			continue;
		}
		const df_map_marker_cell* marker_cell = (const df_map_marker_cell*)df_array_at(&self->markers->cells,
		                                                                               fc->offset);
		const ld_point screen_pos = screen_from_gps(self, marker_cell->coordinate, extent);

		if (screen_pos.x < -cell || screen_pos.y < -cell || screen_pos.x > extent.width + cell ||
		    screen_pos.y > extent.height + cell)
		{
			continue;
		}

		df_map_cluster* mc = (df_map_cluster*)df_array_push(&self->clusters);
		if (mc != NULL)
		{
			mc->screen_pos = screen_pos;
			mc->count = marker_cell->count;
			mc->rep_index = marker_cell->rep_index;
		}
	}

	df_array_free(&found);
}

static void map_update_clusters_if_needed(df_map_engine* self, ld_size extent)
{
	if (!self->clusters_dirty && self->cluster_extent.width == extent.width &&
	    self->cluster_extent.height == extent.height)
	{
		return;
	}
	self->clusters_dirty = false;
	self->cluster_extent = extent;
	map_recompute_clusters(self, extent);
}

static void map_render_markers(const df_map_engine* self, const ui_paint_event* p)
{
	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	const draw_font font = map_make_font(p->text, 12.0f, 600, s);
	const draw_color halo_clr = {1.0f, 1.0f, 1.0f, 0.35f};
	const draw_color fill_clr = draw_color_with_alpha(draw_color_from_color32(UINT32_C(0xFFCC6600)), 0.55f);
	const draw_color text_clr = {1.0f, 1.0f, 1.0f, 0.9f};

	for (size_t i = 0; i < self->clusters.count; ++i)
	{
		const df_map_cluster* c = (const df_map_cluster*)df_array_at(&self->clusters, i);
		const int32_t r = cluster_radius(c->count);
		const ld_rect px_halo = map_px_rect(p, c->screen_pos.x - r - 1, c->screen_pos.y - r - 1, (r + 1) * 2,
		                                    (r + 1) * 2);
		const ld_rect px_r = map_px_rect(p, c->screen_pos.x - r, c->screen_pos.y - r, r * 2, r * 2);

		const int32_t px_rad = (int32_t)lround((double)((float)r * s));
		draw_list_fill_rounded_rect(p->rec, px_halo, px_rad + 1, halo_clr);
		draw_list_fill_rounded_rect(p->rec, px_r, px_rad, fill_clr);

		if (c->count > 1 && font != 0 && p->text != NULL && p->scratch != NULL)
		{
			char num_buf[24];
			const int n = snprintf(num_buf, sizeof num_buf, "%d", c->count);
			if (n > 0)
			{
				const dd_string txt = dd_string_make((const uint8_t*)num_buf, (size_t)n);
				const draw_text_layout* layout = NULL;
				const int32_t w = px_r.right - px_r.left;
				if (draw_text_layout_build(p->text, p->scratch, font, DRAW_TEXT_SINGLE_LINE_CENTRE, txt, w, 0,
				                           &layout) == DD_OK &&
				    layout != NULL)
				{
					ld_point origin;
					origin.x = px_r.left;
					origin.y = px_r.top + ((px_r.bottom - px_r.top) - layout->extent.height) / 2;
					draw_list_text(p->rec, layout, origin, text_clr, (draw_highlight_view){NULL, 0});
				}
			}
		}
	}
}

static void map_render_crosshair(const ui_paint_event* p, ld_size extent)
{
	const int32_t cx = extent.width / 2;
	const int32_t cy = extent.height / 2;
	const int32_t arm = 48;
	const int32_t line_width = 3;
	const int32_t half = line_width / 2;

	const draw_color crosshair_color = draw_color_with_alpha(draw_color_from_color32(UINT32_C(0xFF1166CC)), 0.6f);
	const draw_color outline_color = {1.0f, 1.0f, 1.0f, 0.35f};

	const ld_rect h_outline = map_px_rect(p, cx - arm, cy - half - 1, arm * 2, line_width + 2);
	const ld_rect h_bar = map_px_rect(p, cx - arm, cy - half, arm * 2, line_width);
	draw_list_fill_rect(p->rec, h_outline, outline_color);
	draw_list_fill_rect(p->rec, h_bar, crosshair_color);

	const ld_rect v_outline = map_px_rect(p, cx - half - 1, cy - arm, line_width + 2, arm * 2);
	const ld_rect v_bar = map_px_rect(p, cx - half, cy - arm, line_width, arm * 2);
	draw_list_fill_rect(p->rec, v_outline, outline_color);
	draw_list_fill_rect(p->rec, v_bar, crosshair_color);
}

void df_map_engine_init(df_map_engine* self, df_map_tile_invalidate_fn* invalidate, void* ctx)
{
	memset(self, 0, sizeof *self);
	self->invalidate = invalidate;
	self->invalidate_ctx = ctx;
	self->zoom = DF_MAP_DEFAULT_ZOOM;
	self->location = df_gps_empty();
	self->crosshair = true;
	df_map_tile_cache_init(&self->tiles, invalidate, ctx, DF_MAP_TILE_DEFAULT_CAPACITY);
	df_array_init(&self->texture_cache, sizeof(df_map_texture_entry));
	df_hash_init(&self->texture_index);
	df_array_init(&self->clusters, sizeof(df_map_cluster));
}

void df_map_engine_free(df_map_engine* self, draw_textures* textures)
{
	map_clear_texture_cache(self, textures);
	df_array_free(&self->texture_cache);
	df_hash_free(&self->texture_index);
	df_map_tile_cache_free(&self->tiles);
	df_map_marker_snapshot_release(self->markers);
	self->markers = NULL;
	df_array_free(&self->clusters);
}

void df_map_engine_show_crosshair(df_map_engine* self, bool show)
{
	if (self->crosshair != show)
	{
		self->crosshair = show;
		if (self->invalidate != NULL)
		{
			self->invalidate(self->invalidate_ctx);
		}
	}
}

void df_map_engine_set_location(df_map_engine* self, df_gps loc, ld_rect bounds, draw_textures* textures)
{
	if (!df_gps_equal(self->location, loc))
	{
		self->location = loc;
		self->scroll_offset = (ld_point){0, 0};
		map_clear_texture_cache(self, textures);
		self->clusters_dirty = true;
		map_fetch_tiles(self, bounds, self->scroll_offset, textures);
		if (self->invalidate != NULL)
		{
			self->invalidate(self->invalidate_ctx);
		}
	}
}

df_gps df_map_engine_calc_center_gps(const df_map_engine* self)
{
	const ld_point total_offset = {self->scroll_offset.x + self->temp_drag_offset.x,
	                               self->scroll_offset.y + self->temp_drag_offset.y};

	const double center_tile_x_f = df_lon_to_tile_x(self->location.longitude, self->zoom);
	const double center_tile_y_f = df_lat_to_tile_y(self->location.latitude, self->zoom);

	const double tile_offset_x = -(double)total_offset.x / (double)DF_TILE_SIZE;
	const double tile_offset_y = -(double)total_offset.y / (double)DF_TILE_SIZE;

	const double new_center_tile_x = center_tile_x_f + tile_offset_x;
	const double new_center_tile_y = center_tile_y_f + tile_offset_y;

	const double scale = ldexp(1.0, self->zoom);
	const double new_longitude = df_clamp_f64(new_center_tile_x / scale * 360.0 - 180.0, -180.0, 180.0);
	const double n = DF_MAP_PI - 2.0 * DF_MAP_PI * new_center_tile_y / scale;
	const double new_latitude = df_clamp_f64(180.0 / DF_MAP_PI * atan(0.5 * (exp(n) - exp(-n))), -85.0, 85.0);

	return df_gps_make(new_latitude, new_longitude);
}

void df_map_engine_render(df_map_engine* self, const ui_paint_event* p, draw_textures* textures, ld_size extent)
{
	if (p == NULL || p->rec == NULL)
	{
		return;
	}

	const draw_color bg = {0.12f, 0.13f, 0.15f, 1.0f};
	draw_list_clear(p->rec, p->pixels, bg);

	const ld_rect map_bounds = {0, 0, extent.width, extent.height};
	const ld_point total_offset = {self->scroll_offset.x + self->temp_drag_offset.x,
	                               self->scroll_offset.y + self->temp_drag_offset.y};

	df_array tiles;
	df_array_init(&tiles, sizeof(df_map_tile));
	(void)df_get_tiles_for_view(map_bounds, total_offset, self->location, self->zoom, &tiles);

	const draw_color placeholder = {0.5f, 0.5f, 0.5f, 0.5f};

	for (size_t i = 0; i < tiles.count; ++i)
	{
		const df_map_tile* tile = (const df_map_tile*)df_array_at(&tiles, i);
		const ld_rect px_tile = map_px_rect(p, tile->screen_pos.x, tile->screen_pos.y, DF_TILE_SIZE, DF_TILE_SIZE);

		draw_texture_ref tex = map_find_texture(self, tile->coord);
		if (tex.generation != 0)
		{
			draw_list_image(p->rec, tex, px_tile, (ld_rect){0, 0, 0, 0}, 0, 1.0f, DRAW_SAMPLER_BILINEAR);
			continue;
		}

		bool drawn = false;
		if (textures != NULL)
		{
			const df_image* surf = df_map_tile_cache_surface(&self->tiles, tile->coord);
			if (surf != NULL)
			{
				if (draw_textures_put(textures, df_image_view(surf), &tex) == DD_OK && tex.generation != 0)
				{
					df_map_texture_entry* entry = (df_map_texture_entry*)df_array_push(&self->texture_cache);
					if (entry != NULL)
					{
						entry->coord = tile->coord;
						entry->tex = tex;
						(void)df_hash_put(&self->texture_index, df_map_tile_id_hash(tile->coord),
						                  (uint64_t)(self->texture_cache.count - 1));
					}
					draw_list_image(p->rec, tex, px_tile, (ld_rect){0, 0, 0, 0}, 0, 1.0f, DRAW_SAMPLER_BILINEAR);
					drawn = true;
				}
				df_image_release(surf);
			}
		}

		if (!drawn)
		{
			const ld_rect px_inner = map_px_rect(p, tile->screen_pos.x + 1, tile->screen_pos.y + 1, DF_TILE_SIZE - 2,
			                                     DF_TILE_SIZE - 2);
			draw_list_fill_rect(p->rec, px_inner, placeholder);
		}
	}

	df_array_free(&tiles);

	map_update_clusters_if_needed(self, extent);
	map_render_markers(self, p);
	if (self->crosshair)
	{
		map_render_crosshair(p, extent);
	}
	df_draw_map_attribution(p, map_bounds);
}

bool df_map_engine_zoom(df_map_engine* self, int32_t delta, ld_rect bounds, draw_textures* textures)
{
	const int32_t zoom_change = delta > 0 ? 1 : -1;
	const int32_t new_zoom = self->zoom + zoom_change;

	if (new_zoom >= DF_MAP_MIN_ZOOM && new_zoom <= DF_MAP_MAX_ZOOM)
	{
		self->zoom = new_zoom;
		map_clear_texture_cache(self, textures);
		self->scroll_offset = (ld_point){0, 0};
		self->clusters_dirty = true;
		map_fetch_tiles(self, bounds, self->scroll_offset, textures);
		if (self->invalidate != NULL)
		{
			self->invalidate(self->invalidate_ctx);
		}
		return true;
	}

	return false;
}

void df_map_engine_pan_start(df_map_engine* self)
{
	self->temp_drag_offset = (ld_point){0, 0};
}

df_gps df_map_engine_pan(df_map_engine* self, ld_point start_loc, ld_point current_loc, ld_rect bounds,
                         draw_textures* textures)
{
	self->temp_drag_offset.x = current_loc.x - start_loc.x;
	self->temp_drag_offset.y = current_loc.y - start_loc.y;
	self->clusters_dirty = true;

	ld_rect inflated = bounds;
	inflated.left -= DF_TILE_SIZE;
	inflated.top -= DF_TILE_SIZE;
	inflated.right += DF_TILE_SIZE;
	inflated.bottom += DF_TILE_SIZE;

	const ld_point total = {self->scroll_offset.x + self->temp_drag_offset.x,
	                        self->scroll_offset.y + self->temp_drag_offset.y};
	map_fetch_tiles(self, inflated, total, textures);
	if (self->invalidate != NULL)
	{
		self->invalidate(self->invalidate_ctx);
	}
	return df_map_engine_calc_center_gps(self);
}

df_gps df_map_engine_pan_end(df_map_engine* self, ld_point start_loc, ld_point final_loc, ld_rect bounds,
                             draw_textures* textures)
{
	(void)start_loc;
	(void)final_loc;
	self->scroll_offset.x += self->temp_drag_offset.x;
	self->scroll_offset.y += self->temp_drag_offset.y;
	self->temp_drag_offset = (ld_point){0, 0};

	const df_gps gps = df_map_engine_calc_center_gps(self);
	self->location = gps;
	self->scroll_offset = (ld_point){0, 0};
	map_clear_texture_cache(self, textures);
	self->clusters_dirty = true;
	map_fetch_tiles(self, bounds, self->scroll_offset, textures);
	if (self->invalidate != NULL)
	{
		self->invalidate(self->invalidate_ctx);
	}
	return gps;
}

void df_map_engine_clear_caches(df_map_engine* self, draw_textures* textures)
{
	df_map_tile_cache_clear(&self->tiles);
	map_clear_texture_cache(self, textures);
}

void df_map_engine_free_graphics_resources(df_map_engine* self, draw_textures* textures)
{
	map_clear_texture_cache(self, textures);
}

void df_map_engine_set_marker_snapshot(df_map_engine* self, const df_map_marker_snapshot* markers)
{
	df_map_marker_snapshot_release(self->markers);
	self->markers = df_map_marker_snapshot_retain(markers);
	df_array_clear(&self->clusters);
	self->clusters_dirty = true;
	if (self->invalidate != NULL)
	{
		self->invalidate(self->invalidate_ctx);
	}
}

void df_map_engine_set_markers(df_map_engine* self, df_map_marker_view markers)
{
	const df_map_marker_snapshot* snap = df_map_engine_prepare_marker_snapshot(markers, self->zoom);
	df_map_engine_set_marker_snapshot(self, snap);
	df_map_marker_snapshot_release(snap);
}

dd_status df_map_engine_visible_cluster_coordinates(df_map_engine* self, ld_size extent, df_array* out_coords)
{
	LD_CHECK(out_coords != NULL && out_coords->stride == sizeof(df_gps));
	map_update_clusters_if_needed(self, extent);

	for (size_t i = 0; i < self->clusters.count; ++i)
	{
		const df_map_cluster* cluster = (const df_map_cluster*)df_array_at(&self->clusters, i);
		if (cluster->screen_pos.x >= 0 && cluster->screen_pos.y >= 0 && cluster->screen_pos.x < extent.width &&
		    cluster->screen_pos.y < extent.height)
		{
			df_gps* dst = (df_gps*)df_array_push(out_coords);
			if (dst == NULL)
			{
				return DD_NO_MEMORY;
			}
			*dst = gps_from_screen(self, cluster->screen_pos, extent);
		}
	}
	return DD_OK;
}

df_gps df_map_engine_gps_at_screen(const df_map_engine* self, ld_point p, ld_size extent)
{
	return gps_from_screen(self, p, extent);
}

int32_t df_map_engine_hit_test_marker(const df_map_engine* self, ld_point loc, ld_size extent, ld_point* anchor_out,
                                      int32_t* count_out)
{
	(void)extent;
	for (size_t i = self->clusters.count; i > 0; --i)
	{
		const df_map_cluster* c = (const df_map_cluster*)df_array_at(&self->clusters, i - 1);
		const int32_t r = cluster_radius(c->count);
		const int32_t dx = loc.x - c->screen_pos.x;
		const int32_t dy = loc.y - c->screen_pos.y;

		if (dx * dx + dy * dy <= r * r)
		{
			if (anchor_out != NULL)
			{
				*anchor_out = c->screen_pos;
			}
			if (count_out != NULL)
			{
				*count_out = c->count;
			}
			return (int32_t)c->rep_index;
		}
	}
	return -1;
}

void df_map_engine_fetch_tiles_for_bounds(df_map_engine* self, ld_rect bounds, draw_textures* textures)
{
	map_fetch_tiles(self, bounds, self->scroll_offset, textures);
}
