// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Phones and cameras a cable connects as Windows Portable Devices - MTP or PTP - rather than as drives:
// lists them and the files under their camera folders, and copies those out. Each call opens what it needs and
// lets it go, so nothing is held across the threads callers use.

#include "platform_devices.h"

#if defined(_WIN32)

#include "libdesktop/sys/encoding.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <PortableDeviceApi.h>
#include <PortableDevice.h>
#include <oleauto.h>
#include <propidl.h>

#include <stdio.h>
#include <string.h>

#pragma comment(lib, "PortableDeviceGuids")

_Static_assert(sizeof(wchar_t) == sizeof(uint16_t), "UTF-16 width");

typedef struct com_apartment
{
	HRESULT result;
} com_apartment;

static com_apartment com_apartment_enter(void)
{
	com_apartment com;
	com.result = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	return com;
}

static bool com_apartment_ready(const com_apartment* com)
{
	/* A thread already in a single-threaded apartment keeps it: the device objects made here are free-threaded. */
	return com->result == S_OK || com->result == S_FALSE || com->result == RPC_E_CHANGED_MODE;
}

static void com_apartment_leave(const com_apartment* com)
{
	if (com->result == S_OK || com->result == S_FALSE)
	{
		CoUninitialize();
	}
}

static dd_string describe_hresult(HRESULT hr, dd_slice_u8 out)
{
	snprintf((char*)out.p, out.len, "0x%08" PRIx32, (uint32_t)hr);
	return dd_string_cstr((const char*)out.p);
}

static const wchar_t* utf8_to_utf16_arena(dd_string s, dd_arena* arena)
{
	if (s.len == 0)
	{
		return L"";
	}
	dd_view_u16 units;
	if (sys_utf8_to_utf16(s, arena, &units) != DD_OK)
	{
		return NULL;
	}
	return (const wchar_t*)units.p;
}

static dd_string utf16_to_utf8_arena(const wchar_t* w, dd_arena* arena)
{
	if (w == NULL || w[0] == 0)
	{
		return df_string_empty();
	}
	dd_view_u16 units;
	units.p = (const uint16_t*)w;
	units.len = wcslen(w);
	dd_string out;
	if (sys_utf16_to_utf8(units, arena, &out) != DD_OK)
	{
		return df_string_empty();
	}
	return out;
}

static dd_string utf16_to_interned(const wchar_t* w)
{
	if (w == NULL || w[0] == 0)
	{
		return df_string_empty();
	}
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	const dd_string utf8 = utf16_to_utf8_arena(w, &arena);
	const dd_string interned = df_intern(utf8);
	dd_arena_free(&arena);
	return interned;
}

static wchar_t* arena_wcsdup(dd_arena* arena, const wchar_t* w)
{
	const size_t len = wcslen(w);
	wchar_t* copy = (wchar_t*)dd_arena_alloc(arena, (len + 1) * sizeof(wchar_t), _Alignof(wchar_t));
	if (copy != NULL)
	{
		memcpy(copy, w, (len + 1) * sizeof(wchar_t));
	}
	return copy;
}

static IPortableDeviceManager* create_device_manager(void)
{
	IPortableDeviceManager* result = NULL;
	if (FAILED(CoCreateInstance(&CLSID_PortableDeviceManager, NULL, CLSCTX_INPROC_SERVER, &IID_IPortableDeviceManager,
	                            (void**)&result)))
	{
		return NULL;
	}
	return result;
}

/* Fills out (df_array of wchar_t*) with copies in arena. */
static void get_device_ids(IPortableDeviceManager* manager, dd_arena* arena, df_array* out)
{
	DWORD count = 0;
	if (FAILED(manager->lpVtbl->GetDevices(manager, NULL, &count)) || count == 0)
	{
		return;
	}

	PWSTR* ids = (PWSTR*)dd_arena_alloc(arena, (size_t)count * sizeof(PWSTR), _Alignof(PWSTR));
	if (ids == NULL)
	{
		return;
	}
	memset(ids, 0, (size_t)count * sizeof(PWSTR));

	if (FAILED(manager->lpVtbl->GetDevices(manager, ids, &count)))
	{
		for (DWORD i = 0; i < count; ++i)
		{
			if (ids[i] != NULL)
			{
				CoTaskMemFree(ids[i]);
			}
		}
		return;
	}

	for (DWORD i = 0; i < count; ++i)
	{
		if (ids[i] == NULL)
		{
			continue;
		}
		wchar_t* copy = arena_wcsdup(arena, ids[i]);
		CoTaskMemFree(ids[i]);
		if (copy != NULL)
		{
			wchar_t** slot = (wchar_t**)df_array_push(out);
			if (slot != NULL)
			{
				*slot = copy;
			}
		}
	}
}

static dd_string get_friendly_name(IPortableDeviceManager* manager, const wchar_t* id)
{
	DWORD size = 0;
	if (FAILED(manager->lpVtbl->GetDeviceFriendlyName(manager, id, NULL, &size)) || size == 0)
	{
		return df_string_empty();
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	wchar_t* buf = (wchar_t*)dd_arena_alloc(&arena, (size_t)size * sizeof(wchar_t), _Alignof(wchar_t));
	dd_string result = df_string_empty();

	if (buf != NULL && SUCCEEDED(manager->lpVtbl->GetDeviceFriendlyName(manager, id, buf, &size)))
	{
		const size_t actual = wcsnlen(buf, (size_t)size);
		dd_view_u16 units;
		units.p = (const uint16_t*)buf;
		units.len = actual;
		dd_string utf8;
		if (sys_utf16_to_utf8(units, &arena, &utf8) == DD_OK)
		{
			result = df_intern(utf8);
		}
	}

	dd_arena_free(&arena);
	return result;
}

/* refused is set when the device itself would not open, as against the objects to open it with not being made. */
static IPortableDevice* open_device(const wchar_t* id, bool* refused)
{
	if (id == NULL)
	{
		return NULL;
	}

	IPortableDeviceValues* client = NULL;
	if (FAILED(CoCreateInstance(&CLSID_PortableDeviceValues, NULL, CLSCTX_INPROC_SERVER, &IID_IPortableDeviceValues,
	                            (void**)&client)))
	{
		return NULL;
	}

	client->lpVtbl->SetStringValue(client, &WPD_CLIENT_NAME, L"Diffractor");
	client->lpVtbl->SetUnsignedIntegerValue(client, &WPD_CLIENT_MAJOR_VERSION, 1);
	client->lpVtbl->SetUnsignedIntegerValue(client, &WPD_CLIENT_MINOR_VERSION, 0);
	client->lpVtbl->SetUnsignedIntegerValue(client, &WPD_CLIENT_REVISION, 0);
	client->lpVtbl->SetUnsignedIntegerValue(client, &WPD_CLIENT_SECURITY_QUALITY_OF_SERVICE, SECURITY_IMPERSONATION);
	client->lpVtbl->SetUnsignedIntegerValue(client, &WPD_CLIENT_DESIRED_ACCESS, GENERIC_READ);

	IPortableDevice* device = NULL;
	if (FAILED(CoCreateInstance(&CLSID_PortableDeviceFTM, NULL, CLSCTX_INPROC_SERVER, &IID_IPortableDevice,
	                            (void**)&device)))
	{
		client->lpVtbl->Release(client);
		return NULL;
	}

	HRESULT hr = device->lpVtbl->Open(device, id, client);

	/* A driver that will not open for reading alone is asked again for its default access. */
	if (hr == E_ACCESSDENIED)
	{
		client->lpVtbl->RemoveValue(client, &WPD_CLIENT_DESIRED_ACCESS);
		hr = device->lpVtbl->Open(device, id, client);
	}

	client->lpVtbl->Release(client);

	if (FAILED(hr))
	{
		char hr_buf[32];
		const dd_string hr_str = describe_hresult(hr, dd_slice_of(hr_buf, sizeof hr_buf));
		char msg[128];
		snprintf(msg, sizeof msg, "Could not open a portable device (%.*s)", (int)hr_str.len, (const char*)hr_str.p);
		df_log(df_cs("open_device"), dd_string_cstr(msg));
		if (refused != NULL)
		{
			*refused = true;
		}
		device->lpVtbl->Release(device);
		return NULL;
	}

	return device;
}

static uint64_t ft_to_u64(FILETIME ft)
{
	return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

static FILETIME u64_to_ft(uint64_t ts)
{
	FILETIME ft;
	ft.dwLowDateTime = (DWORD)(ts & UINT32_MAX);
	ft.dwHighDateTime = (DWORD)(ts >> 32);
	return ft;
}

/* A device kept in its own wall-clock time, as a camera is. */
static uint64_t date_value(IPortableDeviceValues* values, REFPROPERTYKEY key)
{
	PROPVARIANT value;
	PropVariantInit(&value);
	uint64_t result = 0;

	if (SUCCEEDED(values->lpVtbl->GetValue(values, key, &value)) && value.vt == VT_DATE)
	{
		SYSTEMTIME st;
		FILETIME ft;
		memset(&st, 0, sizeof st);
		memset(&ft, 0, sizeof ft);
		if (VariantTimeToSystemTime(value.date, &st) && SystemTimeToFileTime(&st, &ft))
		{
			int64_t utc = 0;
			if (sys_local_to_utc((int64_t)ft_to_u64(ft), &utc) == DD_OK && utc > 0)
			{
				result = (uint64_t)utc;
			}
		}
	}

	PropVariantClear(&value);
	return result;
}

static wchar_t* string_value_w(IPortableDeviceValues* values, REFPROPERTYKEY key, dd_arena* arena)
{
	PWSTR text = NULL;
	if (FAILED(values->lpVtbl->GetStringValue(values, key, &text)) || text == NULL)
	{
		return NULL;
	}
	wchar_t* copy = arena_wcsdup(arena, text);
	CoTaskMemFree(text);
	return copy;
}

typedef struct object_values
{
	dd_string name;
	GUID content_type;
	uint64_t size;
	uint64_t modified;
	uint64_t created;
} object_values;

static bool object_values_is_folder(const object_values* v)
{
	return IsEqualGUID(&v->content_type, &WPD_CONTENT_TYPE_FOLDER) ||
	       IsEqualGUID(&v->content_type, &WPD_CONTENT_TYPE_FUNCTIONAL_OBJECT);
}

typedef struct device_reader
{
	IPortableDeviceContent* content;
	IPortableDeviceProperties* properties;
	IPortableDeviceKeyCollection* keys;
} device_reader;

static void device_reader_init(device_reader* r, IPortableDevice* device)
{
	memset(r, 0, sizeof *r);

	if (FAILED(device->lpVtbl->Content(device, &r->content)) ||
	    FAILED(r->content->lpVtbl->Properties(r->content, &r->properties)) ||
	    FAILED(CoCreateInstance(&CLSID_PortableDeviceKeyCollection, NULL, CLSCTX_INPROC_SERVER,
	                            &IID_IPortableDeviceKeyCollection, (void**)&r->keys)))
	{
		if (r->keys != NULL)
		{
			r->keys->lpVtbl->Release(r->keys);
			r->keys = NULL;
		}
		if (r->properties != NULL)
		{
			r->properties->lpVtbl->Release(r->properties);
			r->properties = NULL;
		}
		if (r->content != NULL)
		{
			r->content->lpVtbl->Release(r->content);
			r->content = NULL;
		}
		return;
	}

	r->keys->lpVtbl->Add(r->keys, &WPD_OBJECT_NAME);
	r->keys->lpVtbl->Add(r->keys, &WPD_OBJECT_ORIGINAL_FILE_NAME);
	r->keys->lpVtbl->Add(r->keys, &WPD_OBJECT_CONTENT_TYPE);
	r->keys->lpVtbl->Add(r->keys, &WPD_OBJECT_SIZE);
	r->keys->lpVtbl->Add(r->keys, &WPD_OBJECT_DATE_MODIFIED);
	r->keys->lpVtbl->Add(r->keys, &WPD_OBJECT_DATE_CREATED);
}

static void device_reader_free(device_reader* r)
{
	if (r->keys != NULL)
	{
		r->keys->lpVtbl->Release(r->keys);
		r->keys = NULL;
	}
	if (r->properties != NULL)
	{
		r->properties->lpVtbl->Release(r->properties);
		r->properties = NULL;
	}
	if (r->content != NULL)
	{
		r->content->lpVtbl->Release(r->content);
		r->content = NULL;
	}
}

static bool device_reader_ready(const device_reader* r)
{
	return r->content != NULL;
}

static void device_reader_children(const device_reader* r, const wchar_t* parent, dd_arena* arena, df_array* out)
{
	IEnumPortableDeviceObjectIDs* objects = NULL;
	if (FAILED(r->content->lpVtbl->EnumObjects(r->content, 0, parent, NULL, &objects)))
	{
		return;
	}

	PWSTR ids[64];
	for (;;)
	{
		memset(ids, 0, sizeof ids);
		DWORD fetched = 0;
		const HRESULT hr = objects->lpVtbl->Next(objects, (ULONG)(sizeof ids / sizeof ids[0]), ids, &fetched);

		for (DWORD i = 0; i < fetched; ++i)
		{
			if (ids[i] == NULL)
			{
				continue;
			}
			wchar_t* copy = arena_wcsdup(arena, ids[i]);
			CoTaskMemFree(ids[i]);
			if (copy != NULL)
			{
				wchar_t** slot = (wchar_t**)df_array_push(out);
				if (slot != NULL)
				{
					*slot = copy;
				}
			}
		}

		if (hr != S_OK || fetched == 0)
		{
			break;
		}
	}

	objects->lpVtbl->Release(objects);
}

static object_values device_reader_values(const device_reader* r, const wchar_t* id)
{
	object_values result;
	memset(&result, 0, sizeof result);
	result.content_type = GUID_NULL;

	IPortableDeviceValues* vals = NULL;
	if (FAILED(r->properties->lpVtbl->GetValues(r->properties, id, r->keys, &vals)))
	{
		return result;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);

	/* The original name keeps the extension the display name may leave off. */
	const wchar_t* wname = string_value_w(vals, &WPD_OBJECT_ORIGINAL_FILE_NAME, &arena);
	if (wname == NULL || wname[0] == 0)
	{
		wname = string_value_w(vals, &WPD_OBJECT_NAME, &arena);
	}
	if (wname != NULL && wname[0] != 0)
	{
		result.name = df_intern(utf16_to_utf8_arena(wname, &arena));
	}

	vals->lpVtbl->GetGuidValue(vals, &WPD_OBJECT_CONTENT_TYPE, &result.content_type);

	ULONGLONG size = 0;
	if (SUCCEEDED(vals->lpVtbl->GetUnsignedLargeIntegerValue(vals, &WPD_OBJECT_SIZE, &size)))
	{
		result.size = (uint64_t)size;
	}

	result.created = date_value(vals, &WPD_OBJECT_DATE_CREATED);
	result.modified = date_value(vals, &WPD_OBJECT_DATE_MODIFIED);
	if (result.modified == 0)
	{
		result.modified = result.created;
	}

	dd_arena_free(&arena);
	vals->lpVtbl->Release(vals);
	return result;
}

/* A mass-storage device is a drive as well, which its path reaches. */
static bool is_mass_storage(IPortableDevice* device)
{
	IPortableDeviceContent* content = NULL;
	IPortableDeviceProperties* properties = NULL;
	IPortableDeviceKeyCollection* keys = NULL;
	IPortableDeviceValues* vals = NULL;

	if (FAILED(device->lpVtbl->Content(device, &content)) ||
	    FAILED(content->lpVtbl->Properties(content, &properties)) ||
	    FAILED(CoCreateInstance(&CLSID_PortableDeviceKeyCollection, NULL, CLSCTX_INPROC_SERVER,
	                            &IID_IPortableDeviceKeyCollection, (void**)&keys)))
	{
		if (keys != NULL)
		{
			keys->lpVtbl->Release(keys);
		}
		if (properties != NULL)
		{
			properties->lpVtbl->Release(properties);
		}
		if (content != NULL)
		{
			content->lpVtbl->Release(content);
		}
		return false;
	}

	keys->lpVtbl->Add(keys, &WPD_DEVICE_PROTOCOL);
	bool msc = false;

	if (SUCCEEDED(properties->lpVtbl->GetValues(properties, WPD_DEVICE_OBJECT_ID, keys, &vals)))
	{
		dd_arena arena;
		dd_arena_init_growable(&arena, df_alloc(), 256);
		const wchar_t* protocol = string_value_w(vals, &WPD_DEVICE_PROTOCOL, &arena);
		if (protocol != NULL && wcslen(protocol) >= 3 && _wcsnicmp(protocol, L"MSC", 3) == 0)
		{
			msc = true;
		}
		dd_arena_free(&arena);
		vals->lpVtbl->Release(vals);
	}

	keys->lpVtbl->Release(keys);
	properties->lpVtbl->Release(properties);
	content->lpVtbl->Release(content);
	return msc;
}

static df_file_op_result make_failure(dd_string message)
{
	df_file_op_result r;
	memset(&r, 0, sizeof r);
	r.code = DF_FILE_OP_FAILED;
	df_text_copy(dd_slice_of(r.error_message, sizeof r.error_message), message);
	return r;
}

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

/* The device's times on the copy - created as well as modified, so what files a picture by when it was taken
   finds the device's time and not the copy's. Either stands in for the other where the device gave one alone. */
static void stamp_times(dd_string path, uint64_t created, uint64_t modified)
{
	if (created == 0 && modified == 0)
	{
		return;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	const wchar_t* native = utf8_to_utf16_arena(path, &arena);
	if (native == NULL)
	{
		dd_arena_free(&arena);
		return;
	}

	const HANDLE h = CreateFileW(native, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
	                             NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	dd_arena_free(&arena);

	if (h == INVALID_HANDLE_VALUE)
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not stamp the device's times on %.*s", (int)path.len, (const char*)path.p);
		df_log(df_cs("stamp_times"), dd_string_cstr(msg));
		return;
	}

	const FILETIME created_ft = u64_to_ft(created != 0 ? created : modified);
	const FILETIME modified_ft = u64_to_ft(modified != 0 ? modified : created);
	if (!SetFileTime(h, &created_ft, NULL, &modified_ft))
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not stamp the device's times on %.*s", (int)path.len, (const char*)path.p);
		df_log(df_cs("stamp_times"), dd_string_cstr(msg));
	}
	CloseHandle(h);
}

typedef struct object_copy_result
{
	bool unread;
	df_file_op_result result;
} object_copy_result;

static object_copy_result copy_object(IPortableDeviceResources* resources, const df_portable_copy* file,
                                      const df_cancel* cancel, uint32_t cancel_gen)
{
	object_copy_result res;
	memset(&res, 0, sizeof res);

	const dd_string dest_folder = sys_path_folder(file->destination);
	dd_error err;
	memset(&err, 0, sizeof err);

	if (ensure_folder_exists(dest_folder, &err) != DD_OK)
	{
		res.result = make_failure(err.text[0] != '\0' ? dd_string_cstr(err.text) : df_cs("Could not create folder"));
		return res;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 512);
	const wchar_t* w_id = utf8_to_utf16_arena(file->id, &arena);

	DWORD optimal = 0;
	IStream* stream = NULL;
	HRESULT hr = w_id != NULL ? resources->lpVtbl->GetStream(resources, w_id, &WPD_RESOURCE_DEFAULT, STGM_READ,
	                                                         &optimal, &stream)
	                          : E_OUTOFMEMORY;
	dd_arena_free(&arena);

	if (FAILED(hr) || stream == NULL)
	{
		const dd_string name = sys_path_file_name(file->destination);
		char hr_buf[32];
		const dd_string hr_str = describe_hresult(hr, dd_slice_of(hr_buf, sizeof hr_buf));
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not read %.*s from the device (%.*s)", (int)name.len, (const char*)name.p,
		         (int)hr_str.len, (const char*)hr_str.p);
		res.unread = true;
		res.result = make_failure(dd_string_cstr(msg));
		return res;
	}

	sys_file out;
	memset(&out, 0, sizeof out);
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_NEW;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;

	if (sys_file_open(file->destination, mode, &out, NULL) != DD_OK)
	{
		stream->lpVtbl->Release(stream);
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not create %.*s", (int)file->destination.len,
		         (const char*)file->destination.p);
		res.result = make_failure(dd_string_cstr(msg));
		return res;
	}

	size_t buf_size = (size_t)optimal;
	if (buf_size < 64 * 1024)
	{
		buf_size = 64 * 1024;
	}
	if (buf_size > 4 * 1024 * 1024)
	{
		buf_size = 4 * 1024 * 1024;
	}

	const dd_allocator* alloc = df_alloc();
	uint8_t* buffer = (uint8_t*)dd_alloc(alloc, buf_size);
	if (buffer == NULL)
	{
		sys_file_close(&out);
		stream->lpVtbl->Release(stream);
		(void)sys_path_delete(file->destination, NULL);
		res.result = make_failure(df_cs("Out of memory"));
		return res;
	}

	uint64_t offset = 0;

	for (;;)
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			res.result.code = DF_FILE_OP_CANCELLED;
			break;
		}

		ULONG read = 0;
		hr = stream->lpVtbl->Read(stream, buffer, (ULONG)buf_size, &read);

		if (FAILED(hr))
		{
			const dd_string name = sys_path_file_name(file->destination);
			char hr_buf[32];
			const dd_string hr_str = describe_hresult(hr, dd_slice_of(hr_buf, sizeof hr_buf));
			char msg[DF_MESSAGE_CAP];
			snprintf(msg, sizeof msg, "Could not read %.*s from the device (%.*s)", (int)name.len, (const char*)name.p,
			         (int)hr_str.len, (const char*)hr_str.p);
			res.unread = true;
			res.result = make_failure(dd_string_cstr(msg));
			break;
		}

		if (read == 0)
		{
			break;
		}

		size_t written = 0;
		const dd_view_u8 chunk = {buffer, (size_t)read};
		if (sys_file_write_at(&out, offset, chunk, &written, NULL) != DD_OK || written != (size_t)read)
		{
			char msg[DF_MESSAGE_CAP];
			snprintf(msg, sizeof msg, "Could not write %.*s", (int)file->destination.len,
			         (const char*)file->destination.p);
			res.result = make_failure(dd_string_cstr(msg));
			break;
		}
		offset += (uint64_t)written;
	}

	if (df_file_op_result_success(&res.result) && sys_file_flush(&out, NULL) != DD_OK)
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "Could not write %.*s", (int)file->destination.len, (const char*)file->destination.p);
		res.result = make_failure(dd_string_cstr(msg));
	}

	dd_free(alloc, buffer, buf_size);
	sys_file_close(&out);
	stream->lpVtbl->Release(stream);

	if (df_file_op_result_failed(&res.result))
	{
		(void)sys_path_delete(file->destination, NULL);
	}
	else
	{
		stamp_times(file->destination, file->created, file->modified);
	}

	return res;
}

dd_status df_portable_devices(df_array* out)
{
	const com_apartment com = com_apartment_enter();
	if (!com_apartment_ready(&com))
	{
		return DD_OK;
	}

	IPortableDeviceManager* manager = create_device_manager();
	if (manager == NULL)
	{
		com_apartment_leave(&com);
		return DD_OK;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 4096);
	df_array ids;
	df_array_init(&ids, sizeof(wchar_t*));
	get_device_ids(manager, &arena, &ids);

	for (size_t i = 0; i < ids.count; ++i)
	{
		const wchar_t* id = *(wchar_t* const*)df_array_at(&ids, i);

		/* One that will not open - a phone still locked, or asking which way to connect - is still offered, with why,
		   since that is the moment to say it needs unlocking; a drive always opens. */
		bool refused = false;
		IPortableDevice* device = open_device(id, &refused);

		if (device != NULL)
		{
			const bool msc = is_mass_storage(device);
			device->lpVtbl->Close(device);
			device->lpVtbl->Release(device);
			if (msc)
			{
				continue;
			}
		}

		df_portable_device* listed = (df_portable_device*)df_array_push(out);
		if (listed == NULL)
		{
			df_array_free(&ids);
			dd_arena_free(&arena);
			manager->lpVtbl->Release(manager);
			com_apartment_leave(&com);
			return DD_NO_MEMORY;
		}

		listed->id = utf16_to_interned(id);
		listed->name = get_friendly_name(manager, id);
		listed->unavailable = df_string_empty();

		/* WPD says no more than that it would not open, so one sentence covers a phone that is locked and one that is
		   asking how to connect. */
		if (refused)
		{
			listed->unavailable = df_intern(
				df_cs("The device could not be opened. It may be locked, or waiting for you to let this computer "
			          "access its files: unlock it, allow access if it asks, and try again."));
		}
	}

	df_array_free(&ids);
	dd_arena_free(&arena);
	manager->lpVtbl->Release(manager);
	com_apartment_leave(&com);
	return DD_OK;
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

typedef struct folder_to_walk
{
	wchar_t* id;    /* in walk_arena */
	dd_string path; /* interned */
} folder_to_walk;

dd_status df_portable_device_files(dd_string device_id, dd_view_string top_folders, const df_cancel* cancel,
                                   uint32_t cancel_gen, df_array* out)
{
	const com_apartment com = com_apartment_enter();
	if (!com_apartment_ready(&com))
	{
		return DD_OK;
	}

	dd_arena walk_arena;
	dd_arena_init_growable(&walk_arena, df_alloc(), 8192);
	const wchar_t* w_device_id = utf8_to_utf16_arena(device_id, &walk_arena);
	IPortableDevice* device = open_device(w_device_id, NULL);

	if (device == NULL)
	{
		dd_arena_free(&walk_arena);
		com_apartment_leave(&com);
		return DD_OK;
	}

	device_reader reader;
	device_reader_init(&reader, device);

	if (device_reader_ready(&reader))
	{
		df_array folders;
		df_array_init(&folders, sizeof(folder_to_walk));

		df_array storages;
		df_array_init(&storages, sizeof(wchar_t*));
		device_reader_children(&reader, WPD_DEVICE_OBJECT_ID, &walk_arena, &storages);

		for (size_t i = 0; i < storages.count; ++i)
		{
			const wchar_t* storage = *(wchar_t* const*)df_array_at(&storages, i);
			const dd_string storage_name = device_reader_values(&reader, storage).name;

			df_array top_children;
			df_array_init(&top_children, sizeof(wchar_t*));
			device_reader_children(&reader, storage, &walk_arena, &top_children);

			for (size_t j = 0; j < top_children.count; ++j)
			{
				if (df_cancelled(cancel, cancel_gen))
				{
					break;
				}
				const wchar_t* top = *(wchar_t* const*)df_array_at(&top_children, j);
				const object_values vals = device_reader_values(&reader, top);
				if (object_values_is_folder(&vals) && is_top_folder_named(top_folders, vals.name))
				{
					char combined[DF_PATH_CAP];
					snprintf(combined, sizeof combined, "%.*s\\%.*s", (int)storage_name.len,
					         (const char*)storage_name.p, (int)vals.name.len, (const char*)vals.name.p);
					folder_to_walk* fw = (folder_to_walk*)df_array_push(&folders);
					if (fw != NULL)
					{
						fw->id = arena_wcsdup(&walk_arena, top);
						fw->path = df_intern(dd_string_cstr(combined));
					}
				}
			}

			df_array_free(&top_children);
		}

		df_array_free(&storages);

		while (folders.count > 0 && !df_cancelled(cancel, cancel_gen))
		{
			const folder_to_walk folder = *(const folder_to_walk*)df_array_last(&folders);
			df_array_remove(&folders, folders.count - 1);

			df_array children;
			df_array_init(&children, sizeof(wchar_t*));
			device_reader_children(&reader, folder.id, &walk_arena, &children);

			for (size_t i = 0; i < children.count; ++i)
			{
				if (df_cancelled(cancel, cancel_gen))
				{
					break;
				}
				const wchar_t* child = *(wchar_t* const*)df_array_at(&children, i);
				const object_values vals = device_reader_values(&reader, child);

				if (object_values_is_folder(&vals))
				{
					char combined[DF_PATH_CAP];
					snprintf(combined, sizeof combined, "%.*s\\%.*s", (int)folder.path.len, (const char*)folder.path.p,
					         (int)vals.name.len, (const char*)vals.name.p);
					folder_to_walk* fw = (folder_to_walk*)df_array_push(&folders);
					if (fw != NULL)
					{
						fw->id = arena_wcsdup(&walk_arena, child);
						fw->path = df_intern(dd_string_cstr(combined));
					}
				}
				else if (vals.name.len > 0)
				{
					df_portable_file* rec = (df_portable_file*)df_array_push(out);
					if (rec != NULL)
					{
						rec->id = utf16_to_interned(child);
						rec->folder = folder.path;
						rec->name = vals.name;
						rec->size = vals.size;
						rec->modified = vals.modified;
						rec->created = vals.created;
					}
				}
			}

			df_array_free(&children);
		}

		df_array_free(&folders);
	}

	device_reader_free(&reader);
	device->lpVtbl->Close(device);
	device->lpVtbl->Release(device);
	dd_arena_free(&walk_arena);
	com_apartment_leave(&com);
	return DD_OK;
}

dd_status df_copy_from_portable_device(dd_string device_id, df_portable_copy_view files, const df_cancel* cancel,
                                       uint32_t cancel_gen, df_portable_progress_fn progress, void* progress_ctx,
                                       df_portable_copy_result* out)
{
	const com_apartment com = com_apartment_enter();
	if (!com_apartment_ready(&com))
	{
		out->stopped = make_failure(df_cs("The device could not be reached from this thread."));
		return DD_OK;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 512);
	const wchar_t* w_device_id = utf8_to_utf16_arena(device_id, &arena);
	IPortableDevice* device = open_device(w_device_id, NULL);
	dd_arena_free(&arena);

	if (device == NULL)
	{
		out->stopped = make_failure(df_cs("The device could not be opened. It may be locked or disconnected."));
		com_apartment_leave(&com);
		return DD_OK;
	}

	IPortableDeviceContent* content = NULL;
	IPortableDeviceResources* resources = NULL;

	if (FAILED(device->lpVtbl->Content(device, &content)) || FAILED(content->lpVtbl->Transfer(content, &resources)))
	{
		if (content != NULL)
		{
			content->lpVtbl->Release(content);
		}
		device->lpVtbl->Close(device);
		device->lpVtbl->Release(device);
		com_apartment_leave(&com);
		out->stopped = make_failure(df_cs("The device's files could not be read."));
		return DD_OK;
	}

	for (size_t i = 0; i < files.len; ++i)
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			out->stopped.code = DF_FILE_OP_CANCELLED;
			break;
		}

		const object_copy_result copied = copy_object(resources, &files.p[i], cancel, cancel_gen);

		if (copied.unread)
		{
			df_portable_unreadable* u = (df_portable_unreadable*)df_array_push(&out->unreadable);
			if (u == NULL)
			{
				resources->lpVtbl->Release(resources);
				content->lpVtbl->Release(content);
				device->lpVtbl->Close(device);
				device->lpVtbl->Release(device);
				com_apartment_leave(&com);
				return DD_NO_MEMORY;
			}
			u->index = i;
			df_text_copy(dd_slice_of(u->message, sizeof u->message), dd_string_cstr(copied.result.error_message));
		}
		else if (df_file_op_result_failed(&copied.result))
		{
			out->stopped = copied.result;
			break;
		}
		else
		{
			dd_string* c = (dd_string*)df_array_push(&out->copied);
			if (c == NULL)
			{
				resources->lpVtbl->Release(resources);
				content->lpVtbl->Release(content);
				device->lpVtbl->Close(device);
				device->lpVtbl->Release(device);
				com_apartment_leave(&com);
				return DD_NO_MEMORY;
			}
			*c = df_intern(files.p[i].destination);
		}

		if (progress != NULL)
		{
			progress(progress_ctx, i + 1);
		}
	}

	resources->lpVtbl->Release(resources);
	content->lpVtbl->Release(content);
	device->lpVtbl->Close(device);
	device->lpVtbl->Release(device);
	com_apartment_leave(&com);
	return DD_OK;
}

#endif
