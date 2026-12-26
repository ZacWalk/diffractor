// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the Linux backend's portable-device logic asks of a device - detect, open, name, list a folder, copy
// one object - as an interface, so a test drives listing, naming, walking and copying with a fake device and no USB,
// and libmtp is touched by one translation unit alone.

#ifndef DF_PLATFORM_LINUX_MTP_INTERNAL_H
#define DF_PLATFORM_LINUX_MTP_INTERNAL_H

#include "platform_devices.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* The parent a storage's top-level objects have. */
#define DF_MTP_ROOT_FOLDER UINT32_MAX

/* Where a device sits on the USB bus: what tells two of one model apart before either is opened. */
typedef struct df_mtp_location
{
	uint32_t bus;
	uint32_t device;
} df_mtp_location;

static inline bool df_mtp_location_eq(df_mtp_location a, df_mtp_location b)
{
	return a.bus == b.bus && a.device == b.device;
}

/* A device as detection shows it, before it is opened. Strings are interned. */
typedef struct df_mtp_raw_device
{
	uint16_t vendor_id;
	uint16_t product_id;
	df_mtp_location location;
	/* The names libmtp's table gives the model; empty for one it does not know. */
	dd_string vendor;
	dd_string product;
	/* What the backend needs to open it again. */
	uint32_t flags;
} df_mtp_raw_device;

/* Why a device would not open. libmtp answers only that it did not, so the real backend tells these apart by what
   the system says of the device's node. They run from the least to the most telling, and a call that tries several
   devices reports the most telling it met. */
typedef enum df_mtp_open_failure
{
	/* Not there now. */
	DF_MTP_OPEN_GONE = 0,
	/* The device's node is not this user's to open. */
	DF_MTP_OPEN_DENIED = 1,
	/* Another program holds it - on a desktop usually the file manager - or it did not answer, as a locked phone
	   does. */
	DF_MTP_OPEN_BUSY = 2
} df_mtp_open_failure;

typedef struct df_mtp_storage
{
	uint32_t id;
	dd_string name; /* interned */
} df_mtp_storage;

typedef struct df_mtp_object
{
	uint32_t id;
	dd_string name; /* interned */
	bool is_folder;
	uint64_t size;
	/* Seconds since 1970 UTC, the device's own wall-clock time read in this machine's zone as libmtp reads it;
	   0 where the device gave none. */
	int64_t modified;
} df_mtp_object;

/* How a call to an open device ended, short of success. */
typedef enum df_mtp_error
{
	DF_MTP_ERROR_NONE = 0,
	/* The caller asked for it to stop. */
	DF_MTP_ERROR_CANCELLED,
	/* The device would not give up what was asked for. */
	DF_MTP_ERROR_REFUSED,
	/* The device went away or stopped answering, so nothing more can be asked of it. */
	DF_MTP_ERROR_LOST,
	/* What the device gave could not be written or kept here. */
	DF_MTP_ERROR_LOCAL
} df_mtp_error;

typedef struct df_mtp_result
{
	df_mtp_error error;
	/* What the device or libmtp said, for the log and the message. */
	char detail[DF_LINE_CAP];
} df_mtp_result;

static inline bool df_mtp_result_ok(const df_mtp_result* r)
{
	return r->error == DF_MTP_ERROR_NONE;
}

typedef struct df_mtp_listing
{
	df_array objects; /* df_mtp_object */
	df_mtp_result result;
} df_mtp_listing;

typedef bool (*df_mtp_cancel_fn)(void* ctx);

/* One open device. Closed when destroyed, and used by one thread at a time. */
typedef struct df_mtp_device_vtable
{
	void (*destroy)(void* ctx);
	/* Each returns an interned string, empty where the device has no such property. */
	dd_string (*friendly_name)(void* ctx);
	dd_string (*manufacturer)(void* ctx);
	dd_string (*model)(void* ctx);
	dd_string (*serial)(void* ctx);
	/* Appends df_mtp_storage records to out (initialized with stride sizeof(df_mtp_storage)). */
	dd_status (*storages)(void* ctx, df_array* out);
	/* The files and folders directly in a folder, or in a storage's top for DF_MTP_ROOT_FOLDER. */
	df_mtp_listing (*children)(void* ctx, uint32_t storage_id, uint32_t folder_id);
	/* Copies one object into the file at path, which exists and is the caller's to overwrite. cancel is asked
	   as the data arrives, and answering true stops the copy. */
	df_mtp_result (*get_file)(void* ctx, uint32_t object_id, dd_string path, df_mtp_cancel_fn cancel, void* cancel_ctx);
} df_mtp_device_vtable;

typedef struct df_mtp_device
{
	const df_mtp_device_vtable* vt;
	void* ctx;
} df_mtp_device;

typedef struct df_mtp_open_result
{
	df_mtp_device device; /* vt == NULL when open failed */
	df_mtp_open_failure failure;
} df_mtp_open_result;

typedef struct df_mtp_backend_vtable
{
	/* Appends df_mtp_raw_device records to out (initialized with stride sizeof(df_mtp_raw_device)). */
	dd_status (*detect)(void* ctx, df_array* out);
	df_mtp_open_result (*open)(void* ctx, const df_mtp_raw_device* raw);
} df_mtp_backend_vtable;

typedef struct df_mtp_backend
{
	const df_mtp_backend_vtable* vt;
	void* ctx;
} df_mtp_backend;

/* One entry of the error stack libmtp keeps for a device. */
typedef struct df_mtp_stack_entry
{
	int32_t number;
	dd_string text;
} df_mtp_stack_entry;

typedef struct df_mtp_stack_view
{
	const df_mtp_stack_entry* p;
	size_t len;
} df_mtp_stack_view;

/* How a transfer libmtp reports failed ended, from the stack it left. libmtp reports a destination it could not
   write as a cancelled transfer, so that is told from the caller's own cancel by cancelled_by_caller. */
df_mtp_result df_mtp_classify_libmtp_failure(df_mtp_stack_view stack, bool cancelled_by_caller);

/* The libmtp-backed backend (platform_linux_mtp_libmtp.c), which starts libmtp once. */
const df_mtp_backend* df_mtp_libmtp_backend(void);

/* Test seam: the portable-device calls use this backend instead of libmtp. NULL restores libmtp. */
void df_mtp_test_set_backend(const df_mtp_backend* backend);

#ifdef __cplusplus
}
#endif

#endif
