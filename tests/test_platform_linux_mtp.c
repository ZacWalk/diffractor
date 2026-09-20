// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Linux portable-device calls over a fake device and no USB: listing and naming, ids that outlast the
// port, the top folders found and walked, copies staged and renamed into place with the device's dates, a file that
// fails among several, a device that goes, cancelling in a walk and in a copy, a device another program holds, and one
// device's access serialised; and, with no device attached, the real libmtp's answer.

#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#if defined(__linux__)

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/wildcard.h"
#include "platform_devices.h"
#include "platform_linux_mtp_internal.h"

#include <libmtp.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// 2024-05-01 10:00:00 UTC, and a day later.
static const int64_t TEST_TAKEN = INT64_C(1714557600);
static const int64_t TEST_LATER = INT64_C(1714557600) + INT64_C(86400);

enum
{
	INTERNAL_STORAGE = 65537u,
	CARD_STORAGE = 131073u
};

static const char PIXEL_ID[] = "mtp:18d1:4ee1:2A1B3C4D5E";

// file_attributes_t's ticks: 100 ns since 1601 UTC.
static uint64_t ticks_from_unix(int64_t seconds)
{
	return (uint64_t)(seconds + INT64_C(11644473600)) * UINT64_C(10000000);
}

static bool path_exists_now(dd_string path)
{
	sys_file_info fi;
	return sys_path_info(path, &fi, NULL) == DD_OK;
}

static dd_string combine_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

typedef struct fake_object
{
	df_mtp_object object;
	uint32_t storage;
	uint32_t parent;
	dd_string content;
	// How reading it goes wrong, once the first of its bytes are written.
	df_mtp_error read_error;
} fake_object;

static fake_object make_folder(uint32_t id, uint32_t storage, uint32_t parent, const char* name)
{
	fake_object f = {0};
	f.object.id = id;
	f.object.name = df_intern(dd_string_cstr(name));
	f.object.is_folder = true;
	f.storage = storage;
	f.parent = parent;
	f.read_error = DF_MTP_ERROR_NONE;
	return f;
}

static fake_object make_file(uint32_t id, uint32_t storage, uint32_t parent, const char* name, const char* content,
                             int64_t modified)
{
	fake_object f = {0};
	f.object.id = id;
	f.object.name = df_intern(dd_string_cstr(name));
	f.object.is_folder = false;
	f.content = df_intern(dd_string_cstr(content));
	f.object.size = f.content.len;
	f.object.modified = modified;
	f.storage = storage;
	f.parent = parent;
	f.read_error = DF_MTP_ERROR_NONE;
	return f;
}

typedef struct fake_phone
{
	df_mtp_raw_device raw;
	dd_string friendly_name;
	dd_string manufacturer;
	dd_string model;
	dd_string serial;
	df_array storages; /* df_mtp_storage */
	df_array objects;  /* fake_object */
	bool has_will_not_open;
	df_mtp_open_failure will_not_open;
} fake_phone;

static void fake_phone_init(fake_phone* p)
{
	memset(p, 0, sizeof *p);
	df_array_init(&p->storages, sizeof(df_mtp_storage));
	df_array_init(&p->objects, sizeof(fake_object));
}

static void fake_phone_free(fake_phone* p)
{
	df_array_free(&p->storages);
	df_array_free(&p->objects);
}

static void push_storage(fake_phone* p, uint32_t id, const char* name)
{
	df_mtp_storage* s = (df_mtp_storage*)df_array_push(&p->storages);
	if (s != NULL)
	{
		s->id = id;
		s->name = df_intern(dd_string_cstr(name));
	}
}

static void push_object(fake_phone* p, fake_object obj)
{
	fake_object* slot = (fake_object*)df_array_push(&p->objects);
	if (slot != NULL)
	{
		*slot = obj;
	}
}

// A phone with an internal storage and a card: the camera's folders, a pictures folder, and folders that are not
// for an import to walk.
static fake_phone make_pixel(void)
{
	fake_phone phone;
	fake_phone_init(&phone);
	phone.raw.vendor_id = 0x18d1;
	phone.raw.product_id = 0x4ee1;
	phone.raw.location = (df_mtp_location){1, 4};
	phone.raw.vendor = df_intern(df_cs("Google Inc (for LG Electronics/Samsung)"));
	phone.raw.product = df_intern(df_cs("Nexus/Pixel (MTP)"));
	phone.friendly_name = df_intern(df_cs("Pixel 7"));
	phone.manufacturer = df_intern(df_cs("Google"));
	phone.model = df_intern(df_cs("Pixel 7"));
	phone.serial = df_intern(df_cs("2A1B3C4D5E"));

	push_storage(&phone, INTERNAL_STORAGE, "Internal shared storage");
	push_storage(&phone, CARD_STORAGE, "SD card");

	push_object(&phone, make_folder(1, INTERNAL_STORAGE, DF_MTP_ROOT_FOLDER, "DCIM"));
	push_object(&phone, make_folder(2, INTERNAL_STORAGE, 1, "Camera"));
	push_object(&phone, make_file(3, INTERNAL_STORAGE, 2, "IMG_0001.jpg", "first photo", TEST_TAKEN));
	push_object(&phone, make_file(4, INTERNAL_STORAGE, 2, "IMG_0002.jpg", "second photo", TEST_LATER));
	push_object(&phone, make_file(5, INTERNAL_STORAGE, 2, "VID_0003.mp4", "a video", 0));
	push_object(&phone, make_folder(6, INTERNAL_STORAGE, 1, ".thumbnails"));
	push_object(&phone, make_file(7, INTERNAL_STORAGE, 6, "1234.jpg", "thumb", TEST_TAKEN));
	push_object(&phone, make_folder(8, INTERNAL_STORAGE, DF_MTP_ROOT_FOLDER, "Pictures"));
	push_object(&phone, make_folder(9, INTERNAL_STORAGE, 8, "Screenshots"));
	push_object(&phone, make_file(10, INTERNAL_STORAGE, 9, "shot.png", "screen", TEST_TAKEN));
	push_object(&phone, make_file(11, INTERNAL_STORAGE, 9, "", "nameless", TEST_TAKEN));
	push_object(&phone, make_folder(12, INTERNAL_STORAGE, DF_MTP_ROOT_FOLDER, "Download"));
	push_object(&phone, make_file(13, INTERNAL_STORAGE, 12, "invoice.pdf", "invoice", TEST_TAKEN));
	push_object(&phone, make_folder(14, INTERNAL_STORAGE, DF_MTP_ROOT_FOLDER, "Android"));
	push_object(&phone, make_folder(15, INTERNAL_STORAGE, 14, "data"));
	push_object(&phone, make_file(16, INTERNAL_STORAGE, 15, "secret.bin", "secret", TEST_TAKEN));
	push_object(&phone, make_file(17, INTERNAL_STORAGE, DF_MTP_ROOT_FOLDER, "notes.txt", "notes", TEST_TAKEN));
	push_object(&phone, make_folder(20, CARD_STORAGE, DF_MTP_ROOT_FOLDER, "dcim"));
	push_object(&phone, make_folder(21, CARD_STORAGE, 20, "100CANON"));
	push_object(&phone, make_file(22, CARD_STORAGE, 21, "IMG_9000.jpg", "card photo", TEST_TAKEN));
	push_object(&phone, make_folder(23, CARD_STORAGE, DF_MTP_ROOT_FOLDER, "Movies"));
	push_object(&phone, make_file(24, CARD_STORAGE, 23, "clip.mp4", "clip", TEST_TAKEN));
	return phone;
}

typedef struct open_now_entry
{
	df_mtp_location where;
	int32_t count;
} open_now_entry;

typedef struct listing_pair
{
	uint32_t storage_id;
	uint32_t folder_id;
} listing_pair;

typedef struct fake_backend
{
	df_mtp_backend api;
	df_array phones; /* fake_phone */

	void (*while_opening)(void* ctx);
	void* while_opening_ctx;

	void (*during_transfer)(void* ctx, const fake_object* obj);
	void* during_transfer_ctx;

	void (*after_listing)(void* ctx, size_t count);
	void* after_listing_ctx;

	df_mtp_result (*listing_failure)(void* ctx, size_t count, uint32_t storage, uint32_t folder);
	void* listing_failure_ctx;

	sys_mutex mutex;
	df_array listings;       /* listing_pair */
	df_array stages;         /* dd_string (interned) */
	df_array stages_existed; /* uint8_t */
	int32_t opens;
	int32_t most_open_at_once;
	df_array open_now; /* open_now_entry */
} fake_backend;

typedef struct fake_device_ctx
{
	fake_backend* backend;
	fake_phone* phone;
} fake_device_ctx;

static int32_t* open_now_slot(fake_backend* b, df_mtp_location where)
{
	for (size_t i = 0; i < b->open_now.count; ++i)
	{
		open_now_entry* e = (open_now_entry*)df_array_at(&b->open_now, i);
		if (df_mtp_location_eq(e->where, where))
		{
			return &e->count;
		}
	}
	open_now_entry* e = (open_now_entry*)df_array_push(&b->open_now);
	if (e == NULL)
	{
		return NULL;
	}
	e->where = where;
	e->count = 0;
	return &e->count;
}

static int32_t backend_open_devices(fake_backend* b)
{
	sys_mutex_lock_exclusive(&b->mutex);
	int32_t total = 0;
	for (size_t i = 0; i < b->open_now.count; ++i)
	{
		const open_now_entry* e = (const open_now_entry*)df_array_at(&b->open_now, i);
		total += e->count;
	}
	sys_mutex_unlock_exclusive(&b->mutex);
	return total;
}

static void fake_dev_destroy(void* ctx)
{
	fake_device_ctx* d = (fake_device_ctx*)ctx;
	sys_mutex_lock_exclusive(&d->backend->mutex);
	int32_t* slot = open_now_slot(d->backend, d->phone->raw.location);
	if (slot != NULL)
	{
		*slot -= 1;
	}
	sys_mutex_unlock_exclusive(&d->backend->mutex);
	dd_free(df_alloc(), d, sizeof *d);
}

static dd_string fake_dev_friendly_name(void* ctx)
{
	return ((const fake_device_ctx*)ctx)->phone->friendly_name;
}

static dd_string fake_dev_manufacturer(void* ctx)
{
	return ((const fake_device_ctx*)ctx)->phone->manufacturer;
}

static dd_string fake_dev_model(void* ctx)
{
	return ((const fake_device_ctx*)ctx)->phone->model;
}

static dd_string fake_dev_serial(void* ctx)
{
	return ((const fake_device_ctx*)ctx)->phone->serial;
}

static dd_status fake_dev_storages(void* ctx, df_array* out)
{
	const fake_device_ctx* d = (const fake_device_ctx*)ctx;
	return df_array_append(out, df_array_bytes(&d->phone->storages));
}

static const fake_object* fake_dev_find(const fake_device_ctx* d, uint32_t id)
{
	for (size_t i = 0; i < d->phone->objects.count; ++i)
	{
		const fake_object* cand = (const fake_object*)df_array_at(&d->phone->objects, i);
		if (cand->object.id == id)
		{
			return cand;
		}
	}
	return NULL;
}

static df_mtp_listing fake_dev_children(void* ctx, uint32_t storage_id, uint32_t folder_id)
{
	fake_device_ctx* d = (fake_device_ctx*)ctx;
	df_mtp_listing result = {0};
	df_array_init(&result.objects, sizeof(df_mtp_object));

	sys_mutex_lock_exclusive(&d->backend->mutex);
	listing_pair* lp = (listing_pair*)df_array_push(&d->backend->listings);
	if (lp != NULL)
	{
		lp->storage_id = storage_id;
		lp->folder_id = folder_id;
	}
	const size_t count = d->backend->listings.count;
	sys_mutex_unlock_exclusive(&d->backend->mutex);

	if (d->backend->listing_failure != NULL)
	{
		result.result = d->backend->listing_failure(d->backend->listing_failure_ctx, count, storage_id, folder_id);
	}

	if (df_mtp_result_ok(&result.result))
	{
		for (size_t i = 0; i < d->phone->objects.count; ++i)
		{
			const fake_object* cand = (const fake_object*)df_array_at(&d->phone->objects, i);
			if (cand->storage == storage_id && cand->parent == folder_id)
			{
				df_mtp_object* slot = (df_mtp_object*)df_array_push(&result.objects);
				if (slot != NULL)
				{
					*slot = cand->object;
				}
			}
		}
	}

	if (d->backend->after_listing != NULL)
	{
		d->backend->after_listing(d->backend->after_listing_ctx, count);
	}
	return result;
}

static df_mtp_result fake_dev_get_file(void* ctx, uint32_t object_id, dd_string path, df_mtp_cancel_fn cancel,
                                       void* cancel_ctx)
{
	fake_device_ctx* d = (fake_device_ctx*)ctx;
	df_mtp_result res = {0};

	sys_mutex_lock_exclusive(&d->backend->mutex);
	dd_string* st = (dd_string*)df_array_push(&d->backend->stages);
	if (st != NULL)
	{
		*st = df_intern(path);
	}
	uint8_t* ex = (uint8_t*)df_array_push(&d->backend->stages_existed);
	if (ex != NULL)
	{
		*ex = path_exists_now(path) ? 1 : 0;
	}
	sys_mutex_unlock_exclusive(&d->backend->mutex);

	const fake_object* object = fake_dev_find(d, object_id);
	if (object == NULL || object->object.is_folder)
	{
		res.error = DF_MTP_ERROR_REFUSED;
		df_text_copy(dd_slice_of((uint8_t*)res.detail, sizeof res.detail), df_cs("Error 2009: Invalid ObjectHandle"));
		return res;
	}

	sys_file out = {0};
	const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_ALL, 0, false};
	if (sys_file_open(path, mode, &out, NULL) != DD_OK)
	{
		res.error = DF_MTP_ERROR_LOCAL;
		df_text_copy(dd_slice_of((uint8_t*)res.detail, sizeof res.detail), df_cs("Could not open stage"));
		return res;
	}

	uint64_t off = 0;
	for (size_t at = 0; at < object->content.len; at += 4)
	{
		if (cancel != NULL && cancel(cancel_ctx))
		{
			sys_file_close(&out);
			res.error = DF_MTP_ERROR_CANCELLED;
			df_text_copy(dd_slice_of((uint8_t*)res.detail, sizeof res.detail), df_cs("Cancelled transfer"));
			return res;
		}

		const size_t piece = df_min_size(4, object->content.len - at);
		size_t done = 0;
		(void)sys_file_write_at(&out, off, dd_view_u8_make(object->content.p + at, piece), &done, NULL);
		(void)sys_file_flush(&out, NULL);
		off += piece;

		if (at == 0 && d->backend->during_transfer != NULL)
		{
			d->backend->during_transfer(d->backend->during_transfer_ctx, object);
		}

		if (object->read_error == DF_MTP_ERROR_REFUSED)
		{
			sys_file_close(&out);
			res.error = DF_MTP_ERROR_REFUSED;
			df_text_copy(dd_slice_of((uint8_t*)res.detail, sizeof res.detail), df_cs("Error 200f: Access Denied"));
			return res;
		}
		if (object->read_error == DF_MTP_ERROR_LOST)
		{
			sys_file_close(&out);
			res.error = DF_MTP_ERROR_LOST;
			df_text_copy(dd_slice_of((uint8_t*)res.detail, sizeof res.detail), df_cs("Error 02ff: PTP I/O error"));
			return res;
		}
		if (object->read_error == DF_MTP_ERROR_LOCAL)
		{
			sys_file_close(&out);
			res.error = DF_MTP_ERROR_LOCAL;
			df_text_copy(dd_slice_of((uint8_t*)res.detail, sizeof res.detail), df_cs("Cancelled transfer"));
			return res;
		}
	}

	sys_file_close(&out);
	return res;
}

static const df_mtp_device_vtable fake_device_vt = {
	fake_dev_destroy, fake_dev_friendly_name, fake_dev_manufacturer, fake_dev_model,
	fake_dev_serial,  fake_dev_storages,      fake_dev_children,     fake_dev_get_file,
};

static dd_status fake_backend_detect(void* ctx, df_array* out)
{
	const fake_backend* b = (const fake_backend*)ctx;
	for (size_t i = 0; i < b->phones.count; ++i)
	{
		const fake_phone* p = (const fake_phone*)df_array_at(&b->phones, i);
		df_mtp_raw_device* slot = (df_mtp_raw_device*)df_array_push(out);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = p->raw;
	}
	return DD_OK;
}

static df_mtp_open_result fake_backend_open(void* ctx, const df_mtp_raw_device* raw)
{
	fake_backend* b = (fake_backend*)ctx;
	df_mtp_open_result res = {0};
	fake_phone* found = NULL;

	for (size_t i = 0; i < b->phones.count; ++i)
	{
		fake_phone* cand = (fake_phone*)df_array_at(&b->phones, i);
		if (df_mtp_location_eq(cand->raw.location, raw->location))
		{
			found = cand;
			break;
		}
	}

	if (found == NULL)
	{
		res.failure = DF_MTP_OPEN_GONE;
		return res;
	}
	if (found->has_will_not_open)
	{
		res.failure = found->will_not_open;
		return res;
	}

	sys_mutex_lock_exclusive(&b->mutex);
	b->opens += 1;
	int32_t* slot = open_now_slot(b, raw->location);
	if (slot != NULL)
	{
		*slot += 1;
		if (*slot > b->most_open_at_once)
		{
			b->most_open_at_once = *slot;
		}
	}
	sys_mutex_unlock_exclusive(&b->mutex);

	if (b->while_opening != NULL)
	{
		b->while_opening(b->while_opening_ctx);
	}

	fake_device_ctx* dev_ctx = (fake_device_ctx*)dd_alloc(df_alloc(), sizeof *dev_ctx);
	if (dev_ctx == NULL)
	{
		res.failure = DF_MTP_OPEN_BUSY;
		return res;
	}
	dev_ctx->backend = b;
	dev_ctx->phone = found;
	res.device.vt = &fake_device_vt;
	res.device.ctx = dev_ctx;
	res.failure = DF_MTP_OPEN_BUSY;
	return res;
}

static const df_mtp_backend_vtable fake_backend_vt = {
	fake_backend_detect,
	fake_backend_open,
};

static void fake_backend_init(fake_backend* b)
{
	memset(b, 0, sizeof *b);
	b->api.vt = &fake_backend_vt;
	b->api.ctx = b;
	df_array_init(&b->phones, sizeof(fake_phone));
	df_array_init(&b->listings, sizeof(listing_pair));
	df_array_init(&b->stages, sizeof(dd_string));
	df_array_init(&b->stages_existed, sizeof(uint8_t));
	df_array_init(&b->open_now, sizeof(open_now_entry));
	df_mtp_test_set_backend(&b->api);
}

static void fake_backend_free(fake_backend* b)
{
	df_mtp_test_set_backend(NULL);
	for (size_t i = 0; i < b->phones.count; ++i)
	{
		fake_phone_free((fake_phone*)df_array_at(&b->phones, i));
	}
	df_array_free(&b->phones);
	df_array_free(&b->listings);
	df_array_free(&b->stages);
	df_array_free(&b->stages_existed);
	df_array_free(&b->open_now);
}

static void backend_add_phone(fake_backend* b, fake_phone phone)
{
	fake_phone* slot = (fake_phone*)df_array_push(&b->phones);
	if (slot != NULL)
	{
		*slot = phone;
	}
	else
	{
		fake_phone_free(&phone);
	}
}

static const dd_string CAMERA_FOLDERS_ARR[] = {
	DD_STR("DCIM"),
	DD_STR("Pictures"),
	DD_STR("Movies"),
};

static dd_view_string camera_folders_view(void)
{
	return (dd_view_string){CAMERA_FOLDERS_ARR, sizeof CAMERA_FOLDERS_ARR / sizeof CAMERA_FOLDERS_ARR[0]};
}

static const df_portable_file* file_named(const df_array* files, const char* name)
{
	const dd_string target = dd_string_cstr(name);
	for (size_t i = 0; i < files->count; ++i)
	{
		const df_portable_file* f = (const df_portable_file*)df_array_at(files, i);
		if (dd_string_eq(f->name, target))
		{
			return f;
		}
	}
	return NULL;
}

static int32_t cmp_i32(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const int32_t va = *(const int32_t*)a;
	const int32_t vb = *(const int32_t*)b;
	return va < vb ? -1 : (va > vb ? 1 : 0);
}

static int32_t cmp_dd_string(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const dd_string sa = *(const dd_string*)a;
	const dd_string sb = *(const dd_string*)b;
	const size_t n = sa.len < sb.len ? sa.len : sb.len;
	const int r = n > 0 ? memcmp(sa.p, sb.p, n) : 0;
	if (r != 0)
	{
		return (int32_t)r;
	}
	return sa.len < sb.len ? -1 : (sa.len > sb.len ? 1 : 0);
}

// The ids of the files, in order of id and joined by ",".
static dd_string ids_of(const df_array* files, dd_slice_u8 out)
{
	df_array ids;
	df_array_init(&ids, sizeof(int32_t));
	for (size_t i = 0; i < files->count; ++i)
	{
		const df_portable_file* f = (const df_portable_file*)df_array_at(files, i);
		char id_c[32];
		df_text_copy(dd_slice_of((uint8_t*)id_c, sizeof id_c), f->id);
		int32_t* slot = (int32_t*)df_array_push(&ids);
		if (slot != NULL)
		{
			*slot = (int32_t)atoi(id_c);
		}
	}
	(void)df_array_sort(&ids, cmp_i32, NULL);

	if (out.len > 0)
	{
		out.p[0] = '\0';
	}
	for (size_t i = 0; i < ids.count; ++i)
	{
		char num[32];
		(void)snprintf(num, sizeof num, "%s%d", i == 0 ? "" : ",", *(const int32_t*)df_array_at(&ids, i));
		df_text_append(out, dd_string_cstr(num));
	}
	df_array_free(&ids);
	return df_text_of(dd_view_u8_make(out.p, out.len));
}

static dd_string joined_sizes(const df_array* numbers, dd_slice_u8 out)
{
	if (out.len > 0)
	{
		out.p[0] = '\0';
	}
	for (size_t i = 0; i < numbers->count; ++i)
	{
		char num[32];
		(void)snprintf(num, sizeof num, "%s%zu", i == 0 ? "" : ",", *(const size_t*)df_array_at(numbers, i));
		df_text_append(out, dd_string_cstr(num));
	}
	return df_text_of(dd_view_u8_make(out.p, out.len));
}

// The names in a folder, sorted and joined by "|".
static dd_string names_in(dd_string folder, dd_slice_u8 out)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_pack pack = {dd_slice_u8_make(NULL, 0), df_alloc(), 0, 0, false};
	const dd_block* listing = NULL;
	(void)sys_listing_list(folder, true, &scratch, &pack, &listing, NULL);
	size_t count = 0;
	const sys_entry* entries = sys_listing_entries(listing, &count);

	df_array names;
	df_array_init(&names, sizeof(dd_string));
	for (size_t i = 0; i < count; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(&names);
		if (slot != NULL)
		{
			*slot = sys_listing_name(listing, &entries[i]);
		}
	}
	(void)df_array_sort(&names, cmp_dd_string, NULL);

	if (out.len > 0)
	{
		out.p[0] = '\0';
	}
	for (size_t i = 0; i < names.count; ++i)
	{
		if (i > 0)
		{
			df_text_append(out, df_cs("|"));
		}
		df_text_append(out, *(const dd_string*)df_array_at(&names, i));
	}

	df_array_free(&names);
	dd_block_free(listing, df_alloc());
	dd_arena_free(&scratch);
	return df_text_of(dd_view_u8_make(out.p, out.len));
}

static uint32_t mode_of(dd_string path)
{
	char path_c[DF_PATH_CAP];
	df_text_copy(dd_slice_of((uint8_t*)path_c, sizeof path_c), path);
	struct stat info = {0};
	return stat(path_c, &info) == 0 ? (uint32_t)(info.st_mode & 07777u) : 0u;
}

static bool says(const char* message, const char* text)
{
	return txt_contains(dd_string_cstr(message), dd_string_cstr(text));
}

static bool says_sv(dd_string message, const char* text)
{
	return txt_contains(message, dd_string_cstr(text));
}

static void record_progress(void* ctx, size_t tried)
{
	df_array* heard = (df_array*)ctx;
	size_t* slot = (size_t*)df_array_push(heard);
	if (slot != NULL)
	{
		*slot = tried;
	}
}

static void tally_lock_cb(void* ctx)
{
	sys_mutex_lock_exclusive((sys_mutex*)ctx);
}

static void tally_unlock_cb(void* ctx)
{
	sys_mutex_unlock_exclusive((sys_mutex*)ctx);
}

typedef struct held_copy
{
	sys_event started;
	sys_event release;
	sys_thread thread;
	bool thread_started;
	bool released;
	dd_string destination;
	df_portable_copy_result result;
} held_copy;

static void held_during_transfer(void* ctx, const fake_object* obj)
{
	(void)obj;
	held_copy* hc = (held_copy*)ctx;
	sys_event_set(&hc->started);
	(void)sys_event_wait(&hc->release, UINT32_MAX);
}

static void held_copy_thread(void* ctx)
{
	held_copy* hc = (held_copy*)ctx;
	const df_portable_copy item = {df_cs("3"), hc->destination, 0, 0};
	(void)df_copy_from_portable_device(df_cs(PIXEL_ID), (df_portable_copy_view){&item, 1}, &df_test_cancel,
	                                   df_test_cancel_gen, NULL, NULL, &hc->result);
}

static void held_copy_start(held_copy* hc, fake_backend* fake, dd_string destination)
{
	memset(hc, 0, sizeof *hc);
	df_portable_copy_result_init(&hc->result);
	hc->destination = destination;
	(void)sys_event_init(&hc->started, true, false, NULL);
	(void)sys_event_init(&hc->release, true, false, NULL);
	fake->during_transfer = held_during_transfer;
	fake->during_transfer_ctx = hc;
	hc->thread_started = sys_thread_start(&hc->thread, held_copy_thread, hc, NULL) == DD_OK;
}

static bool held_copy_has_device(held_copy* hc)
{
	return sys_event_wait(&hc->started, 10000) == DD_OK;
}

static void held_copy_finish(held_copy* hc)
{
	if (!hc->released)
	{
		sys_event_set(&hc->release);
		hc->released = true;
	}
	if (hc->thread_started)
	{
		sys_thread_join(&hc->thread);
		hc->thread_started = false;
	}
	sys_event_destroy(&hc->started);
	sys_event_destroy(&hc->release);
}

static void held_copy_free(held_copy* hc)
{
	held_copy_finish(hc);
	df_portable_copy_result_free(&hc->result);
}

static void should_list_devices_by_friendly_name_or_maker_and_model(dd_test* t)
{
	fake_phone samsung = make_pixel();
	samsung.raw.vendor_id = 0x04e8;
	samsung.raw.product_id = 0x6860;
	samsung.raw.location = (df_mtp_location){1, 5};
	samsung.raw.vendor = df_intern(df_cs("Samsung"));
	samsung.raw.product = df_intern(df_cs("Galaxy models (MTP)"));
	samsung.friendly_name = df_string_empty();
	samsung.manufacturer = df_intern(df_cs("Samsung"));
	samsung.model = df_intern(df_cs("Galaxy S21"));
	samsung.serial = df_intern(df_cs("S1"));

	fake_phone named_for_its_maker = make_pixel();
	named_for_its_maker.raw = samsung.raw;
	named_for_its_maker.raw.location = (df_mtp_location){1, 6};
	named_for_its_maker.friendly_name = df_string_empty();
	named_for_its_maker.manufacturer = df_intern(df_cs("Samsung"));
	named_for_its_maker.model = df_intern(df_cs("samsung Galaxy Tab"));
	named_for_its_maker.serial = df_intern(df_cs("S2"));

	fake_phone unnamed = make_pixel();
	unnamed.raw.vendor_id = 0x1234;
	unnamed.raw.product_id = 0x5678;
	unnamed.raw.location = (df_mtp_location){1, 7};
	unnamed.raw.vendor = df_intern(df_cs("Acme"));
	unnamed.raw.product = df_intern(df_cs("Camera X"));
	unnamed.friendly_name = df_string_empty();
	unnamed.manufacturer = df_string_empty();
	unnamed.model = df_string_empty();
	unnamed.serial = df_intern(df_cs("S3"));

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());
	backend_add_phone(&fake, samsung);
	backend_add_phone(&fake, named_for_its_maker);
	backend_add_phone(&fake, unnamed);

	df_array devices;
	df_array_init(&devices, sizeof(df_portable_device));
	(void)df_portable_devices(&devices);
	df_expect_i32_eq(t, 4, (int32_t)devices.count, "every device libmtp detects is listed", __FILE__, __LINE__);
	if (devices.count == 4)
	{
		const df_portable_device* d = (const df_portable_device*)devices.p;
		df_expect_text_eq(t, df_cs("Pixel 7"), d[0].name, "a device is named by its friendly name", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Samsung Galaxy S21"), d[1].name, "with none by its maker and model", __FILE__,
		                  __LINE__);
		df_expect_text_eq(t, df_cs("samsung Galaxy Tab"), d[2].name,
		                  "a model that begins with its maker is not given it twice", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Acme Camera X"), d[3].name,
		                  "a device that says nothing of itself by what libmtp knows of the model", __FILE__, __LINE__);
		df_expect_i32_eq(t, 4, fake.opens, "each device was opened to be asked", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, backend_open_devices(&fake), "and each was closed again", __FILE__, __LINE__);

		for (size_t i = 0; i < devices.count; ++i)
		{
			df_expect_text_eq(t, df_string_empty(), d[i].unavailable, "opened, so it is not unavailable", __FILE__,
			                  __LINE__);
		}
	}

	df_array_free(&devices);
	fake_backend_free(&fake);
}

static void should_give_a_device_one_id_whichever_port_it_is_in(dd_test* t)
{
	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());

	df_array first;
	df_array second;
	df_array_init(&first, sizeof(df_portable_device));
	df_array_init(&second, sizeof(df_portable_device));

	(void)df_portable_devices(&first);
	((fake_phone*)df_array_at(&fake.phones, 0))->raw.location = (df_mtp_location){3, 19};
	(void)df_portable_devices(&second);

	df_expect_i32_eq(t, 1, (int32_t)first.count, "one device is listed", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)second.count, "and again, once it is in another port", __FILE__, __LINE__);
	if (first.count == 1 && second.count == 1)
	{
		const df_portable_device* d1 = (const df_portable_device*)first.p;
		const df_portable_device* d2 = (const df_portable_device*)second.p;
		df_expect_text_eq(t, df_cs(PIXEL_ID), d1[0].id, "the id is its USB ids and serial number", __FILE__, __LINE__);
		df_expect_text_eq(t, d1[0].id, d2[0].id, "the id is the same in another port", __FILE__, __LINE__);

		// The serial number is the rest of the id, whatever is in it.
		((fake_phone*)df_array_at(&fake.phones, 0))->serial = df_intern(df_cs("AB:CD@1.2"));
		df_array odd;
		df_array_init(&odd, sizeof(df_portable_device));
		(void)df_portable_devices(&odd);
		df_expect_i32_eq(t, 1, (int32_t)odd.count, "a device with an odd serial number is listed", __FILE__, __LINE__);
		if (odd.count == 1)
		{
			const df_portable_device* do0 = (const df_portable_device*)odd.p;
			df_expect_text_eq(t, df_cs("mtp:18d1:4ee1:AB:CD@1.2"), do0->id,
			                  "its id carries the serial number whole", __FILE__, __LINE__);
			df_array files;
			df_array_init(&files, sizeof(df_portable_file));
			(void)df_portable_device_files(do0->id, camera_folders_view(), &df_test_cancel, df_test_cancel_gen, &files);
			df_expect_bool_eq(t, false, files.count == 0, "and reaches it", __FILE__, __LINE__);
			df_array_free(&files);
		}
		df_array_free(&odd);
	}

	df_array_free(&second);
	df_array_free(&first);
	fake_backend_free(&fake);
}

static void should_tell_devices_with_no_serial_number_by_where_they_are(dd_test* t)
{
	fake_phone none = make_pixel();
	none.serial = df_string_empty();

	fake_phone zeros = make_pixel();
	zeros.raw.location = (df_mtp_location){1, 9};
	zeros.serial = df_intern(df_cs("0000000000000000"));

	// Two of one model that report one serial number.
	fake_phone twin = make_pixel();
	twin.raw.location = (df_mtp_location){2, 3};

	fake_phone clone;
	fake_phone_init(&clone);
	clone.raw = twin.raw;
	clone.raw.location = (df_mtp_location){2, 4};
	clone.friendly_name = twin.friendly_name;
	clone.manufacturer = twin.manufacturer;
	clone.model = twin.model;
	clone.serial = twin.serial;
	push_storage(&clone, INTERNAL_STORAGE, "Clone");
	push_object(&clone, make_folder(1, INTERNAL_STORAGE, DF_MTP_ROOT_FOLDER, "DCIM"));
	push_object(&clone, make_file(2, INTERNAL_STORAGE, 1, "CLONE.jpg", "clone", TEST_TAKEN));

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, none);
	backend_add_phone(&fake, zeros);
	backend_add_phone(&fake, twin);
	backend_add_phone(&fake, clone);

	df_array devices;
	df_array_init(&devices, sizeof(df_portable_device));
	(void)df_portable_devices(&devices);
	df_expect_i32_eq(t, 4, (int32_t)devices.count, "all four are listed", __FILE__, __LINE__);
	if (devices.count == 4)
	{
		const df_portable_device* d = (const df_portable_device*)devices.p;
		df_expect_text_eq(t, df_cs("mtp:18d1:4ee1@1.4"), d[0].id,
		                  "a device with no serial number is named by its place", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("mtp:18d1:4ee1@1.9"), d[1].id, "a run of zeros is no serial number either", __FILE__,
		                  __LINE__);
		df_expect_text_eq(t, df_cs(PIXEL_ID), d[2].id, "the first to report a serial number is named by it",
		                  __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("mtp:18d1:4ee1@2.4"), d[3].id,
		                  "the second to report the same is told apart by its place", __FILE__, __LINE__);

		df_array files;
		df_array_init(&files, sizeof(df_portable_file));
		(void)df_portable_device_files(d[3].id, camera_folders_view(), &df_test_cancel, df_test_cancel_gen, &files);
		df_expect_i32_eq(t, 1, (int32_t)files.count, "a place names one device", __FILE__, __LINE__);
		if (files.count == 1)
		{
			const df_portable_file* f0 = (const df_portable_file*)files.p;
			df_expect_text_eq(t, df_cs("CLONE.jpg"), f0->name, "and it is that device whose file this is", __FILE__,
			                  __LINE__);
		}
		df_array_free(&files);
	}

	df_array_free(&devices);
	fake_backend_free(&fake);
}

static void should_find_only_the_device_an_id_names(dd_test* t)
{
	fake_phone second;
	fake_phone_init(&second);
	fake_phone tmp = make_pixel();
	second.raw = tmp.raw;
	second.friendly_name = tmp.friendly_name;
	second.manufacturer = tmp.manufacturer;
	second.model = tmp.model;
	fake_phone_free(&tmp);
	second.raw.location = (df_mtp_location){1, 5};
	second.serial = df_intern(df_cs("SECOND"));
	push_storage(&second, INTERNAL_STORAGE, "Phone");
	push_object(&second, make_folder(1, INTERNAL_STORAGE, DF_MTP_ROOT_FOLDER, "DCIM"));
	push_object(&second, make_file(2, INTERNAL_STORAGE, 1, "SECOND.jpg", "two", TEST_TAKEN));

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());
	backend_add_phone(&fake, second);

	df_array of_second;
	df_array_init(&of_second, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs("mtp:18d1:4ee1:SECOND"), camera_folders_view(), &df_test_cancel,
	                               df_test_cancel_gen, &of_second);
	df_expect_i32_eq(t, 1, (int32_t)of_second.count, "a serial number finds its own device", __FILE__, __LINE__);
	if (of_second.count == 1)
	{
		df_expect_text_eq(t, df_cs("Phone/DCIM"), ((const df_portable_file*)of_second.p)->folder,
		                  "its files are the second's", __FILE__, __LINE__);
	}
	df_array_free(&of_second);

	df_expect_i32_eq(t, 2, fake.opens, "the first of the model was opened to see whose it was, and the second kept",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, backend_open_devices(&fake), "and both were closed", __FILE__, __LINE__);

	df_array of_first;
	df_array_init(&of_first, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), camera_folders_view(), &df_test_cancel, df_test_cancel_gen,
	                               &of_first);
	df_expect_i32_eq(t, 7, (int32_t)of_first.count, "another serial number finds the first", __FILE__, __LINE__);
	df_array_free(&of_first);

	const int32_t opens = fake.opens;
	df_array by_place;
	df_array_init(&by_place, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs("mtp:18d1:4ee1@1.5"), camera_folders_view(), &df_test_cancel,
	                               df_test_cancel_gen, &by_place);
	df_expect_i32_eq(t, 1, (int32_t)by_place.count, "a place finds what is there", __FILE__, __LINE__);
	df_array_free(&by_place);
	df_expect_i32_eq(t, opens + 1, fake.opens, "and opens nothing else", __FILE__, __LINE__);

	df_array nobody;
	df_array_init(&nobody, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs("mtp:18d1:4ee1:NOBODY"), camera_folders_view(), &df_test_cancel,
	                               df_test_cancel_gen, &nobody);
	df_expect_bool_eq(t, true, nobody.count == 0, "a serial number no device has finds none", __FILE__, __LINE__);
	df_array_free(&nobody);

	df_array empty_place;
	df_array_init(&empty_place, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs("mtp:18d1:4ee1@7.7"), camera_folders_view(), &df_test_cancel,
	                               df_test_cancel_gen, &empty_place);
	df_expect_bool_eq(t, true, empty_place.count == 0, "nor does a place with nothing in it", __FILE__, __LINE__);
	df_array_free(&empty_place);

	// What is no id of ours is not looked for, and no device is opened for it.
	const int32_t before = fake.opens;
	const char* bad_ids[] = {
		"",           "mtp:",           "mtp:18d1",           "mtp:18d1:4ee1",   "mtp:18d1:4ee1:", "mtp:zzzz:4ee1:S",
		"mtp:18d1:4ee1@x.y", "mtp:18d1:4ee1@1", "mtp:18d1:4ee1@1.", "mtp:18d1:4ee1@.1", "18d1:4ee1:2A1B3C4D5E",
		"not-a-device",
	};

	for (size_t i = 0; i < sizeof bad_ids / sizeof bad_ids[0]; ++i)
	{
		const dd_string id = dd_string_cstr(bad_ids[i]);
		df_array f;
		df_array_init(&f, sizeof(df_portable_file));
		(void)df_portable_device_files(id, camera_folders_view(), &df_test_cancel, df_test_cancel_gen, &f);
		df_expect_bool_eq(t, true, f.count == 0, "an id that is not ours", __FILE__, __LINE__);
		df_array_free(&f);

		const df_portable_copy cp = {df_cs("3"), df_cs("/nowhere/a.jpg"), 0, 0};
		df_portable_copy_result cr;
		df_portable_copy_result_init(&cr);
		(void)df_copy_from_portable_device(id, (df_portable_copy_view){&cp, 1}, &df_test_cancel, df_test_cancel_gen,
		                                   NULL, NULL, &cr);
		df_expect_bool_eq(t, true, df_file_op_result_failed(&cr.stopped), "copies nothing", __FILE__, __LINE__);
		df_portable_copy_result_free(&cr);
	}

	df_expect_i32_eq(t, before, fake.opens, "no device is opened for an id that is not ours", __FILE__, __LINE__);
	fake_backend_free(&fake);
}

static void should_walk_the_top_folders_of_every_storage(dd_test* t)
{
	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());

	df_array files;
	df_array_init(&files, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), camera_folders_view(), &df_test_cancel, df_test_cancel_gen, &files);

	uint8_t ids_buf[128];
	df_expect_text_eq(t, df_cs("3,4,5,7,10,22,24"), ids_of(&files, dd_slice_of(ids_buf, sizeof ids_buf)),
	                  "the files at any depth under the folders named, in each storage", __FILE__, __LINE__);
	df_expect_i32_eq(t, 10, (int32_t)fake.listings.count, "and the folders left alone are not read", __FILE__,
	                 __LINE__);

	for (size_t i = 0; i < fake.listings.count; ++i)
	{
		const listing_pair* lp = (const listing_pair*)df_array_at(&fake.listings, i);
		df_expect_bool_eq(t, true, lp->folder_id != 12 && lp->folder_id != 14 && lp->folder_id != 15,
		                  "Download and Android are not walked", __FILE__, __LINE__);
	}

	const df_portable_file* first = file_named(&files, "IMG_0001.jpg");
	const df_portable_file* second = file_named(&files, "IMG_0002.jpg");
	const df_portable_file* video = file_named(&files, "VID_0003.mp4");
	const df_portable_file* thumb = file_named(&files, "1234.jpg");
	const df_portable_file* shot = file_named(&files, "shot.png");
	const df_portable_file* card = file_named(&files, "IMG_9000.jpg");
	const df_portable_file* clip = file_named(&files, "clip.mp4");

	if (!df_expect_bool_eq(
			t, true,
			first != NULL && second != NULL && video != NULL && thumb != NULL && shot != NULL && card != NULL &&
				clip != NULL,
			"every file is found", __FILE__, __LINE__))
	{
		df_array_free(&files);
		fake_backend_free(&fake);
		return;
	}

	df_expect_text_eq(t, df_cs("Internal shared storage/DCIM/Camera"), first->folder,
	                  "a file's folder is from its storage down", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Internal shared storage/DCIM/.thumbnails"), thumb->folder,
	                  "its folder has what the device calls it", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Internal shared storage/Pictures/Screenshots"), shot->folder, "another at any depth",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("SD card/dcim/100CANON"), card->folder,
	                  "the card's spells the top folder as the card does", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("SD card/Movies"), clip->folder, "a file straight under a top folder", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, df_cs("3"), first->id, "its id is the device's own", __FILE__, __LINE__);
	df_expect_i32_eq(t, 11, (int32_t)first->size, "its size is the device's", __FILE__, __LINE__);
	df_expect_u64_eq(t, ticks_from_unix(TEST_TAKEN), first->modified,
	                 "its date is in the units file attributes carry", __FILE__, __LINE__);
	df_expect_u64_eq(t, ticks_from_unix(TEST_LATER), second->modified, "another's", __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, video->modified, "a date the device did not give stays none", __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, first->created, "libmtp gives no creation date so it is none", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, backend_open_devices(&fake), "the device is closed again", __FILE__, __LINE__);

	df_array_free(&files);

	// The top folders are found at the top of a storage, whatever the case of what is asked for.
	const dd_string dcim_lower = df_cs("dcim");
	df_array dcim_files;
	df_array_init(&dcim_files, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), (dd_view_string){&dcim_lower, 1}, &df_test_cancel,
	                               df_test_cancel_gen, &dcim_files);
	df_expect_text_eq(t, df_cs("3,4,5,7,22"), ids_of(&dcim_files, dd_slice_of(ids_buf, sizeof ids_buf)),
	                  "a lower-case name finds both cases", __FILE__, __LINE__);
	df_array_free(&dcim_files);

	const dd_string cam_str = df_cs("Camera");
	df_array cam_files;
	df_array_init(&cam_files, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), (dd_view_string){&cam_str, 1}, &df_test_cancel, df_test_cancel_gen,
	                               &cam_files);
	df_expect_bool_eq(t, true, cam_files.count == 0, "a folder that is not at the top of a storage is not found",
	                  __FILE__, __LINE__);
	df_array_free(&cam_files);

	df_array empty_files;
	df_array_init(&empty_files, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), (dd_view_string){NULL, 0}, &df_test_cancel, df_test_cancel_gen,
	                               &empty_files);
	df_expect_bool_eq(t, true, empty_files.count == 0, "no folders asked for lists none", __FILE__, __LINE__);
	df_array_free(&empty_files);

	fake_backend_free(&fake);
}

static void should_keep_a_name_with_a_separator_as_one_step_of_a_path(dd_test* t)
{
	fake_phone phone;
	fake_phone_init(&phone);
	fake_phone tmp = make_pixel();
	phone.raw = tmp.raw;
	phone.friendly_name = tmp.friendly_name;
	phone.manufacturer = tmp.manufacturer;
	phone.model = tmp.model;
	phone.serial = tmp.serial;
	fake_phone_free(&tmp);

	push_storage(&phone, 1, "Card/1");
	push_storage(&phone, 2, "");
	push_object(&phone, make_folder(1, 1, DF_MTP_ROOT_FOLDER, "DCIM"));
	push_object(&phone, make_folder(2, 1, 1, "a\\b"));
	push_object(&phone, make_file(3, 1, 2, "p.jpg", "p", TEST_TAKEN));
	push_object(&phone, make_folder(4, 2, DF_MTP_ROOT_FOLDER, "DCIM"));
	push_object(&phone, make_file(5, 2, 4, "q.jpg", "q", TEST_TAKEN));

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, phone);

	const dd_string dcim = df_cs("DCIM");
	df_array files;
	df_array_init(&files, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), (dd_view_string){&dcim, 1}, &df_test_cancel, df_test_cancel_gen,
	                               &files);

	const df_portable_file* p = file_named(&files, "p.jpg");
	const df_portable_file* q = file_named(&files, "q.jpg");
	if (df_expect_bool_eq(t, true, p != NULL && q != NULL, "both files are found", __FILE__, __LINE__))
	{
		df_expect_text_eq(t, df_cs("Card_1/DCIM/a_b"), p->folder,
		                  "a separator in a name does not make it two steps", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Storage/DCIM"), q->folder, "a storage with no name is called Storage", __FILE__,
		                  __LINE__);
	}

	df_array_free(&files);
	fake_backend_free(&fake);
}

typedef struct cancel_after_n_ctx
{
	df_cancel* cancel;
	size_t target;
} cancel_after_n_ctx;

static void cancel_after_n_listings(void* ctx, size_t count)
{
	cancel_after_n_ctx* c = (cancel_after_n_ctx*)ctx;
	if (count == c->target)
	{
		(void)df_cancel_begin(c->cancel);
	}
}

static void should_stop_a_walk_when_cancelled(dd_test* t)
{
	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());

	df_cancel cancel = {0};
	uint32_t gen = df_cancel_current(&cancel);
	cancel_after_n_ctx c4 = {&cancel, 4};

	// The third folder read is the card's Movies, and the fourth, which cancels, its dcim: what was listed stays.
	fake.after_listing = cancel_after_n_listings;
	fake.after_listing_ctx = &c4;

	df_array files;
	df_array_init(&files, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), camera_folders_view(), &cancel, gen, &files);
	df_expect_i32_eq(t, 4, (int32_t)fake.listings.count, "no folder is read once cancelled", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)files.count, "what was found before stays", __FILE__, __LINE__);
	if (files.count == 1)
	{
		df_expect_text_eq(t, df_cs("clip.mp4"), ((const df_portable_file*)files.p)->name,
		                  "that is the file of the folder read", __FILE__, __LINE__);
	}
	df_array_free(&files);

	gen = df_cancel_begin(&cancel);
	df_array_clear(&fake.listings);
	cancel_after_n_ctx c1 = {&cancel, 1};
	fake.after_listing_ctx = &c1;

	df_array none;
	df_array_init(&none, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), camera_folders_view(), &cancel, gen, &none);
	df_expect_bool_eq(t, true, none.count == 0,
	                  "cancelled while the top folders are looked for, nothing is listed", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)fake.listings.count, "and the walk goes no further", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, backend_open_devices(&fake), "the device is closed again", __FILE__, __LINE__);
	df_array_free(&none);

	fake_backend_free(&fake);
}

static df_mtp_result refuse_folder_2(void* ctx, size_t count, uint32_t storage, uint32_t folder)
{
	(void)ctx;
	(void)count;
	(void)storage;
	df_mtp_result r = {0};
	if (folder == 2)
	{
		r.error = DF_MTP_ERROR_REFUSED;
		df_text_copy(dd_slice_of((uint8_t*)r.detail, sizeof r.detail), df_cs("Error 200f: Access Denied"));
	}
	return r;
}

static df_mtp_result lose_on_5(void* ctx, size_t count, uint32_t storage, uint32_t folder)
{
	(void)ctx;
	(void)storage;
	(void)folder;
	df_mtp_result r = {0};
	if (count == 5)
	{
		r.error = DF_MTP_ERROR_LOST;
		df_text_copy(dd_slice_of((uint8_t*)r.detail, sizeof r.detail), df_cs("Error 02ff: PTP I/O error"));
	}
	return r;
}

static void should_skip_a_folder_the_device_will_not_list_and_stop_at_a_device_that_is_gone(dd_test* t)
{
	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());

	// The camera folder is one the device will not list.
	fake.listing_failure = refuse_folder_2;
	df_array files;
	df_array_init(&files, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), camera_folders_view(), &df_test_cancel, df_test_cancel_gen, &files);

	uint8_t ids_buf[128];
	df_expect_text_eq(t, df_cs("7,10,22,24"), ids_of(&files, dd_slice_of(ids_buf, sizeof ids_buf)),
	                  "a folder the device will not list is passed over, and the rest walked", __FILE__, __LINE__);
	df_expect_i32_eq(t, 10, (int32_t)fake.listings.count, "every folder was still asked for", __FILE__, __LINE__);
	df_array_free(&files);

	// A device that goes ends the walk, with what was found before it.
	df_array_clear(&fake.listings);
	fake.listing_failure = lose_on_5;
	df_array_init(&files, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), camera_folders_view(), &df_test_cancel, df_test_cancel_gen, &files);
	df_expect_text_eq(t, df_cs("24"), ids_of(&files, dd_slice_of(ids_buf, sizeof ids_buf)),
	                  "a device that has gone leaves what was found before", __FILE__, __LINE__);
	df_expect_i32_eq(t, 5, (int32_t)fake.listings.count, "and is asked for no more folders", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, backend_open_devices(&fake), "the device is closed again", __FILE__, __LINE__);
	df_array_free(&files);

	fake_backend_free(&fake);
}

static void should_copy_through_a_staged_name_and_rename_it_into_place(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t cam_buf[DF_PATH_CAP];
		uint8_t vid_buf[DF_PATH_CAP];
		uint8_t p1_buf[DF_PATH_CAP];
		uint8_t p2_buf[DF_PATH_CAP];
		uint8_t p3_buf[DF_PATH_CAP];
		df_portable_copy_result copied;
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());

	const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
	const dd_string cam_dir = combine_path(folder, df_cs("Camera"), dd_slice_of(fixture_buffers->cam_buf, sizeof fixture_buffers->cam_buf));
	const dd_string vid_dir = combine_path(folder, df_cs("Video"), dd_slice_of(fixture_buffers->vid_buf, sizeof fixture_buffers->vid_buf));
	const dd_string first = combine_path(cam_dir, df_cs("IMG_0001.jpg"), dd_slice_of(fixture_buffers->p1_buf, sizeof fixture_buffers->p1_buf));
	const dd_string second = combine_path(cam_dir, df_cs("IMG_0002.jpg"), dd_slice_of(fixture_buffers->p2_buf, sizeof fixture_buffers->p2_buf));
	const dd_string third = combine_path(vid_dir, df_cs("VID_0003.mp4"), dd_slice_of(fixture_buffers->p3_buf, sizeof fixture_buffers->p3_buf));

	const df_portable_copy copies[] = {
		{df_cs("3"), first, ticks_from_unix(TEST_TAKEN), 0},
		{df_cs("4"), second, 0, ticks_from_unix(TEST_LATER)},
		{df_cs("5"), third, 0, 0},
	};

	df_array heard;
	df_array_init(&heard, sizeof(size_t));
	df_portable_copy_result_init(&fixture_buffers->copied);
	(void)df_copy_from_portable_device(df_cs(PIXEL_ID), (df_portable_copy_view){copies, 3}, &df_test_cancel,
	                                   df_test_cancel_gen, record_progress, &heard, &fixture_buffers->copied);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_buffers->copied.stopped), "the copy runs to its end", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)fixture_buffers->copied.copied.count, "and copies all three", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_buffers->copied.unreadable.count == 0, "none unread", __FILE__, __LINE__);
	uint8_t jbuf[64];
	df_expect_text_eq(t, df_cs("1,2,3"), joined_sizes(&heard, dd_slice_of(jbuf, sizeof jbuf)),
	                  "progress counts the files tried, after each", __FILE__, __LINE__);
	df_array_free(&heard);

	if (fixture_buffers->copied.copied.count == 3)
	{
		const dd_string* cp = (const dd_string*)fixture_buffers->copied.copied.p;
		df_expect_bool_eq(t, true,
		                  dd_string_eq(cp[0], first) && dd_string_eq(cp[1], second) && dd_string_eq(cp[2], third),
		                  "the copies are in the order asked for", __FILE__, __LINE__);

		df_array rb;
		df_array_init(&rb, sizeof(uint8_t));
		(void)df_test_read_file(first, &rb);
		df_expect_text_eq(t, df_cs("first photo"), dd_string_make(rb.p, rb.count), "the bytes are the device's",
		                  __FILE__, __LINE__);
		df_array_free(&rb);

		df_array_init(&rb, sizeof(uint8_t));
		(void)df_test_read_file(second, &rb);
		df_expect_text_eq(t, df_cs("second photo"), dd_string_make(rb.p, rb.count), "the bytes are the device's",
		                  __FILE__, __LINE__);
		df_array_free(&rb);

		df_array_init(&rb, sizeof(uint8_t));
		(void)df_test_read_file(third, &rb);
		df_expect_text_eq(t, df_cs("a video"), dd_string_make(rb.p, rb.count), "the bytes are the device's", __FILE__,
		                  __LINE__);
		df_array_free(&rb);

		sys_file_info fi1 = {0};
		sys_file_info fi2 = {0};
		sys_file_info fi3 = {0};
		(void)sys_path_info(first, &fi1, NULL);
		(void)sys_path_info(second, &fi2, NULL);
		(void)sys_path_info(third, &fi3, NULL);
		df_expect_u64_eq(t, ticks_from_unix(TEST_TAKEN), (uint64_t)fi1.modified,
		                 "a copy has the device's modified date", __FILE__, __LINE__);
		df_expect_u64_eq(t, ticks_from_unix(TEST_LATER), (uint64_t)fi2.modified,
		                 "and where the device gave a created date alone, that one", __FILE__, __LINE__);
		const int64_t now_sys = sys_utc_now();
		const double age_sec = (double)(now_sys - fi3.modified) / 10000000.0;
		df_expect_bool_eq(t, true, age_sec < 60.0, "and with neither it has the time of the copy", __FILE__, __LINE__);
		df_expect_u32_eq(t, 0u, mode_of(first) & 0111u, "a copy is not made executable", __FILE__, __LINE__);

		// Each was written under a name of its own beside its destination, found made, and renamed into place.
		df_expect_i32_eq(t, 3, (int32_t)fake.stages.count, "each file went through one stage", __FILE__, __LINE__);
		if (fake.stages.count == 3)
		{
			for (size_t i = 0; i < 3; ++i)
			{
				const dd_string stage = *(const dd_string*)df_array_at(&fake.stages, i);
				const uint8_t existed = *(const uint8_t*)df_array_at(&fake.stages_existed, i);
				df_expect_text_eq(t, sys_path_folder(copies[i].destination), sys_path_folder(stage),
				                  "the stage is beside its destination", __FILE__, __LINE__);
				df_expect_bool_eq(t, true, txt_str_starts(sys_path_file_name(stage), df_cs(".diffractor-stage-")),
				                  "under a name of its own", __FILE__, __LINE__);
				df_expect_bool_eq(t, true, existed != 0, "libmtp found it made", __FILE__, __LINE__);
			}

			uint8_t nbuf[DF_LINE_CAP];
			df_expect_text_eq(t, df_cs("IMG_0001.jpg|IMG_0002.jpg"),
			                  names_in(cam_dir, dd_slice_of(nbuf, sizeof nbuf)), "no stage is left beside the first two",
			                  __FILE__, __LINE__);
			df_expect_text_eq(t, df_cs("VID_0003.mp4"), names_in(vid_dir, dd_slice_of(nbuf, sizeof nbuf)),
			                  "no stage is left beside the other", __FILE__, __LINE__);
			df_expect_i32_eq(t, 0, backend_open_devices(&fake), "and the device is closed again", __FILE__, __LINE__);
		}
	}

	df_portable_copy_result_free(&fixture_buffers->copied);
	fake_backend_free(&fake);
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

static void write_racer_on_transfer(void* ctx, const fake_object* obj)
{
	(void)obj;
	const dd_string* racer = (const dd_string*)ctx;
	df_test_write_file(*racer, dd_view_u8_make((const uint8_t*)"racer", 5));
}

static void should_not_replace_a_destination_that_exists(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t ex_buf[DF_PATH_CAP];
		uint8_t oth_buf[DF_PATH_CAP];
		uint8_t racer_buf[DF_PATH_CAP];
		df_portable_copy_result copied;
		df_portable_copy_result raced;
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());

	const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
	const dd_string existing = combine_path(folder, df_cs("existing.jpg"), dd_slice_of(fixture_buffers->ex_buf, sizeof fixture_buffers->ex_buf));
	const dd_string other = combine_path(folder, df_cs("other.jpg"), dd_slice_of(fixture_buffers->oth_buf, sizeof fixture_buffers->oth_buf));
	df_test_write_file(existing, dd_view_u8_make((const uint8_t*)"mine", 4));

	const df_portable_copy copies[] = {{df_cs("3"), existing, 0, 0}, {df_cs("4"), other, 0, 0}};
	df_portable_copy_result_init(&fixture_buffers->copied);
	(void)df_copy_from_portable_device(df_cs(PIXEL_ID), (df_portable_copy_view){copies, 2}, &df_test_cancel,
	                                   df_test_cancel_gen, NULL, NULL, &fixture_buffers->copied);

	df_expect_bool_eq(t, true, df_file_op_result_failed(&fixture_buffers->copied.stopped),
	                  "a destination that exists stops the copy", __FILE__, __LINE__);
	char expected_msg[DF_PATH_CAP + 32];
	(void)snprintf(expected_msg, sizeof expected_msg, "Could not create %.*s", (int)existing.len,
	               (const char*)existing.p);
	df_expect_text_eq(t, dd_string_cstr(expected_msg), dd_string_cstr(fixture_buffers->copied.stopped.error_message),
	                  "and says which", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_buffers->copied.copied.count == 0, "nothing is said to be copied", __FILE__, __LINE__);

	df_array rb;
	df_array_init(&rb, sizeof(uint8_t));
	(void)df_test_read_file(existing, &rb);
	df_expect_text_eq(t, df_cs("mine"), dd_string_make(rb.p, rb.count), "what was there is kept", __FILE__, __LINE__);
	df_array_free(&rb);

	df_expect_bool_eq(t, true, fake.stages.count == 0, "and the device is not asked for the file", __FILE__, __LINE__);
	uint8_t nbuf[DF_LINE_CAP];
	df_expect_text_eq(t, df_cs("existing.jpg"), names_in(folder, dd_slice_of(nbuf, sizeof nbuf)),
	                  "nothing else is made beside it", __FILE__, __LINE__);
	df_portable_copy_result_free(&fixture_buffers->copied);

	// One that appears while its file is on the way is not replaced either.
	dd_string racer = combine_path(folder, df_cs("racer.jpg"), dd_slice_of(fixture_buffers->racer_buf, sizeof fixture_buffers->racer_buf));
	fake.during_transfer = write_racer_on_transfer;
	fake.during_transfer_ctx = &racer;

	const df_portable_copy racer_copy = {df_cs("3"), racer, 0, 0};
	df_portable_copy_result_init(&fixture_buffers->raced);
	(void)df_copy_from_portable_device(df_cs(PIXEL_ID), (df_portable_copy_view){&racer_copy, 1}, &df_test_cancel,
	                                   df_test_cancel_gen, NULL, NULL, &fixture_buffers->raced);
	df_expect_bool_eq(t, true, df_file_op_result_failed(&fixture_buffers->raced.stopped),
	                  "a destination made meanwhile stops the copy", __FILE__, __LINE__);

	df_array_init(&rb, sizeof(uint8_t));
	(void)df_test_read_file(racer, &rb);
	df_expect_text_eq(t, df_cs("racer"), dd_string_make(rb.p, rb.count), "what was made is kept", __FILE__, __LINE__);
	df_array_free(&rb);

	df_expect_text_eq(t, df_cs("existing.jpg|racer.jpg"), names_in(folder, dd_slice_of(nbuf, sizeof nbuf)),
	                  "and the stage is removed", __FILE__, __LINE__);
	df_portable_copy_result_free(&fixture_buffers->raced);

	fake_backend_free(&fake);
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

static void should_pass_over_a_file_the_device_will_not_give_up(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t p0[DF_PATH_CAP];
		uint8_t p1[DF_PATH_CAP];
		uint8_t p2[DF_PATH_CAP];
		uint8_t p3[DF_PATH_CAP];
		uint8_t p4[DF_PATH_CAP];
		df_portable_copy_result copied;
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	fake_phone phone = make_pixel();
	((fake_object*)df_array_at(&phone.objects, 3))->read_error = DF_MTP_ERROR_REFUSED;

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, phone);

	const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
	const df_portable_copy copies[] = {
		{df_cs("3"), combine_path(folder, df_cs("a.jpg"), dd_slice_of(fixture_buffers->p0, sizeof fixture_buffers->p0)), 0, 0},
		{df_cs("4"), combine_path(folder, df_cs("refused.jpg"), dd_slice_of(fixture_buffers->p1, sizeof fixture_buffers->p1)), 0, 0},
		{df_cs("5"), combine_path(folder, df_cs("c.jpg"), dd_slice_of(fixture_buffers->p2, sizeof fixture_buffers->p2)), 0, 0},
		{df_cs("abc"), combine_path(folder, df_cs("not-an-id.jpg"), dd_slice_of(fixture_buffers->p3, sizeof fixture_buffers->p3)), 0, 0},
		{df_cs("999"), combine_path(folder, df_cs("missing.jpg"), dd_slice_of(fixture_buffers->p4, sizeof fixture_buffers->p4)), 0, 0},
	};

	df_array heard;
	df_array_init(&heard, sizeof(size_t));
	df_portable_copy_result_init(&fixture_buffers->copied);
	(void)df_copy_from_portable_device(df_cs(PIXEL_ID), (df_portable_copy_view){copies, 5}, &df_test_cancel,
	                                   df_test_cancel_gen, record_progress, &heard, &fixture_buffers->copied);

	df_expect_bool_eq(t, true, df_file_op_result_success(&fixture_buffers->copied.stopped),
	                  "files that will not be read do not stop the copy", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)fixture_buffers->copied.copied.count, "the rest are copied", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)fixture_buffers->copied.unreadable.count, "and each that would not be read is reported", __FILE__,
	                 __LINE__);
	uint8_t jbuf[64];
	df_expect_text_eq(t, df_cs("1,2,3,4,5"), joined_sizes(&heard, dd_slice_of(jbuf, sizeof jbuf)),
	                  "progress is heard after each, read or not", __FILE__, __LINE__);
	uint8_t nbuf[DF_LINE_CAP];
	df_expect_text_eq(t, df_cs("a.jpg|c.jpg"), names_in(folder, dd_slice_of(nbuf, sizeof nbuf)),
	                  "nothing is left of the others", __FILE__, __LINE__);

	if (fixture_buffers->copied.unreadable.count == 3)
	{
		const df_portable_unreadable* u = (const df_portable_unreadable*)fixture_buffers->copied.unreadable.p;
		df_expect_i32_eq(t, 1, (int32_t)u[0].index, "the first is named by its index", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Could not read refused.jpg from the device (Error 200f: Access Denied)"),
		                  dd_string_cstr(u[0].message), "and says why as the device did", __FILE__, __LINE__);
		df_expect_i32_eq(t, 3, (int32_t)u[1].index, "an id that is no object's", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("Could not read not-an-id.jpg from the device (it holds no such file)"),
		                  dd_string_cstr(u[1].message), "is unread too", __FILE__, __LINE__);
		df_expect_i32_eq(t, 4, (int32_t)u[2].index, "so is one the device does not know", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, says(u[2].message, "Invalid ObjectHandle"), "which says why", __FILE__, __LINE__);
	}

	df_array_free(&heard);
	df_portable_copy_result_free(&fixture_buffers->copied);
	fake_backend_free(&fake);
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

static void should_stop_a_copy_when_the_device_is_lost_or_a_file_cannot_be_written(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t p0[DF_PATH_CAP];
		uint8_t p1[DF_PATH_CAP];
		uint8_t p2[DF_PATH_CAP];
		df_portable_copy_result lost;
		uint8_t other_buf[DF_PATH_CAP];
		uint8_t q0[DF_PATH_CAP];
		uint8_t q1[DF_PATH_CAP];
		uint8_t q2[DF_PATH_CAP];
		df_portable_copy_result local;
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	fake_phone phone = make_pixel();
	((fake_object*)df_array_at(&phone.objects, 3))->read_error = DF_MTP_ERROR_LOST;

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, phone);

	const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
	const df_portable_copy copies[] = {
		{df_cs("3"), combine_path(folder, df_cs("a.jpg"), dd_slice_of(fixture_buffers->p0, sizeof fixture_buffers->p0)), 0, 0},
		{df_cs("4"), combine_path(folder, df_cs("b.jpg"), dd_slice_of(fixture_buffers->p1, sizeof fixture_buffers->p1)), 0, 0},
		{df_cs("5"), combine_path(folder, df_cs("c.jpg"), dd_slice_of(fixture_buffers->p2, sizeof fixture_buffers->p2)), 0, 0},
	};

	df_array heard;
	df_array_init(&heard, sizeof(size_t));
	df_portable_copy_result_init(&fixture_buffers->lost);
	(void)df_copy_from_portable_device(df_cs(PIXEL_ID), (df_portable_copy_view){copies, 3}, &df_test_cancel,
	                                   df_test_cancel_gen, record_progress, &heard, &fixture_buffers->lost);

	df_expect_bool_eq(t, true, df_file_op_result_failed(&fixture_buffers->lost.stopped), "a device that is gone stops the copy",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("The device was disconnected or stopped answering."),
	                  dd_string_cstr(fixture_buffers->lost.stopped.error_message), "and says so", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)fixture_buffers->lost.copied.count, "what was copied before stays", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_buffers->lost.unreadable.count == 0,
	                  "and the file it was on is not one that would not be read", __FILE__, __LINE__);
	uint8_t jbuf[64];
	df_expect_text_eq(t, df_cs("1"), joined_sizes(&heard, dd_slice_of(jbuf, sizeof jbuf)),
	                  "progress was heard only of the file copied", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)fake.stages.count, "and no file after it is tried", __FILE__, __LINE__);
	uint8_t nbuf[DF_LINE_CAP];
	df_expect_text_eq(t, df_cs("a.jpg"), names_in(folder, dd_slice_of(nbuf, sizeof nbuf)),
	                  "nothing is left of the file it was on", __FILE__, __LINE__);
	df_array_free(&heard);
	df_portable_copy_result_free(&fixture_buffers->lost);

	// A file that cannot be written here ends the copy too.
	fake_phone* p0_mut = (fake_phone*)df_array_at(&fake.phones, 0);
	((fake_object*)df_array_at(&p0_mut->objects, 3))->read_error = DF_MTP_ERROR_LOCAL;
	const dd_string other = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->other_buf, sizeof fixture_buffers->other_buf));
	const dd_string unwritten = combine_path(other, df_cs("b.jpg"), dd_slice_of(fixture_buffers->q1, sizeof fixture_buffers->q1));
	const df_portable_copy local_copies[] = {
		{df_cs("3"), combine_path(other, df_cs("a.jpg"), dd_slice_of(fixture_buffers->q0, sizeof fixture_buffers->q0)), 0, 0},
		{df_cs("4"), unwritten, 0, 0},
		{df_cs("5"), combine_path(other, df_cs("c.jpg"), dd_slice_of(fixture_buffers->q2, sizeof fixture_buffers->q2)), 0, 0},
	};
	df_portable_copy_result_init(&fixture_buffers->local);
	(void)df_copy_from_portable_device(df_cs(PIXEL_ID), (df_portable_copy_view){local_copies, 3}, &df_test_cancel,
	                                   df_test_cancel_gen, NULL, NULL, &fixture_buffers->local);

	df_expect_bool_eq(t, true, df_file_op_result_failed(&fixture_buffers->local.stopped),
	                  "a file that cannot be written stops the copy", __FILE__, __LINE__);
	char expected_msg[DF_PATH_CAP + 32];
	(void)snprintf(expected_msg, sizeof expected_msg, "Could not write %.*s", (int)unwritten.len,
	               (const char*)unwritten.p);
	df_expect_text_eq(t, dd_string_cstr(expected_msg), dd_string_cstr(fixture_buffers->local.stopped.error_message), "and says which",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)fixture_buffers->local.copied.count, "what was copied before stays", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("a.jpg"), names_in(other, dd_slice_of(nbuf, sizeof nbuf)),
	                  "nothing is left of the one that failed", __FILE__, __LINE__);
	df_portable_copy_result_free(&fixture_buffers->local);

	fake_backend_free(&fake);
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

static void cancel_on_object_4(void* ctx, const fake_object* object)
{
	df_cancel* cancel = (df_cancel*)ctx;
	if (object->object.id == 4)
	{
		(void)df_cancel_begin(cancel);
	}
}

static void should_cancel_a_copy_and_leave_nothing_behind(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t p0[DF_PATH_CAP];
		uint8_t p1[DF_PATH_CAP];
		uint8_t p2[DF_PATH_CAP];
		df_portable_copy_result copied;
		uint8_t empty_buf[DF_PATH_CAP];
		uint8_t q0[DF_PATH_CAP];
		df_portable_copy_result none;
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());

	df_cancel cancel = {0};
	const uint32_t gen = df_cancel_current(&cancel);

	// The second file is cancelled once its first piece is written, as the user would.
	fake.during_transfer = cancel_on_object_4;
	fake.during_transfer_ctx = &cancel;

	const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
	const df_portable_copy copies[] = {
		{df_cs("3"), combine_path(folder, df_cs("a.jpg"), dd_slice_of(fixture_buffers->p0, sizeof fixture_buffers->p0)), 0, 0},
		{df_cs("4"), combine_path(folder, df_cs("b.jpg"), dd_slice_of(fixture_buffers->p1, sizeof fixture_buffers->p1)), 0, 0},
		{df_cs("5"), combine_path(folder, df_cs("c.jpg"), dd_slice_of(fixture_buffers->p2, sizeof fixture_buffers->p2)), 0, 0},
	};

	df_array heard;
	df_array_init(&heard, sizeof(size_t));
	df_portable_copy_result_init(&fixture_buffers->copied);
	(void)df_copy_from_portable_device(df_cs(PIXEL_ID), (df_portable_copy_view){copies, 3}, &cancel, gen,
	                                   record_progress, &heard, &fixture_buffers->copied);

	df_expect_bool_eq(t, true, fixture_buffers->copied.stopped.code == DF_FILE_OP_CANCELLED, "a cancelled copy says so", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)fixture_buffers->copied.copied.count, "the file before it was copied", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_buffers->copied.unreadable.count == 0, "and none is said to be unread", __FILE__, __LINE__);
	uint8_t jbuf[64];
	df_expect_text_eq(t, df_cs("1"), joined_sizes(&heard, dd_slice_of(jbuf, sizeof jbuf)),
	                  "progress was heard only of the file copied", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)fake.stages.count, "none after it is tried", __FILE__, __LINE__);
	uint8_t nbuf[DF_LINE_CAP];
	df_expect_text_eq(t, df_cs("a.jpg"), names_in(folder, dd_slice_of(nbuf, sizeof nbuf)),
	                  "what was part-way is gone, stage and all", __FILE__, __LINE__);
	df_array_free(&heard);
	df_portable_copy_result_free(&fixture_buffers->copied);

	// Cancelled before the first, nothing is asked of the device.
	df_array_clear(&fake.stages);
	const dd_string empty = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->empty_buf, sizeof fixture_buffers->empty_buf));
	const df_portable_copy one = {df_cs("3"), combine_path(empty, df_cs("a.jpg"), dd_slice_of(fixture_buffers->q0, sizeof fixture_buffers->q0)), 0, 0};
	df_portable_copy_result_init(&fixture_buffers->none);
	(void)df_copy_from_portable_device(df_cs(PIXEL_ID), (df_portable_copy_view){&one, 1}, &cancel, gen, NULL, NULL,
	                                   &fixture_buffers->none);

	df_expect_bool_eq(t, true, fixture_buffers->none.stopped.code == DF_FILE_OP_CANCELLED, "a copy cancelled at the start says so",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_buffers->none.copied.count == 0 && fake.stages.count == 0, "and copies nothing", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, df_string_empty(), names_in(empty, dd_slice_of(nbuf, sizeof nbuf)),
	                  "and leaves nothing behind", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, backend_open_devices(&fake), "the device is closed again", __FILE__, __LINE__);
	df_portable_copy_result_free(&fixture_buffers->none);

	fake_backend_free(&fake);
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

static void should_say_when_another_program_holds_a_device(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_portable_copy_result busy;
		df_portable_copy_result taken_since;
		df_portable_copy_result denied;
		df_portable_copy_result gone;
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	fake_phone phone = make_pixel();
	phone.has_will_not_open = true;
	phone.will_not_open = DF_MTP_OPEN_BUSY;

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, phone);

	df_array devices;
	df_array_init(&devices, sizeof(df_portable_device));
	(void)df_portable_devices(&devices);
	df_expect_i32_eq(t, 1, (int32_t)devices.count, "a device that will not open is still listed", __FILE__, __LINE__);
	if (devices.count != 1)
	{
		df_array_free(&devices);
		fake_backend_free(&fake);
		dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
		return;
	}

	const df_portable_device* dev0 = (const df_portable_device*)devices.p;
	df_expect_text_eq(t, df_cs("Google Inc (for LG Electronics/Samsung) Nexus/Pixel (MTP)"), dev0->name,
	                  "by what libmtp knows of the model", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("mtp:18d1:4ee1@1.4"), dev0->id,
	                  "and by its place since its serial number is not known", __FILE__, __LINE__);

	const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
	const dd_string destination = combine_path(folder, df_cs("a.jpg"), dd_slice_of(fixture_buffers->dst_buf, sizeof fixture_buffers->dst_buf));
	const df_portable_copy copy_item = {df_cs("3"), destination, 0, 0};

	df_array files;
	df_array_init(&files, sizeof(df_portable_file));
	(void)df_portable_device_files(dev0->id, camera_folders_view(), &df_test_cancel, df_test_cancel_gen, &files);
	df_expect_bool_eq(t, true, files.count == 0, "it lists no files", __FILE__, __LINE__);
	df_array_free(&files);

	df_portable_copy_result_init(&fixture_buffers->busy);
	(void)df_copy_from_portable_device(dev0->id, (df_portable_copy_view){&copy_item, 1}, &df_test_cancel,
	                                   df_test_cancel_gen, NULL, NULL, &fixture_buffers->busy);
	df_expect_bool_eq(t, true, df_file_op_result_failed(&fixture_buffers->busy.stopped), "and copies none", __FILE__, __LINE__);
	df_expect_bool_eq(
		t, true,
		says(fixture_buffers->busy.stopped.error_message, "in use by another program") &&
			says(fixture_buffers->busy.stopped.error_message, "file manager"),
		"but says another program, such as the file manager, has it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_buffers->busy.copied.count == 0 && fixture_buffers->busy.unreadable.count == 0, "nothing is said to be copied",
	                  __FILE__, __LINE__);
	uint8_t nbuf[DF_LINE_CAP];
	df_expect_text_eq(t, df_string_empty(), names_in(folder, dd_slice_of(nbuf, sizeof nbuf)),
	                  "and nothing is made for it", __FILE__, __LINE__);
	df_portable_copy_result_free(&fixture_buffers->busy);
	df_array_free(&devices);

	// A device the file manager takes between the listing and the copy says the same.
	((fake_phone*)df_array_at(&fake.phones, 0))->has_will_not_open = false;
	df_array listed;
	df_array_init(&listed, sizeof(df_portable_device));
	(void)df_portable_devices(&listed);
	df_expect_i32_eq(t, 1, (int32_t)listed.count, "a device that opens is listed", __FILE__, __LINE__);
	if (listed.count != 1)
	{
		df_array_free(&listed);
		fake_backend_free(&fake);
		dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
		return;
	}

	const dd_string listed_id = ((const df_portable_device*)listed.p)->id;
	df_expect_text_eq(t, df_cs(PIXEL_ID), listed_id, "by its serial number now it is known", __FILE__, __LINE__);

	((fake_phone*)df_array_at(&fake.phones, 0))->has_will_not_open = true;
	((fake_phone*)df_array_at(&fake.phones, 0))->will_not_open = DF_MTP_OPEN_BUSY;
	df_portable_copy_result_init(&fixture_buffers->taken_since);
	(void)df_copy_from_portable_device(listed_id, (df_portable_copy_view){&copy_item, 1}, &df_test_cancel,
	                                   df_test_cancel_gen, NULL, NULL, &fixture_buffers->taken_since);
	df_expect_bool_eq(t, true, says(fixture_buffers->taken_since.stopped.error_message, "another program"),
	                  "taken since, it says so too", __FILE__, __LINE__);
	df_portable_copy_result_free(&fixture_buffers->taken_since);

	((fake_phone*)df_array_at(&fake.phones, 0))->will_not_open = DF_MTP_OPEN_DENIED;
	df_portable_copy_result_init(&fixture_buffers->denied);
	(void)df_copy_from_portable_device(listed_id, (df_portable_copy_view){&copy_item, 1}, &df_test_cancel,
	                                   df_test_cancel_gen, NULL, NULL, &fixture_buffers->denied);
	df_expect_bool_eq(t, true, says(fixture_buffers->denied.stopped.error_message, "may not use it"),
	                  "one this account may not use says that", __FILE__, __LINE__);
	df_portable_copy_result_free(&fixture_buffers->denied);

	fake_phone_free((fake_phone*)df_array_at(&fake.phones, 0));
	df_array_clear(&fake.phones);
	df_portable_copy_result_init(&fixture_buffers->gone);
	(void)df_copy_from_portable_device(listed_id, (df_portable_copy_view){&copy_item, 1}, &df_test_cancel,
	                                   df_test_cancel_gen, NULL, NULL, &fixture_buffers->gone);
	df_expect_bool_eq(t, true, says(fixture_buffers->gone.stopped.error_message, "locked or disconnected"), "one that has gone says that",
	                  __FILE__, __LINE__);
	df_portable_copy_result_free(&fixture_buffers->gone);

	df_array_free(&listed);
	fake_backend_free(&fake);
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

static void should_say_why_a_listed_device_cannot_be_read(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_portable_copy_result copied;
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	fake_phone held = make_pixel();
	held.has_will_not_open = true;
	held.will_not_open = DF_MTP_OPEN_BUSY;

	fake_phone denied = make_pixel();
	denied.raw.location = (df_mtp_location){1, 5};
	denied.has_will_not_open = true;
	denied.will_not_open = DF_MTP_OPEN_DENIED;

	fake_phone gone = make_pixel();
	gone.raw.location = (df_mtp_location){1, 6};
	gone.has_will_not_open = true;
	gone.will_not_open = DF_MTP_OPEN_GONE;

	fake_phone opens = make_pixel();
	opens.raw.location = (df_mtp_location){1, 7};
	opens.serial = df_intern(df_cs("OPENS"));

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, held);
	backend_add_phone(&fake, denied);
	backend_add_phone(&fake, gone);
	backend_add_phone(&fake, opens);

	df_array devices;
	df_array_init(&devices, sizeof(df_portable_device));
	(void)df_portable_devices(&devices);
	df_expect_i32_eq(t, 4, (int32_t)devices.count, "a device is listed whether it opened or not", __FILE__, __LINE__);
	if (devices.count == 4)
	{
		const df_portable_device* d = (const df_portable_device*)devices.p;
		const dd_string in_use = d[0].unavailable;
		df_expect_bool_eq(
			t, true,
			says_sv(in_use, "in use by another program, such as the file manager") &&
				says_sv(in_use, "unmount it there, unlock the phone, and try again."),
			"one another program holds says so, and what to do", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, says_sv(d[1].unavailable, "may not use it"),
		                  "one this account may not use says that", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, says_sv(d[2].unavailable, "locked or disconnected"),
		                  "one that has gone says that", __FILE__, __LINE__);
		df_expect_text_eq(t, df_string_empty(), d[3].unavailable, "one that opened says nothing", __FILE__, __LINE__);

		// What a listing says of a device is what a copy from it says, so the application shows one sentence.
		const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
		const dd_string destination = combine_path(folder, df_cs("a.jpg"), dd_slice_of(fixture_buffers->dst_buf, sizeof fixture_buffers->dst_buf));

		for (size_t i = 0; i < 3; ++i)
		{
			const df_portable_copy cp = {df_cs("3"), destination, 0, 0};
			df_portable_copy_result_init(&fixture_buffers->copied);
			(void)df_copy_from_portable_device(d[i].id, (df_portable_copy_view){&cp, 1}, &df_test_cancel,
			                                   df_test_cancel_gen, NULL, NULL, &fixture_buffers->copied);
			df_expect_text_eq(t, d[i].unavailable, dd_string_cstr(fixture_buffers->copied.stopped.error_message),
			                  "the sentence a listing gives is the one a copy gives", __FILE__, __LINE__);
			df_portable_copy_result_free(&fixture_buffers->copied);
		}

		df_expect_bool_eq(t, false, path_exists_now(destination), "and no file is made", __FILE__, __LINE__);
	}

	df_array_free(&devices);
	fake_backend_free(&fake);
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

static void should_answer_when_no_device_is_attached(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_portable_copy_result copied;
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	fake_backend fake;
	fake_backend_init(&fake);

	df_array none;
	df_array_init(&none, sizeof(df_portable_device));
	(void)df_portable_devices(&none);
	df_expect_bool_eq(t, true, none.count == 0, "no device is listed", __FILE__, __LINE__);
	df_array_free(&none);

	df_array files;
	df_array_init(&files, sizeof(df_portable_file));
	(void)df_portable_device_files(df_cs(PIXEL_ID), camera_folders_view(), &df_test_cancel, df_test_cancel_gen, &files);
	df_expect_bool_eq(t, true, files.count == 0, "none has files", __FILE__, __LINE__);
	df_array_free(&files);

	const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
	const dd_string destination = combine_path(folder, df_cs("a.jpg"), dd_slice_of(fixture_buffers->dst_buf, sizeof fixture_buffers->dst_buf));
	const df_portable_copy cp = {df_cs("3"), destination, 0, 0};
	df_portable_copy_result_init(&fixture_buffers->copied);
	(void)df_copy_from_portable_device(df_cs(PIXEL_ID), (df_portable_copy_view){&cp, 1}, &df_test_cancel,
	                                   df_test_cancel_gen, NULL, NULL, &fixture_buffers->copied);
	df_expect_bool_eq(
		t, true, df_file_op_result_failed(&fixture_buffers->copied.stopped) && says(fixture_buffers->copied.stopped.error_message, "locked or disconnected"),
		"none is copied from, and the reason is said", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists_now(destination), "and nothing is made", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, fake.opens, "no device is opened", __FILE__, __LINE__);
	df_portable_copy_result_free(&fixture_buffers->copied);

	fake_backend_free(&fake);
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

static void sleep_while_opening(void* ctx)
{
	(void)ctx;
	sys_sleep_ms(20);
}

static void ask_files_four_times(void* ctx)
{
	(void)ctx;
	for (int32_t i = 0; i < 4; ++i)
	{
		df_array f;
		df_array_init(&f, sizeof(df_portable_file));
		(void)df_portable_device_files(df_cs(PIXEL_ID), camera_folders_view(), &df_test_cancel, df_test_cancel_gen, &f);
		df_array_free(&f);
	}
}

static void should_serialise_access_to_one_device(dd_test* t)
{
	sys_mutex tally_lock = {0};
	t->tally.lock = tally_lock_cb;
	t->tally.unlock = tally_unlock_cb;
	t->tally.lock_ctx = &tally_lock;

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());

	// Opening takes a while, so that a second call that did not wait would be opening as the first still is.
	fake.while_opening = sleep_while_opening;

	sys_thread first;
	sys_thread second;
	(void)sys_thread_start(&first, ask_files_four_times, NULL, NULL);
	(void)sys_thread_start(&second, ask_files_four_times, NULL, NULL);
	sys_thread_join(&first);
	sys_thread_join(&second);

	df_expect_i32_eq(t, 8, fake.opens, "every call opened the device", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, fake.most_open_at_once, "and never while another call had it open", __FILE__, __LINE__);

	fake_backend_free(&fake);
	t->tally.lock = NULL;
	t->tally.unlock = NULL;
	t->tally.lock_ctx = NULL;
}

typedef struct async_list_ctx
{
	sys_event done;
	df_array devices;
} async_list_ctx;

static void async_list_thread(void* ctx)
{
	async_list_ctx* a = (async_list_ctx*)ctx;
	(void)df_portable_devices(&a->devices);
	sys_event_set(&a->done);
}

static void should_list_a_device_a_copy_holds_without_waiting_for_it(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	sys_mutex tally_lock = {0};
	t->tally.lock = tally_lock_cb;
	t->tally.unlock = tally_unlock_cb;
	t->tally.lock_ctx = &tally_lock;

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());

	const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
	const dd_string destination = combine_path(folder, df_cs("held.jpg"), dd_slice_of(fixture_buffers->dst_buf, sizeof fixture_buffers->dst_buf));

	held_copy copying;
	held_copy_start(&copying, &fake, destination);
	df_expect_bool_eq(t, true, held_copy_has_device(&copying), "a copy is part-way through its first file", __FILE__,
	                  __LINE__);

	const int32_t opens = fake.opens;
	async_list_ctx listing;
	df_array_init(&listing.devices, sizeof(df_portable_device));
	(void)sys_event_init(&listing.done, true, false, NULL);
	sys_thread list_thread;
	(void)sys_thread_start(&list_thread, async_list_thread, &listing, NULL);
	const bool listed = sys_event_wait(&listing.done, 10000) == DD_OK;

	// Let the copy go before anything can fail, so that it is never left holding the device.
	held_copy_finish(&copying);
	sys_thread_join(&list_thread);
	sys_event_destroy(&listing.done);

	df_expect_bool_eq(t, true, listed, "a listing does not wait for a copy that holds a device", __FILE__, __LINE__);
	if (listed)
	{
		df_expect_i32_eq(t, 1, (int32_t)listing.devices.count, "it lists the device", __FILE__, __LINE__);
		if (listing.devices.count == 1)
		{
			const df_portable_device* d0 = (const df_portable_device*)listing.devices.p;
			df_expect_text_eq(t, df_cs("Pixel 7"), d0->name, "by what the copy found of its name", __FILE__, __LINE__);
			df_expect_text_eq(t, df_cs(PIXEL_ID), d0->id, "and of its id which it keeps", __FILE__, __LINE__);
			df_expect_text_eq(t, df_string_empty(), d0->unavailable, "a device a copy is reading is not unavailable",
			                  __FILE__, __LINE__);
		}
		df_expect_i32_eq(t, opens, fake.opens, "without opening it again", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, (int32_t)copying.result.copied.count, "and the copy went on", __FILE__, __LINE__);
	}

	df_array_free(&listing.devices);
	held_copy_free(&copying);
	fake_backend_free(&fake);
	t->tally.lock = NULL;
	t->tally.unlock = NULL;
	t->tally.lock_ctx = NULL;
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

typedef struct async_wait_ctx
{
	sys_event done;
	df_cancel* cancel;
	uint32_t gen;
	df_array files;
} async_wait_ctx;

static void async_wait_thread(void* ctx)
{
	async_wait_ctx* w = (async_wait_ctx*)ctx;
	(void)df_portable_device_files(df_cs(PIXEL_ID), camera_folders_view(), w->cancel, w->gen, &w->files);
	sys_event_set(&w->done);
}

static void should_stop_waiting_for_a_held_device_when_cancelled(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	sys_mutex tally_lock = {0};
	t->tally.lock = tally_lock_cb;
	t->tally.unlock = tally_unlock_cb;
	t->tally.lock_ctx = &tally_lock;

	fake_backend fake;
	fake_backend_init(&fake);
	backend_add_phone(&fake, make_pixel());

	const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
	const dd_string destination = combine_path(folder, df_cs("held.jpg"), dd_slice_of(fixture_buffers->dst_buf, sizeof fixture_buffers->dst_buf));

	held_copy copying;
	held_copy_start(&copying, &fake, destination);
	df_expect_bool_eq(t, true, held_copy_has_device(&copying), "a copy is part-way through its first file", __FILE__,
	                  __LINE__);

	df_cancel cancel = {0};
	const uint32_t gen = df_cancel_current(&cancel);
	async_wait_ctx waiting;
	waiting.cancel = &cancel;
	waiting.gen = gen;
	df_array_init(&waiting.files, sizeof(df_portable_file));
	(void)sys_event_init(&waiting.done, true, false, NULL);
	sys_thread wait_thread;
	(void)sys_thread_start(&wait_thread, async_wait_thread, &waiting, NULL);

	// Long enough for it to have reached the device, which it has to wait for.
	sys_sleep_ms(150);
	const bool still_waiting = sys_event_wait(&waiting.done, 0) != DD_OK;

	(void)df_cancel_begin(&cancel);
	const bool stopped = sys_event_wait(&waiting.done, 10000) == DD_OK;

	held_copy_finish(&copying);
	sys_thread_join(&wait_thread);
	sys_event_destroy(&waiting.done);

	df_expect_bool_eq(t, true, still_waiting, "a second call waits for the device the first holds", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, stopped, "and stops waiting when cancelled", __FILE__, __LINE__);
	if (stopped)
	{
		df_expect_bool_eq(t, true, waiting.files.count == 0, "and lists nothing", __FILE__, __LINE__);
	}
	df_expect_i32_eq(t, 1, (int32_t)copying.result.copied.count, "the copy that held the device went on", __FILE__,
	                 __LINE__);

	df_array_free(&waiting.files);
	held_copy_free(&copying);
	fake_backend_free(&fake);
	t->tally.lock = NULL;
	t->tally.unlock = NULL;
	t->tally.lock_ctx = NULL;
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

static void should_read_how_libmtp_reports_a_failed_transfer(dd_test* t)
{
	typedef struct failure_case
	{
		const char* meaning;
		df_mtp_stack_entry stack[2];
		size_t count;
		bool cancelled_by_caller;
		df_mtp_error expected;
	} failure_case;

	// clang-format off
	const failure_case cases[] = {
		{"a transfer the caller cancelled",
		 {{LIBMTP_ERROR_CANCELLED, DD_STR("LIBMTP_Get_File_From_File_Descriptor(): Cancelled transfer.")}, {0}},
		 1, true, DF_MTP_ERROR_CANCELLED},
		{"a transfer libmtp cancelled when the caller did not, which is a destination it could not write",
		 {{LIBMTP_ERROR_CANCELLED, DD_STR("LIBMTP_Get_File_From_File_Descriptor(): Cancelled transfer.")}, {0}},
		 1, false, DF_MTP_ERROR_LOCAL},
		{"a file libmtp could not create",
		 {{LIBMTP_ERROR_GENERAL, DD_STR("LIBMTP_Get_File_To_File(): Could not create file.")}, {0}},
		 1, false, DF_MTP_ERROR_LOCAL},
		{"an input or output error of the transport",
		 {{LIBMTP_ERROR_PTP_LAYER, DD_STR("PTP Layer error 02ff: Could not get file from device.")},
		  {LIBMTP_ERROR_PTP_LAYER, DD_STR("Error 02ff: PTP I/O error")}},
		 2, false, DF_MTP_ERROR_LOST},
		{"a timeout of the transport",
		 {{LIBMTP_ERROR_PTP_LAYER, DD_STR("PTP Layer error 02fa: Could not get file from device.")}, {0}},
		 1, false, DF_MTP_ERROR_LOST},
		{"a device that is not there",
		 {{LIBMTP_ERROR_PTP_LAYER, DD_STR("PTP Layer error 02f9: Could not get file from device.")}, {0}},
		 1, false, DF_MTP_ERROR_LOST},
		{"a USB layer that failed",
		 {{LIBMTP_ERROR_USB_LAYER, DD_STR("usb")}, {0}},
		 1, false, DF_MTP_ERROR_LOST},
		{"a refusal by the device, which would not give the file up",
		 {{LIBMTP_ERROR_PTP_LAYER, DD_STR("PTP Layer error 200f: Could not get file from device.")},
		  {LIBMTP_ERROR_PTP_LAYER, DD_STR("Error 200f: Access Denied")}},
		 2, false, DF_MTP_ERROR_REFUSED},
		{"an object libmtp has no information of",
		 {{LIBMTP_ERROR_GENERAL, DD_STR("LIBMTP_Get_File_To_File_Descriptor(): Could not get object info.")}, {0}},
		 1, false, DF_MTP_ERROR_REFUSED},
		{"a failure that left nothing to read",
		 {{0}, {0}},
		 0, false, DF_MTP_ERROR_REFUSED},
	};
	// clang-format on

	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const failure_case* failure = &cases[i];
		const df_mtp_result result =
			df_mtp_classify_libmtp_failure((df_mtp_stack_view){failure->stack, failure->count},
		                                   failure->cancelled_by_caller);
		df_expect_i32_eq(t, (int32_t)failure->expected, (int32_t)result.error, failure->meaning, __FILE__, __LINE__);
		const dd_string expected_detail =
			failure->count == 0 ? df_string_empty() : failure->stack[failure->count - 1].text;
		df_expect_text_eq(t, expected_detail, dd_string_cstr(result.detail), failure->meaning, __FILE__, __LINE__);
	}
}

// libmtp itself, started and asked to detect with no device attached: its answer is no devices and no error, and an
// id of the right shape for a device that is not there reaches nothing.
static void should_answer_with_libmtp_when_no_device_is_attached(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_portable_copy_result copied;
	}* fixture_buffers = dd_alloc(t->alloc, sizeof *fixture_buffers);
	if (!DD_EXPECT(t, fixture_buffers != NULL))
	{
		return;
	}

	df_mtp_test_set_backend(NULL);

	df_array devices;
	df_array_init(&devices, sizeof(df_portable_device));
	(void)df_portable_devices(&devices);

	df_array ids;
	df_array_init(&ids, sizeof(dd_string));
	for (size_t i = 0; i < devices.count; ++i)
	{
		const df_portable_device* dev = (const df_portable_device*)df_array_at(&devices, i);
		df_expect_bool_eq(t, true, txt_str_starts(dev->id, df_cs("mtp:")),
		                  "a device libmtp finds is named for its USB ids", __FILE__, __LINE__);
		bool dup = false;
		for (size_t j = 0; j < ids.count; ++j)
		{
			if (dd_string_eq(*(const dd_string*)df_array_at(&ids, j), dev->id))
			{
				dup = true;
				break;
			}
		}
		if (!dup)
		{
			dd_string* slot = (dd_string*)df_array_push(&ids);
			if (slot != NULL)
			{
				*slot = dev->id;
			}
		}
	}
	df_expect_size_eq(t, devices.count, ids.count, "and each has an id of its own", __FILE__, __LINE__);
	df_array_free(&ids);
	df_array_free(&devices);

	const dd_string absent = df_cs("mtp:ffff:ffff:no-such-device");
	df_array files;
	df_array_init(&files, sizeof(df_portable_file));
	(void)df_portable_device_files(absent, camera_folders_view(), &df_test_cancel, df_test_cancel_gen, &files);
	df_expect_bool_eq(t, true, files.count == 0, "a device that is not there lists nothing", __FILE__, __LINE__);
	df_array_free(&files);

	const dd_string folder = df_test_temps_next_folder(df_cs("mtp"), dd_slice_of(fixture_buffers->folder_buf, sizeof fixture_buffers->folder_buf));
	const dd_string destination = combine_path(folder, df_cs("never.jpg"), dd_slice_of(fixture_buffers->dst_buf, sizeof fixture_buffers->dst_buf));
	const df_portable_copy cp = {df_cs("3"), destination, 0, 0};
	df_portable_copy_result_init(&fixture_buffers->copied);
	(void)df_copy_from_portable_device(absent, (df_portable_copy_view){&cp, 1}, &df_test_cancel, df_test_cancel_gen,
	                                   NULL, NULL, &fixture_buffers->copied);
	df_expect_bool_eq(t, true, df_file_op_result_failed(&fixture_buffers->copied.stopped), "and copies nothing", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_buffers->copied.copied.count == 0 && fixture_buffers->copied.unreadable.count == 0, "or says it did", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, path_exists_now(destination), "and no file is made", __FILE__, __LINE__);
	df_portable_copy_result_free(&fixture_buffers->copied);
	dd_free(t->alloc, fixture_buffers, sizeof *fixture_buffers);
}

static const dd_test_case platform_linux_mtp_cases[] = {
	{"Should list devices by friendly name or maker and model",
	 should_list_devices_by_friendly_name_or_maker_and_model},
	{"Should give a device one id whichever port it is in", should_give_a_device_one_id_whichever_port_it_is_in},
	{"Should tell devices with no serial number by where they are",
	 should_tell_devices_with_no_serial_number_by_where_they_are},
	{"Should find only the device an id names", should_find_only_the_device_an_id_names},
	{"Should walk the top folders of every storage", should_walk_the_top_folders_of_every_storage},
	{"Should keep a name with a separator as one step of a path",
	 should_keep_a_name_with_a_separator_as_one_step_of_a_path},
	{"Should stop a walk when cancelled", should_stop_a_walk_when_cancelled},
	{"Should skip a folder the device will not list and stop at a device that is gone",
	 should_skip_a_folder_the_device_will_not_list_and_stop_at_a_device_that_is_gone},
	{"Should copy through a staged name and rename it into place",
	 should_copy_through_a_staged_name_and_rename_it_into_place},
	{"Should not replace a destination that exists", should_not_replace_a_destination_that_exists},
	{"Should pass over a file the device will not give up", should_pass_over_a_file_the_device_will_not_give_up},
	{"Should stop a copy when the device is lost or a file cannot be written",
	 should_stop_a_copy_when_the_device_is_lost_or_a_file_cannot_be_written},
	{"Should cancel a copy and leave nothing behind", should_cancel_a_copy_and_leave_nothing_behind},
	{"Should say when another program holds a device", should_say_when_another_program_holds_a_device},
	{"Should say why a listed device cannot be read", should_say_why_a_listed_device_cannot_be_read},
	{"Should answer when no device is attached", should_answer_when_no_device_is_attached},
	{"Should serialise access to one device", should_serialise_access_to_one_device},
	{"Should list a device a copy holds without waiting for the copy",
	 should_list_a_device_a_copy_holds_without_waiting_for_it},
	{"Should stop waiting for a held device when cancelled", should_stop_waiting_for_a_held_device_when_cancelled},
	{"Should read how libmtp reports a failed transfer", should_read_how_libmtp_reports_a_failed_transfer},
	{"Should answer with libmtp when no device is attached", should_answer_with_libmtp_when_no_device_is_attached},
};

const dd_test_suite df_test_platform_linux_mtp_suite = {
	"platform_linux_mtp",
	platform_linux_mtp_cases,
	sizeof platform_linux_mtp_cases / sizeof platform_linux_mtp_cases[0],
};

#endif
