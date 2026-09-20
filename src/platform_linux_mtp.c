// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Phones and cameras a cable connects as MTP or PTP devices rather than as drives, listed, walked under their
// camera folders and copied from as the Windows backend's portable devices are. The logic is here, over the
// df_mtp_backend of platform_linux_mtp_internal.h that libmtp implements. A device is named by its USB ids and serial
// number; each call opens what it needs and lets it go, and this process lets one call hold a device at a time, since
// libmtp shares neither a device between threads nor its USB interface between handles.

#include "platform_linux_mtp_internal.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/system.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* ---- Device registry ----------------------------------------------------------------------------------------- */

typedef struct df_mtp_known_entry
{
	df_mtp_location where;
	df_portable_device device;
} df_mtp_known_entry;

/* What this process holds of the devices. A call for a device that another call has open waits for it, and a
   listing, which must not wait on a copy that may last minutes, asks the registry what it last saw of the device. */
typedef struct df_mtp_registry
{
	sys_mutex mutex;
	sys_event released;
	bool event_ready;
	df_array held;  /* df_mtp_location */
	df_array known; /* df_mtp_known_entry */
} df_mtp_registry;

/* Never destroyed: a worker still holding a device when the process ends must find it standing. */
static df_mtp_registry mtp_registry;

static void registry_ensure_init(void)
{
	if (mtp_registry.held.stride == 0)
	{
		df_array_init(&mtp_registry.held, sizeof(df_mtp_location));
		df_array_init(&mtp_registry.known, sizeof(df_mtp_known_entry));
	}
	if (!mtp_registry.event_ready)
	{
		if (sys_event_init(&mtp_registry.released, false, false, NULL) == DD_OK)
		{
			mtp_registry.event_ready = true;
		}
	}
}

static bool registry_is_held(df_mtp_location where)
{
	for (size_t i = 0; i < mtp_registry.held.count; ++i)
	{
		const df_mtp_location* loc = (const df_mtp_location*)df_array_at(&mtp_registry.held, i);
		if (df_mtp_location_eq(*loc, where))
		{
			return true;
		}
	}
	return false;
}

static void registry_release(df_mtp_location where)
{
	sys_mutex_lock_exclusive(&mtp_registry.mutex);
	for (size_t i = 0; i < mtp_registry.held.count; ++i)
	{
		const df_mtp_location* loc = (const df_mtp_location*)df_array_at(&mtp_registry.held, i);
		if (df_mtp_location_eq(*loc, where))
		{
			df_array_remove(&mtp_registry.held, i);
			break;
		}
	}
	const bool has_event = mtp_registry.event_ready;
	sys_mutex_unlock_exclusive(&mtp_registry.mutex);

	if (has_event)
	{
		sys_event_set(&mtp_registry.released);
	}
}

/* Waits while another call holds the device, and gives up when the token cancels. */
static bool registry_acquire(df_mtp_location where, const df_cancel* cancel, uint32_t cancel_gen)
{
	sys_mutex_lock_exclusive(&mtp_registry.mutex);
	registry_ensure_init();

	while (registry_is_held(where))
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			sys_mutex_unlock_exclusive(&mtp_registry.mutex);
			return false;
		}

		const bool has_event = mtp_registry.event_ready;
		sys_mutex_unlock_exclusive(&mtp_registry.mutex);

		if (has_event)
		{
			(void)sys_event_wait(&mtp_registry.released, 50);
		}
		else
		{
			sys_sleep_ms(50);
		}

		sys_mutex_lock_exclusive(&mtp_registry.mutex);
	}

	df_mtp_location* slot = (df_mtp_location*)df_array_push(&mtp_registry.held);
	if (slot != NULL)
	{
		*slot = where;
	}
	sys_mutex_unlock_exclusive(&mtp_registry.mutex);
	return slot != NULL;
}

static bool registry_try_acquire(df_mtp_location where)
{
	sys_mutex_lock_exclusive(&mtp_registry.mutex);
	registry_ensure_init();

	if (registry_is_held(where))
	{
		sys_mutex_unlock_exclusive(&mtp_registry.mutex);
		return false;
	}

	df_mtp_location* slot = (df_mtp_location*)df_array_push(&mtp_registry.held);
	if (slot != NULL)
	{
		*slot = where;
	}
	sys_mutex_unlock_exclusive(&mtp_registry.mutex);
	return slot != NULL;
}

static void registry_remember(df_mtp_location where, df_portable_device device)
{
	sys_mutex_lock_exclusive(&mtp_registry.mutex);
	registry_ensure_init();

	for (size_t i = 0; i < mtp_registry.known.count; ++i)
	{
		df_mtp_known_entry* entry = (df_mtp_known_entry*)df_array_at(&mtp_registry.known, i);
		if (df_mtp_location_eq(entry->where, where))
		{
			entry->device = device;
			sys_mutex_unlock_exclusive(&mtp_registry.mutex);
			return;
		}
	}

	df_mtp_known_entry* added = (df_mtp_known_entry*)df_array_push(&mtp_registry.known);
	if (added != NULL)
	{
		added->where = where;
		added->device = device;
	}
	sys_mutex_unlock_exclusive(&mtp_registry.mutex);
}

static bool registry_recall(df_mtp_location where, df_portable_device* out)
{
	sys_mutex_lock_exclusive(&mtp_registry.mutex);
	registry_ensure_init();

	for (size_t i = 0; i < mtp_registry.known.count; ++i)
	{
		const df_mtp_known_entry* entry = (const df_mtp_known_entry*)df_array_at(&mtp_registry.known, i);
		if (df_mtp_location_eq(entry->where, where))
		{
			*out = entry->device;
			sys_mutex_unlock_exclusive(&mtp_registry.mutex);
			return true;
		}
	}

	sys_mutex_unlock_exclusive(&mtp_registry.mutex);
	return false;
}

/* ---- Device id & naming -------------------------------------------------------------------------------------- */

/* What an id names: the model by its USB ids and the one device by its serial number or, where it has none, the
   place it is plugged in. */
typedef struct df_mtp_device_key
{
	uint16_t vendor_id;
	uint16_t product_id;
	dd_string serial;
	df_mtp_location location;
} df_mtp_device_key;

static bool device_key_matches(const df_mtp_device_key* key, const df_mtp_raw_device* raw)
{
	return raw->vendor_id == key->vendor_id && raw->product_id == key->product_id &&
	       (key->serial.len > 0 || df_mtp_location_eq(raw->location, key->location));
}

static dd_string make_id(const df_mtp_raw_device* raw, dd_string serial)
{
	char buf[DF_LINE_CAP];
	if (serial.len > 0)
	{
		snprintf(buf, sizeof buf, "mtp:%04x:%04x:%.*s", (uint32_t)raw->vendor_id, (uint32_t)raw->product_id,
		         (int)serial.len, (const char*)serial.p);
	}
	else
	{
		snprintf(buf, sizeof buf, "mtp:%04x:%04x@%" PRIu32 ".%" PRIu32, (uint32_t)raw->vendor_id,
		         (uint32_t)raw->product_id, raw->location.bus, raw->location.device);
	}
	return df_intern(dd_string_cstr(buf));
}

static bool take_number(dd_string text, uint32_t* value)
{
	if (text.len == 0)
	{
		return false;
	}
	uint64_t acc = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c < '0' || c > '9')
		{
			return false;
		}
		acc = acc * 10 + (uint64_t)(c - '0');
		if (acc > UINT32_MAX)
		{
			return false;
		}
	}
	*value = (uint32_t)acc;
	return true;
}

/* Four hexadecimal digits, which a USB id always is. */
static bool take_usb_id(dd_string* text, uint16_t* value)
{
	if (text->len < 4)
	{
		return false;
	}
	uint32_t acc = 0;
	for (size_t i = 0; i < 4; ++i)
	{
		const uint8_t c = text->p[i];
		uint32_t digit = 0;
		if (c >= '0' && c <= '9')
		{
			digit = (uint32_t)(c - '0');
		}
		else if (c >= 'a' && c <= 'f')
		{
			digit = (uint32_t)(c - 'a' + 10);
		}
		else if (c >= 'A' && c <= 'F')
		{
			digit = (uint32_t)(c - 'A' + 10);
		}
		else
		{
			return false;
		}
		acc = (acc << 4) | digit;
	}
	*value = (uint16_t)acc;
	text->p += 4;
	text->len -= 4;
	return true;
}

static bool parse_id(dd_string id, df_mtp_device_key* key)
{
	memset(key, 0, sizeof *key);
	const dd_string prefix = df_cs("mtp:");
	if (id.len < prefix.len || memcmp(id.p, prefix.p, prefix.len) != 0)
	{
		return false;
	}
	id.p += prefix.len;
	id.len -= prefix.len;

	if (!take_usb_id(&id, &key->vendor_id) || id.len == 0 || id.p[0] != ':')
	{
		return false;
	}
	id.p += 1;
	id.len -= 1;

	if (!take_usb_id(&id, &key->product_id) || id.len == 0)
	{
		return false;
	}

	if (id.p[0] == ':')
	{
		key->serial.p = id.p + 1;
		key->serial.len = id.len - 1;
		return key->serial.len > 0;
	}

	if (id.p[0] != '@')
	{
		return false;
	}

	size_t dot = id.len;
	for (size_t i = 1; i < id.len; ++i)
	{
		if (id.p[i] == '.')
		{
			dot = i;
			break;
		}
	}
	if (dot == id.len)
	{
		return false;
	}

	const dd_string bus_str = {id.p + 1, dot - 1};
	const dd_string dev_str = {id.p + dot + 1, id.len - dot - 1};
	return take_number(bus_str, &key->location.bus) && take_number(dev_str, &key->location.device);
}

/* Devices that have no serial number report an empty one or a run of zeros, which would name every such device
   alike. */
static dd_string meaningful_serial(dd_string serial)
{
	const dd_string text = txt_str_trim(serial);
	bool all_zero = true;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] != '0')
		{
			all_zero = false;
			break;
		}
	}
	return all_zero ? df_string_empty() : text;
}

/* What a device is called: its friendly name, else its maker and model, which are named for the maker once. */
static dd_string make_name(dd_string friendly, dd_string maker, dd_string model)
{
	friendly = txt_str_trim(friendly);
	maker = txt_str_trim(maker);
	model = txt_str_trim(model);

	if (friendly.len > 0)
	{
		return df_intern(friendly);
	}
	if (maker.len == 0)
	{
		return df_intern(model);
	}
	if (model.len >= maker.len)
	{
		const dd_string model_prefix = {model.p, maker.len};
		if (txt_icmp(model_prefix, maker) == 0)
		{
			return df_intern(model);
		}
	}
	if (model.len == 0)
	{
		return df_intern(maker);
	}

	char buf[DF_LINE_CAP];
	snprintf(buf, sizeof buf, "%.*s %.*s", (int)maker.len, (const char*)maker.p, (int)model.len, (const char*)model.p);
	return df_intern(dd_string_cstr(buf));
}

typedef struct listed_device
{
	dd_string id;
	dd_string name;
	dd_string serial;
} listed_device;

/* What is known of a device without opening it: its place, and the names libmtp's table gives its model. */
static listed_device describe_unopened(const df_mtp_raw_device* raw)
{
	listed_device res;
	res.id = make_id(raw, df_string_empty());
	res.name = make_name(df_string_empty(), raw->vendor, raw->product);
	res.serial = df_string_empty();
	return res;
}

static listed_device describe_device(const df_mtp_raw_device* raw, const df_mtp_device* device)
{
	listed_device res;
	res.serial = meaningful_serial(device->vt->serial(device->ctx));
	res.id = make_id(raw, res.serial);
	res.name = make_name(device->vt->friendly_name(device->ctx), device->vt->manufacturer(device->ctx),
	                     device->vt->model(device->ctx));
	if (res.name.len == 0)
	{
		res.name = describe_unopened(raw).name;
	}
	return res;
}

static dd_string open_failure_text(df_mtp_open_failure failure)
{
	switch (failure)
	{
	case DF_MTP_OPEN_BUSY:
		return df_cs("The device is in use by another program, such as the file manager, or is locked. Close or "
		             "unmount it there, unlock the phone, and try again.");
	case DF_MTP_OPEN_DENIED: return df_cs("The device could not be opened because this account may not use it.");
	case DF_MTP_OPEN_GONE: break;
	}

	return df_cs("The device could not be opened. It may be locked or disconnected.");
}

/* What the log says of a device that would not open: the user's text is for the user. */
static void log_open_failure(df_mtp_open_failure failure)
{
	const char* why = "not there";
	switch (failure)
	{
	case DF_MTP_OPEN_BUSY: why = "in use by another program, or locked"; break;
	case DF_MTP_OPEN_DENIED: why = "no permission"; break;
	case DF_MTP_OPEN_GONE: why = "not there"; break;
	}

	char msg[128];
	snprintf(msg, sizeof msg, "Could not open a portable device (%s)", why);
	df_log(df_cs("log_open_failure"), dd_string_cstr(msg));
}

static void set_failure(df_file_op_result* result, dd_string message)
{
	memset(result, 0, sizeof *result);
	result->code = DF_FILE_OP_FAILED;
	(void)df_text_copy(dd_slice_of(result->error_message, sizeof result->error_message), message);
}

/* ---- Listing ------------------------------------------------------------------------------------------------- */

static df_portable_device list_one(const df_mtp_backend* backend, const df_mtp_raw_device* raw)
{
	/* Another call has it open, which a second open would only fail or wait on: say what that call found. */
	if (!registry_try_acquire(raw->location))
	{
		df_portable_device known;
		if (registry_recall(raw->location, &known))
		{
			return known;
		}
		const listed_device unopened = describe_unopened(raw);
		df_portable_device res = {unopened.id, unopened.name, df_string_empty()};
		return res;
	}

	const df_mtp_open_result opened = backend->vt->open(backend->ctx, raw);

	/* One that will not open - a phone still locked, or held by the file manager - is still offered, with why,
	   since that is the moment to say what to do about it. */
	if (opened.device.vt == NULL)
	{
		registry_release(raw->location);
		log_open_failure(opened.failure);
		const listed_device unopened = describe_unopened(raw);
		df_portable_device res = {unopened.id, unopened.name, df_intern(open_failure_text(opened.failure))};
		return res;
	}

	const listed_device listed = describe_device(raw, &opened.device);
	opened.device.vt->destroy(opened.device.ctx);
	registry_release(raw->location);

	df_portable_device res = {listed.id, listed.name, df_string_empty()};
	registry_remember(raw->location, res);
	return res;
}

static dd_status list_devices(const df_mtp_backend* backend, df_array* out)
{
	df_array raw_list;
	df_array_init(&raw_list, sizeof(df_mtp_raw_device));
	const dd_status st = backend->vt->detect(backend->ctx, &raw_list);
	if (st != DD_OK)
	{
		df_array_free(&raw_list);
		return st;
	}

	for (size_t i = 0; i < raw_list.count; ++i)
	{
		const df_mtp_raw_device* raw = (const df_mtp_raw_device*)df_array_at(&raw_list, i);
		df_portable_device listed = list_one(backend, raw);

		/* Two devices of one model that report one serial number are told apart by where they are. */
		for (size_t j = 0; j < out->count; ++j)
		{
			const df_portable_device* existing = (const df_portable_device*)df_array_at(out, j);
			if (dd_string_eq(existing->id, listed.id))
			{
				listed.id = make_id(raw, df_string_empty());
				break;
			}
		}

		df_portable_device* slot = (df_portable_device*)df_array_push(out);
		if (slot == NULL)
		{
			df_array_free(&raw_list);
			return DD_NO_MEMORY;
		}
		*slot = listed;
	}

	df_array_free(&raw_list);
	return DD_OK;
}

/* ---- Session opening ----------------------------------------------------------------------------------------- */

typedef struct held_device
{
	df_mtp_location where;
	bool has_claim;
	df_mtp_device device;
} held_device;

static void held_device_close(held_device* h)
{
	if (h->device.vt != NULL)
	{
		h->device.vt->destroy(h->device.ctx);
		h->device.vt = NULL;
		h->device.ctx = NULL;
	}
	if (h->has_claim)
	{
		registry_release(h->where);
		h->has_claim = false;
	}
}

typedef struct opening_result
{
	held_device held;
	df_mtp_open_failure why;
	bool cancelled;
} opening_result;

/* Opens the device an id names, waiting for any other call of this process that has it. */
static opening_result open_session(const df_mtp_backend* backend, dd_string id, const df_cancel* cancel,
                                   uint32_t cancel_gen)
{
	opening_result result;
	memset(&result, 0, sizeof result);
	result.why = DF_MTP_OPEN_GONE;

	df_mtp_device_key key;
	if (!parse_id(id, &key))
	{
		return result;
	}

	df_array raw_list;
	df_array_init(&raw_list, sizeof(df_mtp_raw_device));
	if (backend->vt->detect(backend->ctx, &raw_list) != DD_OK)
	{
		df_array_free(&raw_list);
		return result;
	}

	for (size_t i = 0; i < raw_list.count; ++i)
	{
		const df_mtp_raw_device* raw = (const df_mtp_raw_device*)df_array_at(&raw_list, i);
		if (!device_key_matches(&key, raw))
		{
			continue;
		}

		if (!registry_acquire(raw->location, cancel, cancel_gen))
		{
			result.cancelled = true;
			df_array_free(&raw_list);
			return result;
		}

		const df_mtp_open_result opened = backend->vt->open(backend->ctx, raw);
		if (opened.device.vt == NULL)
		{
			registry_release(raw->location);
			log_open_failure(opened.failure);
			if (opened.failure > result.why)
			{
				result.why = opened.failure;
			}
			continue;
		}

		const listed_device listed = describe_device(raw, &opened.device);
		const df_portable_device remembered = {listed.id, listed.name, df_string_empty()};
		registry_remember(raw->location, remembered);

		/* An id made of a serial number names the device that reports it, and one made of a place, what is there. */
		if (key.serial.len > 0 && (listed.serial.p == NULL || !dd_string_eq(listed.serial, key.serial)))
		{
			opened.device.vt->destroy(opened.device.ctx);
			registry_release(raw->location);
			continue;
		}

		result.held.where = raw->location;
		result.held.has_claim = true;
		result.held.device = opened.device;
		df_array_free(&raw_list);
		return result;
	}

	df_array_free(&raw_list);
	return result;
}

/* ---- Walking files ------------------------------------------------------------------------------------------- */

/* A name as one step of a path: the device's own separators would make it several. */
static dd_string path_part(dd_string name, dd_slice_u8 out)
{
	const dd_string copied = df_text_copy(out, name);
	for (size_t i = 0; i < copied.len; ++i)
	{
		if (txt_str_is_slash(out.p[i]))
		{
			out.p[i] = '_';
		}
	}
	return copied;
}

/* A date as file_attributes_t carries it, 100 ns ticks since 1601 UTC, from seconds since 1970; 0 for none. */
static uint64_t ticks_from(int64_t seconds)
{
	if (seconds <= 0)
	{
		return 0;
	}
	return (uint64_t)seconds * UINT64_C(10000000) + UINT64_C(116444736000000000);
}

static bool is_top_folder_named(dd_view_string top_folders, dd_string name)
{
	for (size_t i = 0; i < top_folders.len; ++i)
	{
		if (df_text_ieq(name, top_folders.p[i]))
		{
			return true;
		}
	}
	return false;
}

/* The children of a folder; a folder the device would not list gives none, and says so to the log. lost is set
   when the device is no longer there to ask. */
static df_mtp_listing read_folder(const df_mtp_device* device, uint32_t storage, uint32_t folder, bool* lost)
{
	const df_mtp_listing listing = device->vt->children(device->ctx, storage, folder);
	if (!df_mtp_result_ok(&listing.result))
	{
		char msg[DF_LINE_CAP];
		const dd_slice_u8 buffer = dd_slice_of(msg, sizeof msg);
		(void)df_text_copy(buffer, df_cs("Could not list a folder of a portable device ("));
		(void)df_text_append(buffer, df_cs(listing.result.detail));
		df_log(df_cs("read_folder"), df_text_append(buffer, df_cs(")")));
		if (listing.result.error == DF_MTP_ERROR_LOST)
		{
			*lost = true;
		}
	}
	return listing;
}

typedef struct folder_to_walk
{
	uint32_t storage;
	uint32_t id;
	dd_string path; /* interned */
} folder_to_walk;

/* parent/name into out. A path too long to hold whole is logged and false: cut short, it would name another folder. */
static bool folder_path(char* out, size_t cap, dd_string parent, dd_string name)
{
	const int n = snprintf(out, cap, "%.*s/%.*s", (int)parent.len, (const char*)parent.p, (int)name.len,
	                       (const char*)name.p);
	if (n >= 0 && (size_t)n < cap)
	{
		return true;
	}
	df_log(df_cs("list_files"), df_cs("Skipped a portable device folder whose path is too long"));
	return false;
}

static dd_status list_files(const df_mtp_device* device, dd_view_string top_folders, const df_cancel* cancel,
                            uint32_t cancel_gen, df_array* out)
{
	df_array storages;
	df_array_init(&storages, sizeof(df_mtp_storage));
	dd_status st = device->vt->storages(device->ctx, &storages);
	if (st != DD_OK)
	{
		df_array_free(&storages);
		return st;
	}

	df_array folders;
	df_array_init(&folders, sizeof(folder_to_walk));
	bool lost = false;

	for (size_t i = 0; i < storages.count; ++i)
	{
		if (lost || df_cancelled(cancel, cancel_gen))
		{
			break;
		}

		const df_mtp_storage* storage = (const df_mtp_storage*)df_array_at(&storages, i);
		char storage_buf[DF_NAME_CAP];
		dd_string storage_name = df_cs("Storage");
		if (storage->name.len > 0)
		{
			storage_name = path_part(storage->name, dd_slice_of(storage_buf, sizeof storage_buf));
		}

		df_mtp_listing top_list = read_folder(device, storage->id, DF_MTP_ROOT_FOLDER, &lost);
		if (top_list.result.error == DF_MTP_ERROR_LOCAL)
		{
			df_array_free(&top_list.objects);
			df_array_free(&folders);
			df_array_free(&storages);
			return DD_NO_MEMORY;
		}
		for (size_t j = 0; j < top_list.objects.count; ++j)
		{
			if (df_cancelled(cancel, cancel_gen))
			{
				break;
			}
			const df_mtp_object* top = (const df_mtp_object*)df_array_at(&top_list.objects, j);
			if (top->is_folder && is_top_folder_named(top_folders, top->name))
			{
				char top_buf[DF_NAME_CAP];
				const dd_string top_part = path_part(top->name, dd_slice_of(top_buf, sizeof top_buf));
				char combined[DF_PATH_CAP];
				if (!folder_path(combined, sizeof combined, storage_name, top_part))
				{
					continue;
				}
				folder_to_walk* fw = (folder_to_walk*)df_array_push(&folders);
				if (fw == NULL)
				{
					df_array_free(&top_list.objects);
					df_array_free(&folders);
					df_array_free(&storages);
					return DD_NO_MEMORY;
				}
				fw->storage = storage->id;
				fw->id = top->id;
				fw->path = df_intern(dd_string_cstr(combined));
			}
		}
		df_array_free(&top_list.objects);
	}

	df_array_free(&storages);

	while (folders.count > 0 && !lost && !df_cancelled(cancel, cancel_gen))
	{
		const folder_to_walk folder = *(const folder_to_walk*)df_array_last(&folders);
		df_array_remove(&folders, folders.count - 1);

		df_mtp_listing children = read_folder(device, folder.storage, folder.id, &lost);
		if (children.result.error == DF_MTP_ERROR_LOCAL)
		{
			df_array_free(&children.objects);
			df_array_free(&folders);
			return DD_NO_MEMORY;
		}
		for (size_t i = 0; i < children.objects.count; ++i)
		{
			if (df_cancelled(cancel, cancel_gen))
			{
				break;
			}
			const df_mtp_object* child = (const df_mtp_object*)df_array_at(&children.objects, i);
			if (child->is_folder)
			{
				char part_buf[DF_NAME_CAP];
				const dd_string part = path_part(child->name, dd_slice_of(part_buf, sizeof part_buf));
				char combined[DF_PATH_CAP];
				if (!folder_path(combined, sizeof combined, folder.path, part))
				{
					continue;
				}
				folder_to_walk* fw = (folder_to_walk*)df_array_push(&folders);
				if (fw == NULL)
				{
					df_array_free(&children.objects);
					df_array_free(&folders);
					return DD_NO_MEMORY;
				}
				fw->storage = folder.storage;
				fw->id = child->id;
				fw->path = df_intern(dd_string_cstr(combined));
			}
			else if (child->name.len > 0)
			{
				char id_buf[32];
				snprintf(id_buf, sizeof id_buf, "%" PRIu32, child->id);
				df_portable_file* rec = (df_portable_file*)df_array_push(out);
				if (rec == NULL)
				{
					df_array_free(&children.objects);
					df_array_free(&folders);
					return DD_NO_MEMORY;
				}
				rec->id = df_intern(dd_string_cstr(id_buf));
				rec->folder = folder.path;
				rec->name = child->name;
				rec->size = child->size;
				rec->modified = ticks_from(child->modified);
				rec->created = 0;
			}
		}
		df_array_free(&children.objects);
	}

	df_array_free(&folders);
	return DD_OK;
}

/* ---- Copying ------------------------------------------------------------------------------------------------- */

static dd_status ensure_folder_exists(dd_string folder, dd_error* err)
{
	if (folder.len == 0)
	{
		return DD_OK;
	}

	sys_file_info info;
	if (sys_path_info(folder, &info, NULL) == DD_OK)
	{
		return info.kind == SYS_KIND_DIRECTORY ? DD_OK : DD_NOT_DIRECTORY;
	}

	const dd_string parent = sys_path_folder(folder);
	if (parent.len > 0 && parent.len < folder.len)
	{
		const dd_status pst = ensure_folder_exists(parent, err);
		if (pst != DD_OK)
		{
			return pst;
		}
	}

	const dd_status cst = sys_dir_create(folder, err);
	return cst == DD_EXISTS ? DD_OK : cst;
}

static bool path_exists(dd_string path)
{
	sys_file_info info;
	return sys_path_info(path, &info, NULL) == DD_OK;
}

/* A name beside the destination, taken now so that no other file is, and the file libmtp then finds there to write
   has the mode a file made here has, which libmtp's own would not give it. Empty where none can be made. */
static dd_string reserve_stage(dd_string folder, dd_slice_u8 out)
{
	for (int attempt = 0; attempt < 64; ++attempt)
	{
		uint32_t random_val = 0;
		if (sys_random_bytes(dd_slice_of((uint8_t*)&random_val, sizeof random_val), NULL) != DD_OK)
		{
			random_val = (uint32_t)attempt;
		}

		char name_buf[128];
		snprintf(name_buf, sizeof name_buf, ".diffractor-stage-%08" PRIx32 "-%08" PRIx32 ".tmp", (uint32_t)getpid(),
		         random_val);

		char stage_buf[DF_PATH_CAP];
		const int n = snprintf(stage_buf, sizeof stage_buf, "%.*s/%s", (int)folder.len, (const char*)folder.p,
		                       name_buf);
		if (n <= 0 || (size_t)n >= sizeof stage_buf)
		{
			break;
		}

		sys_file f;
		memset(&f, 0, sizeof f);
		sys_open_mode mode;
		memset(&mode, 0, sizeof mode);
		mode.access = SYS_ACCESS_WRITE;
		mode.disposition = SYS_CREATE_NEW;
		mode.share = SYS_SHARE_ALL;

		const dd_string stage = dd_string_cstr(stage_buf);
		const dd_status st = sys_file_open(stage, mode, &f, NULL);
		if (st == DD_OK)
		{
			sys_file_close(&f);
			return df_text_copy(out, stage);
		}
		if (st != DD_EXISTS)
		{
			break;
		}
	}

	return df_string_empty();
}

static void discard_stage(dd_string stage)
{
	/* libmtp removes what it could not finish writing itself. */
	if (path_exists(stage))
	{
		(void)sys_path_delete(stage, NULL);
	}
}

static bool flush_to_volume(dd_string path)
{
	sys_file f;
	memset(&f, 0, sizeof f);
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ | SYS_ACCESS_WRITE;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;

	if (sys_file_open(path, mode, &f, NULL) != DD_OK)
	{
		return false;
	}
	const bool ok = sys_file_flush(&f, NULL) == DD_OK;
	sys_file_close(&f);
	return ok;
}

/* Puts a copied stage under its name: its bytes on the volume first, the device's time on it before it has its
   name, and the name only if nothing has taken it, since the destination must not exist. */
static void commit_stage(dd_string stage, const df_portable_copy* file, df_file_op_result* result)
{
	if (!flush_to_volume(stage))
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not write %.*s", (int)file->destination.len, (const char*)file->destination.p);
		set_failure(result, dd_string_cstr(msg));
		return;
	}

	/* A creation time cannot be set here, and either time stands in for the other where the device gave one alone. */
	const uint64_t when = file->modified != 0 ? file->modified : file->created;
	if (when != 0)
	{
		if (sys_path_set_times(stage, SYS_TIME_UNSET, (int64_t)when, SYS_TIME_UNSET, NULL) != DD_OK)
		{
			char msg[DF_MESSAGE_CAP];
			snprintf(msg, sizeof msg, "Could not stamp the device's time on %.*s", (int)file->destination.len,
			         (const char*)file->destination.p);
			df_log(df_cs("commit_stage"), dd_string_cstr(msg));
		}
	}

	if (sys_path_rename(stage, file->destination, NULL) == DD_OK)
	{
		memset(result, 0, sizeof *result);
		result->code = DF_FILE_OP_OK;
		return;
	}

	char msg[DF_MESSAGE_CAP];
	snprintf(msg, sizeof msg, "Could not create %.*s", (int)file->destination.len, (const char*)file->destination.p);
	set_failure(result, dd_string_cstr(msg));
}

typedef struct cancel_watch_ctx
{
	const df_cancel* cancel;
	uint32_t cancel_gen;
} cancel_watch_ctx;

static bool check_cancel_cb(void* ctx)
{
	const cancel_watch_ctx* w = (const cancel_watch_ctx*)ctx;
	return df_cancelled(w->cancel, w->cancel_gen);
}

typedef struct object_copy_result
{
	bool unread;
	df_file_op_result result;
} object_copy_result;

static void copy_object(const df_mtp_device* device, const df_portable_copy* file, const df_cancel* cancel,
                        uint32_t cancel_gen, object_copy_result* res)
{
	memset(res, 0, sizeof *res);

	const dd_string destination = file->destination;
	const dd_string dest_folder = sys_path_folder(destination);
	dd_error err;
	memset(&err, 0, sizeof err);

	if (ensure_folder_exists(dest_folder, &err) != DD_OK)
	{
		set_failure(&res->result, err.text[0] != '\0' ? dd_string_cstr(err.text) : df_cs("Could not create folder"));
		return;
	}

	uint32_t object = 0;
	if (!take_number(file->id, &object))
	{
		const dd_string name = sys_path_file_name(destination);
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not read %.*s from the device (it holds no such file)", (int)name.len,
		         (const char*)name.p);
		res->unread = true;
		set_failure(&res->result, dd_string_cstr(msg));
		return;
	}

	if (path_exists(destination))
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not create %.*s", (int)destination.len, (const char*)destination.p);
		set_failure(&res->result, dd_string_cstr(msg));
		return;
	}

	char stage_buf[DF_PATH_CAP];
	const dd_string stage = reserve_stage(dest_folder, dd_slice_of(stage_buf, sizeof stage_buf));
	if (stage.len == 0)
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not create %.*s", (int)destination.len, (const char*)destination.p);
		set_failure(&res->result, dd_string_cstr(msg));
		return;
	}

	cancel_watch_ctx watch = {cancel, cancel_gen};
	const df_mtp_result copied = device->vt->get_file(device->ctx, object, stage, check_cancel_cb, &watch);

	switch (copied.error)
	{
	case DF_MTP_ERROR_NONE: commit_stage(stage, file, &res->result); break;
	case DF_MTP_ERROR_CANCELLED: res->result.code = DF_FILE_OP_CANCELLED; break;
	case DF_MTP_ERROR_REFUSED:
	{
		const dd_string name = sys_path_file_name(destination);
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not read %.*s from the device (%s)", (int)name.len, (const char*)name.p,
		         copied.detail[0] != '\0' ? copied.detail : "it would not give it up");
		res->unread = true;
		set_failure(&res->result, dd_string_cstr(msg));
		break;
	}
	case DF_MTP_ERROR_LOST:
		set_failure(&res->result, df_cs("The device was disconnected or stopped answering."));
		break;
	case DF_MTP_ERROR_LOCAL:
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not write %.*s", (int)destination.len, (const char*)destination.p);
		set_failure(&res->result, dd_string_cstr(msg));
		break;
	}
	}

	if (!df_mtp_result_ok(&copied) && copied.error != DF_MTP_ERROR_CANCELLED)
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "%.*s: %s", (int)destination.len, (const char*)destination.p, copied.detail);
		df_log(df_cs("copy_object"), dd_string_cstr(msg));
	}

	if (df_file_op_result_failed(&res->result))
	{
		discard_stage(stage);
	}
}

/* ---- Backend selection & public API -------------------------------------------------------------------------- */

static sys_mutex backend_mutex;
static const df_mtp_backend* installed_backend = NULL;

static const df_mtp_backend* current_backend(void)
{
	sys_mutex_lock_shared(&backend_mutex);
	const df_mtp_backend* b = installed_backend;
	sys_mutex_unlock_shared(&backend_mutex);
	return b != NULL ? b : df_mtp_libmtp_backend();
}

static void registry_reset(void)
{
	sys_mutex_lock_exclusive(&mtp_registry.mutex);
	df_array_free(&mtp_registry.held);
	df_array_free(&mtp_registry.known);
	if (mtp_registry.event_ready)
	{
		sys_event_destroy(&mtp_registry.released);
		mtp_registry.event_ready = false;
	}
	sys_mutex_unlock_exclusive(&mtp_registry.mutex);
}

void df_mtp_test_set_backend(const df_mtp_backend* backend)
{
	sys_mutex_lock_exclusive(&backend_mutex);
	installed_backend = backend;
	sys_mutex_unlock_exclusive(&backend_mutex);
	if (backend == NULL)
	{
		registry_reset();
	}
}

dd_status df_portable_devices(df_array* out)
{
	return list_devices(current_backend(), out);
}

dd_status df_portable_device_files(dd_string device_id, dd_view_string top_folders, const df_cancel* cancel,
                                   uint32_t cancel_gen, df_array* out)
{
	const df_mtp_backend* backend = current_backend();
	opening_result opened = open_session(backend, device_id, cancel, cancel_gen);
	if (!opened.held.has_claim)
	{
		return DD_OK;
	}

	const dd_status st = list_files(&opened.held.device, top_folders, cancel, cancel_gen, out);
	held_device_close(&opened.held);
	return st;
}

dd_status df_copy_from_portable_device(dd_string device_id, df_portable_copy_view files, const df_cancel* cancel,
                                       uint32_t cancel_gen, df_portable_progress_fn progress, void* progress_ctx,
                                       df_portable_copy_result* out)
{
	const df_mtp_backend* backend = current_backend();
	opening_result opened = open_session(backend, device_id, cancel, cancel_gen);

	if (!opened.held.has_claim)
	{
		if (opened.cancelled)
		{
			out->stopped.code = DF_FILE_OP_CANCELLED;
		}
		else
		{
			set_failure(&out->stopped, open_failure_text(opened.why));
		}
		return DD_OK;
	}

	if (files.len == 0)
	{
		held_device_close(&opened.held);
		return DD_OK;
	}
	const dd_allocator* alloc = df_alloc();
	object_copy_result* const copied = dd_alloc(alloc, sizeof *copied);
	if (copied == NULL)
	{
		held_device_close(&opened.held);
		return DD_NO_MEMORY;
	}
	dd_status status = DD_OK;

	for (size_t i = 0; i < files.len; ++i)
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			out->stopped.code = DF_FILE_OP_CANCELLED;
			break;
		}

		copy_object(&opened.held.device, &files.p[i], cancel, cancel_gen, copied);

		if (copied->unread)
		{
			df_portable_unreadable* u = (df_portable_unreadable*)df_array_push(&out->unreadable);
			if (u == NULL)
			{
				status = DD_NO_MEMORY;
				break;
			}
			u->index = i;
			df_text_copy(dd_slice_of(u->message, sizeof u->message), dd_string_cstr(copied->result.error_message));
		}
		else if (df_file_op_result_failed(&copied->result))
		{
			out->stopped = copied->result;
			break;
		}
		else
		{
			dd_string* c = (dd_string*)df_array_push(&out->copied);
			if (c == NULL)
			{
				status = DD_NO_MEMORY;
				break;
			}
			*c = df_intern(files.p[i].destination);
		}

		/* The device is held while this runs: a callback that asks for its files waits for itself. */
		if (progress != NULL)
		{
			progress(progress_ctx, i + 1);
		}
	}

	dd_free(alloc, copied, sizeof *copied);
	held_device_close(&opened.held);
	return status;
}
