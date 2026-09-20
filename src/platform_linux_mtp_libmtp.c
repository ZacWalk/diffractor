// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The libmtp-backed device behind the Linux portable-device logic: libmtp is started once, devices are
// detected and opened uncached, and read and copied from. It is the one file that includes libmtp, linked shared, and
// the part that only a real device exercises.

#include "platform_linux_mtp_internal.h"

#include "libdesktop/sys/sync.h"
#include "libdesktop/text/strings.h"

#include <libmtp.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

_Static_assert(DF_MTP_ROOT_FOLDER == LIBMTP_FILES_AND_FOLDERS_ROOT,
               "the logic asks for a storage's top by libmtp's number");

static sys_mutex libmtp_detect_mutex;
static bool libmtp_started = false;

/* A string libmtp allocated for the caller (freed with C free()). */
static dd_string take_libmtp_text(char* text)
{
	if (text == NULL)
	{
		return df_string_empty();
	}
	const dd_string trimmed = txt_str_trim(dd_string_cstr(text));
	const dd_string interned = df_intern(trimmed);
	free(text);
	return interned;
}

/* A string that stays libmtp's own. */
static dd_string borrowed_libmtp_text(const char* text)
{
	if (text == NULL)
	{
		return df_string_empty();
	}
	return df_intern(txt_str_trim(dd_string_cstr(text)));
}

static bool parse_hex4(dd_string s, uint32_t* out)
{
	if (s.len < 4)
	{
		return false;
	}
	uint32_t val = 0;
	for (size_t i = 0; i < 4; ++i)
	{
		const uint8_t c = s.p[i];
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
		val = (val << 4) | digit;
	}
	*out = val;
	return true;
}

/* The PTP layer's own codes for a transport that failed or timed out, as libmtp words them: "PTP Layer error 02ff". */
static bool is_transport_failure(const df_mtp_stack_entry* entry)
{
	switch (entry->number)
	{
	case LIBMTP_ERROR_USB_LAYER:
	case LIBMTP_ERROR_CONNECTING:
	case LIBMTP_ERROR_NO_DEVICE_ATTACHED: return true;
	case LIBMTP_ERROR_PTP_LAYER: break;
	default: return false;
	}

	const dd_string prefix = df_cs("PTP Layer error ");
	if (entry->text.len < prefix.len + 4 || memcmp(entry->text.p, prefix.p, prefix.len) != 0)
	{
		return false;
	}

	dd_string tail;
	tail.p = entry->text.p + prefix.len;
	tail.len = entry->text.len - prefix.len;

	uint32_t code = 0;
	if (!parse_hex4(tail, &code))
	{
		return false;
	}

	/* No device, a timeout, and an input or output error. */
	return code == 0x02f9 || code == 0x02fa || code == 0x02ff;
}

static bool any_transport_failure(df_mtp_stack_view stack)
{
	for (size_t i = 0; i < stack.len; ++i)
	{
		if (is_transport_failure(&stack.p[i]))
		{
			return true;
		}
	}
	return false;
}

static bool text_contains(dd_string haystack, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	if (haystack.len < needle.len)
	{
		return false;
	}
	const size_t limit = haystack.len - needle.len;
	for (size_t i = 0; i <= limit; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

df_mtp_result df_mtp_classify_libmtp_failure(df_mtp_stack_view stack, bool cancelled_by_caller)
{
	df_mtp_result result;
	memset(&result, 0, sizeof result);

	if (stack.len > 0)
	{
		df_text_copy(dd_slice_of(result.detail, sizeof result.detail), stack.p[stack.len - 1].text);
	}

	if (cancelled_by_caller)
	{
		result.error = DF_MTP_ERROR_CANCELLED;
		return result;
	}

	/* libmtp reports a destination it could not create or write as a cancelled transfer or a file it could not create. */
	bool is_local = false;
	const dd_string could_not_create = df_cs("Could not create file");
	for (size_t i = 0; i < stack.len; ++i)
	{
		if (stack.p[i].number == LIBMTP_ERROR_CANCELLED || text_contains(stack.p[i].text, could_not_create))
		{
			is_local = true;
			break;
		}
	}

	if (is_local)
	{
		result.error = DF_MTP_ERROR_LOCAL;
	}
	else if (any_transport_failure(stack))
	{
		result.error = DF_MTP_ERROR_LOST;
	}
	else
	{
		result.error = DF_MTP_ERROR_REFUSED;
	}

	return result;
}

/* What a transfer reports as it goes: libmtp asks, as the data arrives, whether to go on. */
typedef struct transfer_watch
{
	df_mtp_cancel_fn cancel;
	void* cancel_ctx;
	bool cancelled;
} transfer_watch;

static int watch_transfer(const uint64_t sent, const uint64_t total, const void* data)
{
	(void)sent;
	(void)total;
	transfer_watch* watch = (transfer_watch*)(uintptr_t)data;
	if (watch->cancel == NULL || !watch->cancel(watch->cancel_ctx))
	{
		return 0;
	}

	watch->cancelled = true;
	return 1;
}

typedef struct libmtp_device_ctx
{
	LIBMTP_mtpdevice_t* device;
	const dd_allocator* alloc;
} libmtp_device_ctx;

/* What libmtp has kept of the calls that went wrong, which it keeps until asked to forget. */
static void take_device_errors(LIBMTP_mtpdevice_t* device, df_array* out)
{
	for (const LIBMTP_error_t* entry = LIBMTP_Get_Errorstack(device); entry != NULL; entry = entry->next)
	{
		df_mtp_stack_entry* item = (df_mtp_stack_entry*)df_array_push(out);
		if (item != NULL)
		{
			item->number = (int32_t)entry->errornumber;
			item->text = entry->error_text != NULL ? df_intern(dd_string_cstr(entry->error_text)) : df_string_empty();
		}
	}

	LIBMTP_Clear_Errorstack(device);
}

static void libmtp_dev_destroy(void* ctx)
{
	libmtp_device_ctx* self = (libmtp_device_ctx*)ctx;
	if (self == NULL)
	{
		return;
	}
	if (self->device != NULL)
	{
		LIBMTP_Release_Device(self->device);
	}
	dd_free(self->alloc, self, sizeof *self);
}

static dd_string libmtp_dev_friendly_name(void* ctx)
{
	libmtp_device_ctx* self = (libmtp_device_ctx*)ctx;
	const dd_string result = take_libmtp_text(LIBMTP_Get_Friendlyname(self->device));
	LIBMTP_Clear_Errorstack(self->device);
	return result;
}

static dd_string libmtp_dev_manufacturer(void* ctx)
{
	libmtp_device_ctx* self = (libmtp_device_ctx*)ctx;
	return take_libmtp_text(LIBMTP_Get_Manufacturername(self->device));
}

static dd_string libmtp_dev_model(void* ctx)
{
	libmtp_device_ctx* self = (libmtp_device_ctx*)ctx;
	return take_libmtp_text(LIBMTP_Get_Modelname(self->device));
}

static dd_string libmtp_dev_serial(void* ctx)
{
	libmtp_device_ctx* self = (libmtp_device_ctx*)ctx;
	return take_libmtp_text(LIBMTP_Get_Serialnumber(self->device));
}

static dd_status libmtp_dev_storages(void* ctx, df_array* out)
{
	libmtp_device_ctx* self = (libmtp_device_ctx*)ctx;

	/* A device that gave no storage on opening is asked once more. */
	if (self->device->storage == NULL)
	{
		(void)LIBMTP_Get_Storage(self->device, LIBMTP_STORAGE_SORTBY_NOTSORTED);
	}

	for (const LIBMTP_devicestorage_t* storage = self->device->storage; storage != NULL; storage = storage->next)
	{
		dd_string name = borrowed_libmtp_text(storage->StorageDescription);
		if (name.len == 0)
		{
			name = borrowed_libmtp_text(storage->VolumeIdentifier);
		}
		df_mtp_storage* rec = (df_mtp_storage*)df_array_push(out);
		if (rec == NULL)
		{
			LIBMTP_Clear_Errorstack(self->device);
			return DD_NO_MEMORY;
		}
		rec->id = storage->id;
		rec->name = name;
	}

	LIBMTP_Clear_Errorstack(self->device);
	return DD_OK;
}

static df_mtp_listing libmtp_dev_children(void* ctx, uint32_t storage_id, uint32_t folder_id)
{
	libmtp_device_ctx* self = (libmtp_device_ctx*)ctx;
	df_mtp_listing result;
	memset(&result, 0, sizeof result);
	df_array_init(&result.objects, sizeof(df_mtp_object));

	LIBMTP_Clear_Errorstack(self->device);

	LIBMTP_file_t* file = LIBMTP_Get_Files_And_Folders(self->device, storage_id, folder_id);
	const bool listed = file != NULL;
	bool kept_all = true;

	while (file != NULL)
	{
		LIBMTP_file_t* const next = file->next;
		df_mtp_object* obj = (df_mtp_object*)df_array_push(&result.objects);
		if (obj != NULL)
		{
			obj->id = file->item_id;
			obj->name = file->filename != NULL ? df_intern(dd_string_cstr(file->filename)) : df_string_empty();
			obj->is_folder = file->filetype == LIBMTP_FILETYPE_FOLDER;
			obj->size = file->filesize;
			obj->modified = (int64_t)file->modificationdate;
		}
		else
		{
			kept_all = false;
		}
		LIBMTP_destroy_file_t(file);
		file = next;
	}

	/* An empty folder and a folder that would not list both give nothing, and only the second leaves an error;
	   the errors of a folder that listed are of files libmtp passed over. */
	df_array errors;
	df_array_init(&errors, sizeof(df_mtp_stack_entry));
	take_device_errors(self->device, &errors);

	if (!listed && errors.count > 0)
	{
		const df_mtp_stack_view view = {(const df_mtp_stack_entry*)errors.p, errors.count};
		result.result.error = any_transport_failure(view) ? DF_MTP_ERROR_LOST : DF_MTP_ERROR_REFUSED;
		df_text_copy(dd_slice_of(result.result.detail, sizeof result.result.detail), view.p[view.len - 1].text);
	}

	/* A listing missing what memory refused would pass for the whole folder, so none is given at all. */
	if (!kept_all)
	{
		df_array_free(&result.objects);
		df_array_init(&result.objects, sizeof(df_mtp_object));
		result.result.error = DF_MTP_ERROR_LOCAL;
		df_text_copy(dd_slice_of(result.result.detail, sizeof result.result.detail), df_cs("out of memory"));
	}

	df_array_free(&errors);
	return result;
}

static df_mtp_result libmtp_dev_get_file(void* ctx, uint32_t object_id, dd_string path, df_mtp_cancel_fn cancel,
                                         void* cancel_ctx)
{
	libmtp_device_ctx* self = (libmtp_device_ctx*)ctx;
	transfer_watch watch;
	watch.cancel = cancel;
	watch.cancel_ctx = cancel_ctx;
	watch.cancelled = false;

	char path_buf[DF_PATH_CAP];
	df_path_copy(dd_slice_of(path_buf, sizeof path_buf), path);

	LIBMTP_Clear_Errorstack(self->device);

	if (LIBMTP_Get_File_To_File(self->device, object_id, path_buf, watch_transfer, &watch) == 0)
	{
		LIBMTP_Clear_Errorstack(self->device);
		df_mtp_result ok;
		memset(&ok, 0, sizeof ok);
		return ok;
	}

	df_array errors;
	df_array_init(&errors, sizeof(df_mtp_stack_entry));
	take_device_errors(self->device, &errors);
	const df_mtp_stack_view view = {(const df_mtp_stack_entry*)errors.p, errors.count};
	const df_mtp_result classified = df_mtp_classify_libmtp_failure(view, watch.cancelled);
	df_array_free(&errors);
	return classified;
}

static const df_mtp_device_vtable libmtp_device_vt = {
	.destroy = libmtp_dev_destroy,
	.friendly_name = libmtp_dev_friendly_name,
	.manufacturer = libmtp_dev_manufacturer,
	.model = libmtp_dev_model,
	.serial = libmtp_dev_serial,
	.storages = libmtp_dev_storages,
	.children = libmtp_dev_children,
	.get_file = libmtp_dev_get_file,
};

/* libmtp says only that it could not open a device, on its standard error: the device's node says whether this user
   may open it at all, and the rest - an interface another program holds, a phone that does not answer - is one
   answer. */
static df_mtp_open_failure why_not_open(df_mtp_location where)
{
	char node[64];
	snprintf(node, sizeof node, "/dev/bus/usb/%03" PRIu32 "/%03" PRIu32, where.bus, where.device);

	const bool accessible = access(node, R_OK | W_OK) == 0;
	const int err = errno;

	char msg[DF_LINE_CAP];
	snprintf(msg, sizeof msg, "libmtp could not open %s: %s", node,
	         accessible ? "it reports why on its standard error" : strerror(err));
	df_log(df_cs("why_not_open"), dd_string_cstr(msg));

	if (accessible)
	{
		return DF_MTP_OPEN_BUSY;
	}
	return err == ENOENT ? DF_MTP_OPEN_GONE : DF_MTP_OPEN_DENIED;
}

static dd_status libmtp_be_detect(void* ctx, df_array* out)
{
	(void)ctx;

	/* libmtp starts its USB context on first use, without a lock of its own. */
	sys_mutex_lock_exclusive(&libmtp_detect_mutex);
	if (!libmtp_started)
	{
		LIBMTP_Init();
		libmtp_started = true;
	}

	LIBMTP_raw_device_t* detected = NULL;
	int count = 0;
	const LIBMTP_error_number_t error = LIBMTP_Detect_Raw_Devices(&detected, &count);
	sys_mutex_unlock_exclusive(&libmtp_detect_mutex);

	if (error != LIBMTP_ERROR_NONE)
	{
		free(detected);
		if (error != LIBMTP_ERROR_NO_DEVICE_ATTACHED)
		{
			char msg[128];
			snprintf(msg, sizeof msg, "libmtp could not look for devices (error %d)", (int)error);
			df_log(df_cs("libmtp_be_detect"), dd_string_cstr(msg));
		}
		return DD_OK;
	}

	for (int i = 0; i < count; ++i)
	{
		const LIBMTP_device_entry_t* entry = &detected[i].device_entry;
		df_mtp_raw_device* rec = (df_mtp_raw_device*)df_array_push(out);
		if (rec == NULL)
		{
			free(detected);
			return DD_NO_MEMORY;
		}
		rec->vendor_id = entry->vendor_id;
		rec->product_id = entry->product_id;
		rec->location.bus = detected[i].bus_location;
		rec->location.device = detected[i].devnum;
		rec->vendor = borrowed_libmtp_text(entry->vendor);
		rec->product = borrowed_libmtp_text(entry->product);
		rec->flags = entry->device_flags;
	}

	free(detected);
	return DD_OK;
}

static df_mtp_open_result libmtp_be_open(void* ctx, const df_mtp_raw_device* raw)
{
	(void)ctx;

	/* The names in libmtp's entry are for display, and what it opens by is these. */
	LIBMTP_raw_device_t device;
	memset(&device, 0, sizeof device);
	device.device_entry.vendor_id = raw->vendor_id;
	device.device_entry.product_id = raw->product_id;
	device.device_entry.device_flags = raw->flags;
	device.bus_location = raw->location.bus;
	device.devnum = (uint8_t)raw->location.device;

	df_mtp_open_result res;
	memset(&res, 0, sizeof res);

	LIBMTP_mtpdevice_t* const opened = LIBMTP_Open_Raw_Device_Uncached(&device);
	if (opened != NULL)
	{
		const dd_allocator* alloc = df_alloc();
		libmtp_device_ctx* dev_ctx = (libmtp_device_ctx*)dd_alloc(alloc, sizeof *dev_ctx);
		if (dev_ctx == NULL)
		{
			LIBMTP_Release_Device(opened);
			res.failure = DF_MTP_OPEN_BUSY;
			return res;
		}
		dev_ctx->device = opened;
		dev_ctx->alloc = alloc;
		res.device.vt = &libmtp_device_vt;
		res.device.ctx = dev_ctx;
		res.failure = DF_MTP_OPEN_BUSY;
		return res;
	}

	res.failure = why_not_open(raw->location);
	return res;
}

static const df_mtp_backend_vtable libmtp_backend_vt = {
	.detect = libmtp_be_detect,
	.open = libmtp_be_open,
};

static const df_mtp_backend libmtp_backend_instance = {
	.vt = &libmtp_backend_vt,
	.ctx = NULL,
};

const df_mtp_backend* df_mtp_libmtp_backend(void)
{
	return &libmtp_backend_instance;
}
