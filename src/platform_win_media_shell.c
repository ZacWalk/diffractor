// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows implementations of Diffractor's media-shell integrations: WIA scanner, CD burning,
// desktop wallpaper, and Windows Shell property store / cloud-placeholder thumbnails.

#include "platform_media_shell.h"

#if defined(_WIN32)

#include "app.h"
#include "app_text.h"
#include "libdesktop/platform/agent.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/encoding.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/ui/window.h"
#include "model_items.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wininet.h>
#include <winioctl.h>
#include <shellapi.h>
#include <MAPI.h>
#include <ShlObj.h>
#include <Shlwapi.h>
#include <Thumbcache.h>
#include <Wia.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#pragma comment(lib, "wiaguid")
#pragma comment(lib, "propsys")
#pragma comment(lib, "wintrust")
#pragma comment(lib, "crypt32")

enum
{
	DF_MAX_SHELL_THUMBNAIL_BYTES = 0x1000000
};

void df_portable_copy_result_init(df_portable_copy_result* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->copied, sizeof(dd_string));
	df_array_init(&r->unreadable, sizeof(df_portable_unreadable));
	r->stopped.code = DF_FILE_OP_OK;
}

void df_portable_copy_result_free(df_portable_copy_result* r)
{
	df_array_free(&r->copied);
	df_array_free(&r->unreadable);
}

void df_shell_metadata_result_init(df_shell_metadata_result* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->authors, sizeof(dd_string));
	df_array_init(&r->tags, sizeof(dd_string));
}

void df_shell_metadata_result_free(df_shell_metadata_result* r)
{
	df_array_free(&r->authors);
	df_array_free(&r->tags);
}

void df_shell_properties_init(df_shell_properties* p)
{
	memset(p, 0, sizeof *p);
	df_array_init(&p->keywords, sizeof(dd_string));
	df_array_init(&p->thumbnail, sizeof(uint8_t));
}

void df_shell_properties_free(df_shell_properties* p)
{
	df_array_free(&p->keywords);
	df_array_free(&p->thumbnail);
}

void df_bgra_pixels_init(df_bgra_pixels* p)
{
	memset(p, 0, sizeof *p);
	df_array_init(&p->pixels, sizeof(uint8_t));
}

void df_bgra_pixels_free(df_bgra_pixels* p)
{
	df_array_free(&p->pixels);
}

static int64_t ft_to_ts(FILETIME ft)
{
	const uint64_t raw = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
	return (int64_t)raw;
}

static FILETIME ts_to_ft(int64_t ts)
{
	const uint64_t raw = (uint64_t)ts;
	FILETIME ft;
	ft.dwLowDateTime = (DWORD)(raw & UINT32_MAX);
	ft.dwHighDateTime = (DWORD)(raw >> 32);
	return ft;
}

static const wchar_t* to_wide_z(dd_string text, dd_arena* arena)
{
	if (text.len == 0)
	{
		return L"";
	}
	dd_view_u16 units;
	if (sys_utf8_to_utf16(text, arena, &units) != DD_OK)
	{
		return NULL;
	}
	wchar_t* out = (wchar_t*)dd_arena_alloc(arena, (units.len + 1) * sizeof(wchar_t), _Alignof(wchar_t));
	if (out == NULL)
	{
		return NULL;
	}
	if (units.len != 0)
	{
		memcpy(out, units.p, units.len * sizeof(wchar_t));
	}
	out[units.len] = 0;
	return out;
}

static const wchar_t* to_shell_path(dd_string path, dd_arena* arena)
{
	if (path.len == 0)
	{
		return L"";
	}

	uint8_t* norm = (uint8_t*)dd_arena_alloc(arena, path.len, 1);
	if (norm == NULL)
	{
		return NULL;
	}
	for (size_t i = 0; i < path.len; ++i)
	{
		norm[i] = path.p[i] == '/' ? '\\' : path.p[i];
	}

	dd_string norm_str;
	norm_str.p = norm;
	norm_str.len = path.len;
	return to_wide_z(norm_str, arena);
}

static dd_string utf16_to_interned(const wchar_t* w)
{
	if (w == NULL || w[0] == 0)
	{
		return df_string_empty();
	}

	const size_t wlen = wcslen(w);
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	dd_view_u16 units;
	units.p = (const uint16_t*)w;
	units.len = wlen;

	dd_string utf8;
	dd_string result = df_string_empty();
	if (sys_utf16_to_utf8(units, &arena, &utf8) == DD_OK)
	{
		result = df_intern(utf8);
	}
	dd_arena_free(&arena);
	return result;
}

static bool pkey_eq(const PROPERTYKEY* a, const PROPERTYKEY* b)
{
	return a->pid == b->pid && memcmp(&a->fmtid, &b->fmtid, sizeof(GUID)) == 0;
}

static dd_string string_var_interned(const PROPVARIANT* prop_var)
{
	if ((prop_var->vt & VT_VECTOR) != 0)
	{
		LPWSTR* strings = NULL;
		ULONG num_strings = 0;
		if (SUCCEEDED(PropVariantToStringVectorAlloc(prop_var, &strings, &num_strings)) && strings != NULL)
		{
			dd_arena arena;
			dd_arena_init_growable(&arena, df_alloc(), 1024);
			df_array joined;
			df_array_init(&joined, sizeof(uint8_t));

			for (ULONG index = 0; index < num_strings; ++index)
			{
				if (strings[index] != NULL)
				{
					dd_view_u16 units;
					units.p = (const uint16_t*)strings[index];
					units.len = wcslen(strings[index]);
					dd_string utf8;
					if (sys_utf16_to_utf8(units, &arena, &utf8) == DD_OK && utf8.len > 0)
					{
						if (joined.count > 0)
						{
							const char sep[2] = {',', ' '};
							(void)df_array_append(&joined, dd_view_of(sep, 2));
						}
						(void)df_array_append(&joined, dd_view_of(utf8.p, utf8.len));
					}
					CoTaskMemFree(strings[index]);
				}
			}
			CoTaskMemFree(strings);

			dd_string out = df_string_empty();
			if (joined.count > 0)
			{
				dd_string view;
				view.p = joined.p;
				view.len = joined.count;
				out = df_intern(view);
			}
			df_array_free(&joined);
			dd_arena_free(&arena);
			return out;
		}
		return df_string_empty();
	}

	if (prop_var->vt == VT_LPWSTR && prop_var->pwszVal != NULL)
	{
		return utf16_to_interned(prop_var->pwszVal);
	}

	return df_string_empty();
}

static IDataObject* make_items_data_object(dd_view_string files, dd_view_string folders)
{
	const size_t total = files.len + folders.len;
	if (total == 0)
	{
		return NULL;
	}

	df_array pidls;
	df_array_init(&pidls, sizeof(PIDLIST_ABSOLUTE));
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 4096);

	for (size_t i = 0; i < files.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(&arena);
		const wchar_t* w = to_shell_path(files.p[i], &arena);
		PIDLIST_ABSOLUTE pidl = NULL;
		if (w != NULL && SUCCEEDED(SHParseDisplayName(w, NULL, &pidl, 0, NULL)) && pidl != NULL)
		{
			PIDLIST_ABSOLUTE* slot = (PIDLIST_ABSOLUTE*)df_array_push(&pidls);
			if (slot != NULL)
			{
				*slot = pidl;
			}
			else
			{
				ILFree(pidl);
			}
		}
		dd_arena_restore(&arena, mark);
	}

	for (size_t i = 0; i < folders.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(&arena);
		const wchar_t* w = to_shell_path(folders.p[i], &arena);
		PIDLIST_ABSOLUTE pidl = NULL;
		if (w != NULL && SUCCEEDED(SHParseDisplayName(w, NULL, &pidl, 0, NULL)) && pidl != NULL)
		{
			PIDLIST_ABSOLUTE* slot = (PIDLIST_ABSOLUTE*)df_array_push(&pidls);
			if (slot != NULL)
			{
				*slot = pidl;
			}
			else
			{
				ILFree(pidl);
			}
		}
		dd_arena_restore(&arena, mark);
	}

	dd_arena_free(&arena);

	IDataObject* data = NULL;
	if (pidls.count > 0)
	{
		IShellItemArray* item_array = NULL;
		if (SUCCEEDED(SHCreateShellItemArrayFromIDLists((UINT)pidls.count, (PCIDLIST_ABSOLUTE*)pidls.p, &item_array)) &&
		    item_array != NULL)
		{
			(void)item_array->lpVtbl->BindToHandler(item_array, NULL, &BHID_DataObject, &IID_IDataObject,
			                                        (void**)&data);
			item_array->lpVtbl->Release(item_array);
		}
	}

	for (size_t i = 0; i < pidls.count; ++i)
	{
		PIDLIST_ABSOLUTE* p = (PIDLIST_ABSOLUTE*)df_array_at(&pidls, i);
		ILFree(*p);
	}
	df_array_free(&pidls);
	return data;
}

bool df_can_set_desktop_wallpaper(void)
{
	return true;
}

void df_set_desktop_wallpaper(dd_string path)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	const wchar_t* path_w = to_shell_path(path, &arena);
	if (path_w == NULL)
	{
		dd_arena_free(&arena);
		return;
	}

	IActiveDesktop* ad = NULL;
	const HRESULT hr = CoCreateInstance(&CLSID_ActiveDesktop, NULL, CLSCTX_ALL, &IID_IActiveDesktop, (void**)&ad);
	if (SUCCEEDED(hr) && ad != NULL)
	{
		WALLPAPEROPT options;
		options.dwSize = sizeof(WALLPAPEROPT);
		options.dwStyle = WPSTYLE_CENTER;
		(void)ad->lpVtbl->SetWallpaper(ad, path_w, 0);
		(void)ad->lpVtbl->SetWallpaperOptions(ad, &options, 0);
		(void)ad->lpVtbl->ApplyChanges(ad, AD_APPLY_ALL);
		ad->lpVtbl->Release(ad);
	}

	(void)SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, (void*)path_w, SPIF_SENDCHANGE);
	dd_arena_free(&arena);
}

bool df_has_burner(void)
{
	bool result = false;

	ICDBurn* burn = NULL;
	if (SUCCEEDED(CoCreateInstance(&CLSID_CDBurn, NULL, CLSCTX_ALL, &IID_ICDBurn, (void**)&burn)) && burn != NULL)
	{
		BOOL has_default_burner = FALSE;
		if (SUCCEEDED(burn->lpVtbl->HasRecordableDrive(burn, &has_default_burner)))
		{
			result = has_default_burner != FALSE;
		}
		burn->lpVtbl->Release(burn);
	}

	return result;
}

bool df_burn_to_cd(dd_view_string files, dd_view_string folders)
{
	if (pf_agent_active())
	{
		return false;
	}

	bool result = false;

	ICDBurn* burn = NULL;
	if (SUCCEEDED(CoCreateInstance(&CLSID_CDBurn, NULL, CLSCTX_ALL, &IID_ICDBurn, (void**)&burn)) && burn != NULL)
	{
		WCHAR default_burner_path[4] = {0};
		if (SUCCEEDED(burn->lpVtbl->GetRecorderDriveLetter(burn, default_burner_path, 4)))
		{
			PIDLIST_ABSOLUTE pidl_burner = NULL;
			if (SUCCEEDED(SHParseDisplayName(default_burner_path, NULL, &pidl_burner, 0, NULL)) && pidl_burner != NULL)
			{
				IShellFolder* shell_folder = NULL;
				if (SUCCEEDED(SHBindToObject(NULL, pidl_burner, NULL, &IID_IShellFolder, (void**)&shell_folder)) &&
				    shell_folder != NULL)
				{
					IDropTarget* drop_target = NULL;
					if (SUCCEEDED(shell_folder->lpVtbl->CreateViewObject(shell_folder,
					                                                     (HWND)pf_window_native(DF_WINDOW_MAIN),
					                                                     &IID_IDropTarget, (void**)&drop_target)) &&
					    drop_target != NULL)
					{
						IDataObject* data = make_items_data_object(files, folders);
						if (data != NULL)
						{
							const POINTL pt = {0, 0};
							DWORD effect = DROPEFFECT_LINK | DROPEFFECT_MOVE | DROPEFFECT_COPY;
							if (SUCCEEDED(drop_target->lpVtbl->DragEnter(drop_target, data, MK_LBUTTON, pt, &effect)))
							{
								result = SUCCEEDED(
									drop_target->lpVtbl->Drop(drop_target, data, MK_LBUTTON, pt, &effect));
							}
							data->lpVtbl->Release(data);
						}
						drop_target->lpVtbl->Release(drop_target);
					}
					shell_folder->lpVtbl->Release(shell_folder);
				}
				ILFree(pidl_burner);
			}
		}
		burn->lpVtbl->Release(burn);
	}

	return result;
}

bool df_can_scan(void)
{
	return true;
}

df_scan_result df_scan(dd_string save_path)
{
	df_scan_result result;
	memset(&result, 0, sizeof result);

	LONG num_files = 0;
	BSTR* file_paths = NULL;
	IWiaItem2* item = NULL;
	IWiaDevMgr2* wia_mgr = NULL;

	HRESULT hr = CoCreateInstance(&CLSID_WiaDevMgr2, NULL, CLSCTX_LOCAL_SERVER, &IID_IWiaDevMgr2, (void**)&wia_mgr);

	if (SUCCEEDED(hr) && wia_mgr != NULL)
	{
		dd_arena arena;
		dd_arena_init_growable(&arena, df_alloc(), 1024);
		const wchar_t* save_w = to_shell_path(save_path, &arena);
		BSTR folder = save_w != NULL ? SysAllocString(save_w) : NULL;
		BSTR name = SysAllocString(L"scan");
		dd_arena_free(&arena);

		if (folder != NULL && name != NULL)
		{
			hr = wia_mgr->lpVtbl->GetImageDlg(wia_mgr, 0, NULL, (HWND)pf_window_native(DF_WINDOW_MAIN), folder, name,
			                                  &num_files, &file_paths, &item);

			if (SUCCEEDED(hr) && num_files > 0 && file_paths != NULL)
			{
				const dd_string utf8 = utf16_to_interned(file_paths[0]);
				df_path_copy(dd_slice_of(result.saved_file_path, sizeof result.saved_file_path), utf8);
				result.success = true;
			}

			if (SUCCEEDED(hr) && num_files > 0 && file_paths != NULL)
			{
				for (LONG i = 0; i < num_files; ++i)
				{
					SysFreeString(file_paths[i]);
				}
				CoTaskMemFree(file_paths);
			}
		}
		else
		{
			hr = E_OUTOFMEMORY;
		}

		if (folder != NULL)
		{
			SysFreeString(folder);
		}
		if (name != NULL)
		{
			SysFreeString(name);
		}
		if (item != NULL)
		{
			item->lpVtbl->Release(item);
		}
		wia_mgr->lpVtbl->Release(wia_mgr);
	}

	if (FAILED(hr))
	{
		const df_text_id msg_id = (hr == WIA_S_NO_DEVICE_AVAILABLE) ? DF_T_ERROR_CONNECT_SCANNER : DF_T_ERROR_SCANNER;
		df_text_copy(dd_slice_of(result.error_message, sizeof result.error_message), df_tt(msg_id));
	}

	return result;
}

static df_file_op_result shell_fail(const char* step, HRESULT hr)
{
	df_file_op_result r;
	memset(&r, 0, sizeof r);
	r.code = DF_FILE_OP_FAILED;
	(void)snprintf(r.error_message, sizeof r.error_message, "%s failed: 0x%08" PRIx32, step, (uint32_t)hr);
	return r;
}

df_file_op_result df_write_shell_tags(dd_string path, dd_view_string tags)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	const wchar_t* w = to_shell_path(path, &arena);
	if (w == NULL)
	{
		dd_arena_free(&arena);
		return shell_fail("to_shell_path", E_OUTOFMEMORY);
	}

	IPropertyStore* prop_store = NULL;
	HRESULT hr = SHGetPropertyStoreFromParsingName(w, NULL, GPS_READWRITE, &IID_IPropertyStore, (void**)&prop_store);
	dd_arena_free(&arena);

	if (FAILED(hr) || prop_store == NULL)
	{
		return shell_fail("SHGetPropertyStoreFromParsingName", hr);
	}

	PROPVARIANT prop_var;
	PropVariantInit(&prop_var);

	if (tags.len == 0)
	{
		prop_var.vt = VT_EMPTY;
	}
	else
	{
		dd_arena tag_arena;
		dd_arena_init_growable(&tag_arena, df_alloc(), 2048);
		df_array ptrs;
		df_array_init(&ptrs, sizeof(PCWSTR));

		for (size_t i = 0; i < tags.len; ++i)
		{
			const wchar_t* wtag = to_wide_z(tags.p[i], &tag_arena);
			if (wtag != NULL)
			{
				PCWSTR* slot = (PCWSTR*)df_array_push(&ptrs);
				if (slot != NULL)
				{
					*slot = wtag;
				}
			}
		}

		hr = InitPropVariantFromStringVector((PCWSTR*)ptrs.p, (ULONG)ptrs.count, &prop_var);
		df_array_free(&ptrs);
		dd_arena_free(&tag_arena);

		if (FAILED(hr))
		{
			prop_store->lpVtbl->Release(prop_store);
			return shell_fail("InitPropVariantFromStringVector", hr);
		}
	}

	hr = prop_store->lpVtbl->SetValue(prop_store, &PKEY_Keywords, &prop_var);
	PropVariantClear(&prop_var);
	if (FAILED(hr))
	{
		prop_store->lpVtbl->Release(prop_store);
		return shell_fail("IPropertyStore::SetValue", hr);
	}

	hr = prop_store->lpVtbl->Commit(prop_store);
	prop_store->lpVtbl->Release(prop_store);
	if (FAILED(hr))
	{
		return shell_fail("IPropertyStore::Commit", hr);
	}

	df_file_op_result ok;
	memset(&ok, 0, sizeof ok);
	ok.code = DF_FILE_OP_OK;
	return ok;
}

static bool read_shell_text(IPropertyStore* store, const PROPERTYKEY* key, dd_string* out)
{
	bool found = false;
	PROPVARIANT value;
	PropVariantInit(&value);

	if (SUCCEEDED(store->lpVtbl->GetValue(store, key, &value)))
	{
		if (value.vt == VT_LPWSTR && value.pwszVal != NULL)
		{
			*out = utf16_to_interned(value.pwszVal);
			found = true;
		}
		PropVariantClear(&value);
	}

	return found;
}

static void read_shell_texts(IPropertyStore* store, const PROPERTYKEY* key, df_array* out)
{
	PROPVARIANT value;
	PropVariantInit(&value);

	if (SUCCEEDED(store->lpVtbl->GetValue(store, key, &value)))
	{
		if (value.vt == (VT_VECTOR | VT_LPWSTR))
		{
			for (ULONG i = 0; i < value.calpwstr.cElems; ++i)
			{
				dd_string* slot = (dd_string*)df_array_push(out);
				if (slot != NULL)
				{
					*slot = utf16_to_interned(value.calpwstr.pElems[i]);
				}
			}
		}
		PropVariantClear(&value);
	}
}

/* The store takes its own copy of the value, which is cleared here whether it took it or not. */
static HRESULT write_shell_value(IPropertyStore* store, const PROPERTYKEY* key, PROPVARIANT* value)
{
	const HRESULT hr = store->lpVtbl->SetValue(store, key, value);
	PropVariantClear(value);
	return hr;
}

static HRESULT write_shell_text(IPropertyStore* store, const PROPERTYKEY* key, bool has_text, dd_string text)
{
	if (!has_text)
	{
		return S_OK;
	}

	PROPVARIANT value;
	PropVariantInit(&value);

	if (text.len > 0)
	{
		dd_arena arena;
		dd_arena_init_growable(&arena, df_alloc(), 1024);
		dd_view_u16 units;
		if (sys_utf8_to_utf16(text, &arena, &units) != DD_OK)
		{
			dd_arena_free(&arena);
			return E_OUTOFMEMORY;
		}
		const size_t byte_size = (units.len + 1) * sizeof(wchar_t);
		LPWSTR copy = (LPWSTR)CoTaskMemAlloc(byte_size);
		if (copy == NULL)
		{
			dd_arena_free(&arena);
			return E_OUTOFMEMORY;
		}
		if (units.len != 0)
		{
			memcpy(copy, units.p, units.len * sizeof(wchar_t));
		}
		copy[units.len] = 0;
		value.vt = VT_LPWSTR;
		value.pwszVal = copy;
		dd_arena_free(&arena);
	}

	return write_shell_value(store, key, &value);
}

static HRESULT write_shell_texts(IPropertyStore* store, const PROPERTYKEY* key, const df_array* texts)
{
	if (texts->count == 0)
	{
		return S_OK;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 2048);
	df_array ptrs;
	df_array_init(&ptrs, sizeof(PCWSTR));

	for (size_t i = 0; i < texts->count; ++i)
	{
		const dd_string* s = (const dd_string*)df_array_at(texts, i);
		const wchar_t* ws = to_wide_z(*s, &arena);
		if (ws != NULL)
		{
			PCWSTR* slot = (PCWSTR*)df_array_push(&ptrs);
			if (slot != NULL)
			{
				*slot = ws;
			}
		}
	}

	PROPVARIANT value;
	PropVariantInit(&value);
	const HRESULT hr = InitPropVariantFromStringVector((PCWSTR*)ptrs.p, (ULONG)ptrs.count, &value);
	df_array_free(&ptrs);
	dd_arena_free(&arena);

	return FAILED(hr) ? hr : write_shell_value(store, key, &value);
}

df_file_op_result df_write_shell_metadata(dd_string path, const df_shell_metadata_result* values)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	const wchar_t* w = to_shell_path(path, &arena);
	if (w == NULL)
	{
		dd_arena_free(&arena);
		return shell_fail("to_shell_path", E_OUTOFMEMORY);
	}

	IPropertyStore* store = NULL;
	HRESULT hr = SHGetPropertyStoreFromParsingName(w, NULL, GPS_READWRITE, &IID_IPropertyStore, (void**)&store);
	dd_arena_free(&arena);

	if (FAILED(hr) || store == NULL)
	{
		return shell_fail("SHGetPropertyStoreFromParsingName", hr);
	}

	hr = write_shell_text(store, &PKEY_Title, values->has_title, values->title);
	if (SUCCEEDED(hr))
	{
		hr = write_shell_text(store, &PKEY_Comment, values->has_comment, values->comment);
	}
	if (SUCCEEDED(hr))
	{
		hr = write_shell_text(store, &PKEY_Subject, values->has_subject, values->subject);
	}
	if (SUCCEEDED(hr))
	{
		hr = write_shell_text(store, &PKEY_Copyright, values->has_copyright, values->copyright);
	}
	if (SUCCEEDED(hr))
	{
		hr = write_shell_texts(store, &PKEY_Author, &values->authors);
	}
	if (SUCCEEDED(hr))
	{
		hr = write_shell_texts(store, &PKEY_Keywords, &values->tags);
	}

	if (SUCCEEDED(hr) && values->has_rating)
	{
		PROPVARIANT value;
		PropVariantInit(&value);
		value.vt = VT_UI4;
		value.ulVal = (ULONG)values->rating;
		hr = write_shell_value(store, &PKEY_Rating, &value);
	}

	if (SUCCEEDED(hr) && values->has_date_taken)
	{
		/* The shell holds a time as UTC, and turns it into the photo's local time as it writes it. */
		const FILETIME local_ft = ts_to_ft(values->date_taken);
		SYSTEMTIME local_st;
		SYSTEMTIME utc_st;
		FILETIME utc;
		if (FileTimeToSystemTime(&local_ft, &local_st) && TzSpecificLocalTimeToSystemTime(NULL, &local_st, &utc_st) &&
		    SystemTimeToFileTime(&utc_st, &utc))
		{
			PROPVARIANT value;
			PropVariantInit(&value);
			hr = InitPropVariantFromFileTime(&utc, &value);
			if (SUCCEEDED(hr))
			{
				hr = write_shell_value(store, &PKEY_Photo_DateTaken, &value);
			}
		}
	}

	if (FAILED(hr))
	{
		store->lpVtbl->Release(store);
		return shell_fail("IPropertyStore::SetValue", hr);
	}

	hr = store->lpVtbl->Commit(store);
	store->lpVtbl->Release(store);
	if (FAILED(hr))
	{
		return shell_fail("IPropertyStore::Commit", hr);
	}

	df_file_op_result ok;
	memset(&ok, 0, sizeof ok);
	ok.code = DF_FILE_OP_OK;
	return ok;
}

df_shell_metadata_result df_read_shell_metadata(dd_string path)
{
	df_shell_metadata_result result;
	df_shell_metadata_result_init(&result);

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	const wchar_t* w = to_shell_path(path, &arena);
	if (w == NULL)
	{
		dd_arena_free(&arena);
		return result;
	}

	IPropertyStore* store = NULL;
	const HRESULT hr = SHGetPropertyStoreFromParsingName(w, NULL, GPS_DEFAULT, &IID_IPropertyStore, (void**)&store);
	dd_arena_free(&arena);
	if (FAILED(hr) || store == NULL)
	{
		return result;
	}

	result.has_title = read_shell_text(store, &PKEY_Title, &result.title);
	result.has_comment = read_shell_text(store, &PKEY_Comment, &result.comment);
	result.has_subject = read_shell_text(store, &PKEY_Subject, &result.subject);
	result.has_copyright = read_shell_text(store, &PKEY_Copyright, &result.copyright);
	read_shell_texts(store, &PKEY_Author, &result.authors);
	read_shell_texts(store, &PKEY_Keywords, &result.tags);

	PROPVARIANT value;
	PropVariantInit(&value);
	if (SUCCEEDED(store->lpVtbl->GetValue(store, &PKEY_Rating, &value)))
	{
		if (value.vt == VT_UI4)
		{
			result.has_rating = true;
			result.rating = (int32_t)value.ulVal;
		}
		PropVariantClear(&value);
	}

	PropVariantInit(&value);
	if (SUCCEEDED(store->lpVtbl->GetValue(store, &PKEY_Photo_DateTaken, &value)))
	{
		if (value.vt == VT_FILETIME)
		{
			SYSTEMTIME utc_st;
			SYSTEMTIME local_st;
			FILETIME local_ft;
			if (FileTimeToSystemTime(&value.filetime, &utc_st) &&
			    SystemTimeToTzSpecificLocalTime(NULL, &utc_st, &local_st) && SystemTimeToFileTime(&local_st, &local_ft))
			{
				result.has_date_taken = true;
				result.date_taken = ft_to_ts(local_ft);
			}
		}
		PropVariantClear(&value);
	}

	store->lpVtbl->Release(store);
	return result;
}

df_cached_file_properties_response df_read_shell_properties(dd_string path, df_shell_properties* properties_out)
{
	df_cached_file_properties_response result = DF_SHELL_PROPS_FAIL;

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	const wchar_t* w = to_shell_path(path, &arena);
	if (w == NULL)
	{
		dd_arena_free(&arena);
		return result;
	}

	IShellItem2* item = NULL;
	HRESULT hr = SHCreateItemFromParsingName(w, NULL, &IID_IShellItem2, (void**)&item);
	dd_arena_free(&arena);

	if (SUCCEEDED(hr) && item != NULL)
	{
		IPropertyStore* prop_store = NULL;
		hr = item->lpVtbl->GetPropertyStore(item, GPS_DEFAULT, &IID_IPropertyStore, (void**)&prop_store);

		if (SUCCEEDED(hr) && prop_store != NULL)
		{
			result = DF_SHELL_PROPS_OK;
			DWORD prop_count = 0;
			hr = prop_store->lpVtbl->GetCount(prop_store, &prop_count);

			bool has_gps_lat = false;
			bool has_gps_lon = false;
			double gps_lat = 0.0;
			double gps_lon = 0.0;
			WCHAR gps_lat_ref[16] = {0};
			WCHAR gps_lon_ref[16] = {0};

			if (SUCCEEDED(hr))
			{
				for (DWORD i = 0; i < prop_count; ++i)
				{
					PROPERTYKEY prop_key;
					memset(&prop_key, 0, sizeof prop_key);
					if (SUCCEEDED(prop_store->lpVtbl->GetAt(prop_store, i, &prop_key)))
					{
						PROPVARIANT prop_var;
						PropVariantInit(&prop_var);
						if (SUCCEEDED(prop_store->lpVtbl->GetValue(prop_store, &prop_key, &prop_var)))
						{
							if (pkey_eq(&prop_key, &PKEY_Music_AlbumArtist))
							{
								properties_out->has_album_artist = true;
								properties_out->album_artist = string_var_interned(&prop_var);
							}
							else if (pkey_eq(&prop_key, &PKEY_Music_Artist))
							{
								properties_out->has_artist = true;
								properties_out->artist = string_var_interned(&prop_var);
							}
							else if (pkey_eq(&prop_key, &PKEY_Title))
							{
								properties_out->has_title = true;
								properties_out->title = string_var_interned(&prop_var);
							}
							else if (pkey_eq(&prop_key, &PKEY_Music_Genre))
							{
								properties_out->has_genre = true;
								properties_out->genre = string_var_interned(&prop_var);
							}
							else if (pkey_eq(&prop_key, &PKEY_Music_AlbumTitle))
							{
								properties_out->has_album = true;
								properties_out->album = string_var_interned(&prop_var);
							}
							else if (pkey_eq(&prop_key, &PKEY_Comment))
							{
								properties_out->has_comment = true;
								properties_out->comment = string_var_interned(&prop_var);
							}
							else if (pkey_eq(&prop_key, &PKEY_Media_Year) && prop_var.vt == VT_UI4)
							{
								properties_out->has_year = true;
								properties_out->year = (uint32_t)prop_var.ulVal;
							}
							else if (pkey_eq(&prop_key, &PKEY_Music_TrackNumber) && prop_var.vt == VT_UI4)
							{
								properties_out->has_track = true;
								properties_out->track = (uint32_t)prop_var.ulVal;
							}
							else if (pkey_eq(&prop_key, &PKEY_Image_HorizontalSize) && prop_var.vt == VT_UI4)
							{
								properties_out->has_width = true;
								properties_out->width = (uint32_t)prop_var.ulVal;
							}
							else if (pkey_eq(&prop_key, &PKEY_Image_VerticalSize) && prop_var.vt == VT_UI4)
							{
								properties_out->has_height = true;
								properties_out->height = (uint32_t)prop_var.ulVal;
							}
							else if (pkey_eq(&prop_key, &PKEY_Photo_Orientation) && prop_var.vt == VT_UI2 &&
							         prop_var.uiVal >= 1 && prop_var.uiVal <= 8)
							{
								properties_out->has_orientation = true;
								properties_out->orientation = (uint16_t)prop_var.uiVal;
							}
							else if (pkey_eq(&prop_key, &PKEY_Photo_DateTaken) && prop_var.vt == VT_FILETIME)
							{
								properties_out->has_date_taken = true;
								properties_out->date_taken = (uint64_t)ft_to_ts(prop_var.filetime);
							}
							else if (pkey_eq(&prop_key, &PKEY_Keywords))
							{
								LPWSTR* strings = NULL;
								ULONG num_strings = 0;
								if (SUCCEEDED(PropVariantToStringVectorAlloc(&prop_var, &strings, &num_strings)) &&
								    strings != NULL)
								{
									df_array_clear(&properties_out->keywords);
									for (ULONG s = 0; s < num_strings; ++s)
									{
										dd_string* slot = (dd_string*)df_array_push(&properties_out->keywords);
										if (slot != NULL)
										{
											*slot = utf16_to_interned(strings[s]);
										}
										CoTaskMemFree(strings[s]);
									}
									CoTaskMemFree(strings);
								}
							}
							else if (pkey_eq(&prop_key, &PKEY_GPS_LatitudeDecimal) && prop_var.vt == VT_R8)
							{
								gps_lat = prop_var.dblVal;
								has_gps_lat = true;
							}
							else if (pkey_eq(&prop_key, &PKEY_GPS_LongitudeDecimal) && prop_var.vt == VT_R8)
							{
								gps_lon = prop_var.dblVal;
								has_gps_lon = true;
							}
							else if (pkey_eq(&prop_key, &PKEY_GPS_LatitudeRef) && prop_var.vt == VT_LPWSTR &&
							         prop_var.pwszVal != NULL)
							{
								wcsncpy_s(gps_lat_ref, 16, prop_var.pwszVal, _TRUNCATE);
							}
							else if (pkey_eq(&prop_key, &PKEY_GPS_LongitudeRef) && prop_var.vt == VT_LPWSTR &&
							         prop_var.pwszVal != NULL)
							{
								wcsncpy_s(gps_lon_ref, 16, prop_var.pwszVal, _TRUNCATE);
							}
							else if ((pkey_eq(&prop_key, &PKEY_ThumbnailStream) ||
							          pkey_eq(&prop_key, &PKEY_Thumbnail)) &&
							         prop_var.vt == VT_STREAM && prop_var.pStream != NULL)
							{
								IStream* stream = prop_var.pStream;
								STATSTG stats;
								memset(&stats, 0, sizeof stats);
								if (SUCCEEDED(stream->lpVtbl->Stat(stream, &stats, STATFLAG_NONAME)))
								{
									const uint64_t thumb_size = stats.cbSize.QuadPart;
									if (thumb_size > 0 && thumb_size <= DF_MAX_SHELL_THUMBNAIL_BYTES)
									{
										df_array_clear(&properties_out->thumbnail);
										if (df_array_reserve(&properties_out->thumbnail, (size_t)thumb_size) == DD_OK)
										{
											properties_out->thumbnail.count = (size_t)thumb_size;
											size_t total_read = 0;
											while (total_read < (size_t)thumb_size)
											{
												ULONG bytes_read = 0;
												const ULONG want = (ULONG)((size_t)thumb_size - total_read);
												if (FAILED(
														stream->lpVtbl->Read(stream,
												                             properties_out->thumbnail.p + total_read,
												                             want, &bytes_read)) ||
												    bytes_read == 0)
												{
													break;
												}
												total_read += bytes_read;
											}
											if (total_read != (size_t)thumb_size)
											{
												df_array_clear(&properties_out->thumbnail);
											}
										}
									}
								}
							}

							PropVariantClear(&prop_var);
						}
					}
				}
			}

			if (has_gps_lat && has_gps_lon)
			{
				double lat = fabs(gps_lat);
				double lon = fabs(gps_lon);
				if (gps_lat_ref[0] == 0)
				{
					lat = gps_lat;
				}
				else if (gps_lat_ref[0] == L'S' || gps_lat_ref[0] == L's')
				{
					lat = -lat;
				}
				if (gps_lon_ref[0] == 0)
				{
					lon = gps_lon;
				}
				else if (gps_lon_ref[0] == L'W' || gps_lon_ref[0] == L'w')
				{
					lon = -lon;
				}
				properties_out->has_latitude = true;
				properties_out->latitude = lat;
				properties_out->has_longitude = true;
				properties_out->longitude = lon;
			}

			prop_store->lpVtbl->Release(prop_store);
		}

		item->lpVtbl->Release(item);
	}

	return result;
}

df_cached_file_properties_response df_get_shell_thumbnail(dd_string path, ld_size requested_extent, bool allow_network,
                                                          df_bgra_pixels* thumbnail_out)
{
	df_cached_file_properties_response result = DF_SHELL_PROPS_FAIL;

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	const wchar_t* path_w = to_shell_path(path, &arena);
	if (path_w == NULL)
	{
		dd_arena_free(&arena);
		return result;
	}

	IShellItemImageFactory* factory = NULL;
	HRESULT hr = SHCreateItemFromParsingName(path_w, NULL, &IID_IShellItemImageFactory, (void**)&factory);
	dd_arena_free(&arena);
	if (FAILED(hr) || factory == NULL)
	{
		return result;
	}

	int32_t extent = df_max_i32(requested_extent.width, requested_extent.height);
	extent = df_max_i32(extent, 32);
	const SIZE size = {extent, extent};

	int flags = SIIGBF_RESIZETOFIT;
	if (!allow_network)
	{
		flags |= SIIGBF_INCACHEONLY;
	}

	HBITMAP hbitmap = NULL;
	hr = factory->lpVtbl->GetImage(factory, size, flags, &hbitmap);
	factory->lpVtbl->Release(factory);

	if (hr == WTS_E_EXTRACTIONPENDING || hr == E_PENDING)
	{
		if (hbitmap != NULL)
		{
			DeleteObject(hbitmap);
		}
		return DF_SHELL_PROPS_PENDING;
	}
	if (FAILED(hr) || hbitmap == NULL)
	{
		if (hbitmap != NULL)
		{
			DeleteObject(hbitmap);
		}
		return result;
	}

	IWICImagingFactory* wic = NULL;
	hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void**)&wic);

	IWICBitmap* wic_bitmap = NULL;
	if (SUCCEEDED(hr) && wic != NULL)
	{
		hr = wic->lpVtbl->CreateBitmapFromHBITMAP(wic, hbitmap, NULL, WICBitmapUseAlpha, &wic_bitmap);
	}

	IWICFormatConverter* converter = NULL;
	if (SUCCEEDED(hr) && wic != NULL)
	{
		hr = wic->lpVtbl->CreateFormatConverter(wic, &converter);
	}

	if (SUCCEEDED(hr) && converter != NULL && wic_bitmap != NULL)
	{
		hr = converter->lpVtbl->Initialize(converter, (IWICBitmapSource*)wic_bitmap, &GUID_WICPixelFormat32bppBGRA,
		                                   WICBitmapDitherTypeNone, NULL, 0.0f, WICBitmapPaletteTypeMedianCut);
	}

	UINT w = 0;
	UINT h = 0;
	if (SUCCEEDED(hr) && converter != NULL)
	{
		hr = converter->lpVtbl->GetSize(converter, &w, &h);
	}

	if (SUCCEEDED(hr) && converter != NULL && w > 0 && h > 0)
	{
		const size_t stride = (size_t)w * 4;
		const size_t total_bytes = stride * (size_t)h;
		df_array_clear(&thumbnail_out->pixels);
		if (df_array_reserve(&thumbnail_out->pixels, total_bytes) == DD_OK)
		{
			thumbnail_out->pixels.count = total_bytes;
			if (SUCCEEDED(converter->lpVtbl->CopyPixels(converter, NULL, (UINT)stride, (UINT)total_bytes,
			                                            thumbnail_out->pixels.p)))
			{
				const uint8_t* px = thumbnail_out->pixels.p;
				size_t transparent = 0;
				size_t sampled = 0;

				for (UINT y = 0; y < h; y += 2)
				{
					const uint8_t* row = px + (size_t)y * stride;
					for (UINT x = 0; x < w; x += 2)
					{
						if (row[(size_t)x * 4 + 3] == 0)
						{
							++transparent;
						}
						++sampled;
					}
				}

				const double transparent_fraction = sampled > 0 ? (double)transparent / (double)sampled : 1.0;
				if (transparent_fraction > 0.10)
				{
					df_array_clear(&thumbnail_out->pixels);
					result = DF_SHELL_PROPS_PENDING;
				}
				else
				{
					thumbnail_out->width = (uint32_t)w;
					thumbnail_out->height = (uint32_t)h;
					result = DF_SHELL_PROPS_OK;
				}
			}
			else
			{
				df_array_clear(&thumbnail_out->pixels);
			}
		}
	}

	if (converter != NULL)
	{
		converter->lpVtbl->Release(converter);
	}
	if (wic_bitmap != NULL)
	{
		wic_bitmap->lpVtbl->Release(wic_bitmap);
	}
	if (wic != NULL)
	{
		wic->lpVtbl->Release(wic);
	}
	DeleteObject(hbitmap);

	return result;
}

bool df_platform_can_print(void)
{
	return true;
}

void df_platform_print(const df_item_set* items)
{
	if (items == NULL)
	{
		return;
	}

	df_array files;
	df_array_init(&files, sizeof(dd_string));
	if (df_item_set_file_paths(items, false, &files) == DD_OK && files.count > 0)
	{
		dd_arena arena;
		dd_arena_init_growable(&arena, df_alloc(), 1024);

		for (size_t i = 0; i < files.count; ++i)
		{
			const dd_string path = *(const dd_string*)df_array_at(&files, i);
			const wchar_t* w = to_shell_path(path, &arena);
			if (w != NULL && w[0] != 0)
			{
				SHELLEXECUTEINFOW sei;
				memset(&sei, 0, sizeof sei);
				sei.cbSize = sizeof sei;
				sei.lpVerb = L"print";
				sei.lpFile = w;
				sei.nShow = SW_SHOWNORMAL;
				ShellExecuteExW(&sei);
			}
		}

		dd_arena_free(&arena);
	}
	df_array_free(&files);
}

bool df_platform_can_share_files(void)
{
	return false;
}

bool df_share_files(dd_view_string paths, dd_string title)
{
	(void)paths;
	(void)title;
	return false;
}

bool df_platform_can_send_mail(void)
{
	HMODULE m = LoadLibraryW(L"MAPI32.DLL");
	if (m != NULL)
	{
		FreeLibrary(m);
		return true;
	}
	return false;
}

df_mail_result df_send_mail(dd_view_string paths)
{
	if (paths.len == 0)
	{
		return DF_MAIL_FAILED;
	}

	HMODULE mapi = LoadLibraryW(L"MAPI32.DLL");
	if (mapi == NULL)
	{
		return DF_MAIL_FAILED;
	}

	LPMAPISENDMAILW send_mail_w = (LPMAPISENDMAILW)(void*)GetProcAddress(mapi, "MAPISendMailW");
	if (send_mail_w == NULL)
	{
		FreeLibrary(mapi);
		return DF_MAIL_FAILED;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 2048);

	MapiFileDescW* files = (MapiFileDescW*)dd_arena_alloc(&arena, paths.len * sizeof(MapiFileDescW),
	                                                      _Alignof(MapiFileDescW));
	if (files == NULL)
	{
		dd_arena_free(&arena);
		FreeLibrary(mapi);
		return DF_MAIL_FAILED;
	}
	memset(files, 0, paths.len * sizeof(MapiFileDescW));

	ULONG count = 0;
	for (size_t i = 0; i < paths.len; ++i)
	{
		const wchar_t* wp = to_shell_path(paths.p[i], &arena);
		if (wp != NULL && wp[0] != 0)
		{
			files[count].nPosition = (ULONG)-1;
			files[count].lpszPathName = (PWSTR)(uintptr_t)wp;
			const dd_string name = sys_path_file_name(paths.p[i]);
			const wchar_t* wn = to_shell_path(name, &arena);
			files[count].lpszFileName = (PWSTR)(uintptr_t)(wn != NULL ? wn : wp);
			++count;
		}
	}

	MapiMessageW msg;
	memset(&msg, 0, sizeof msg);
	msg.nFileCount = count;
	msg.lpFiles = files;

	const ULONG res = send_mail_w(0, 0, &msg, MAPI_DIALOG | MAPI_LOGON_UI, 0);

	dd_arena_free(&arena);
	FreeLibrary(mapi);

	if (res == SUCCESS_SUCCESS)
	{
		return DF_MAIL_SENT;
	}
	if (res == MAPI_E_USER_ABORT || res == MAPI_USER_ABORT)
	{
		return DF_MAIL_CANCELED;
	}
	return DF_MAIL_FAILED;
}

bool df_platform_can_eject(void)
{
	return true;
}

bool df_platform_eject(dd_string path)
{
	if (path.len < 2 || path.p[1] != ':')
	{
		return false;
	}

	const wchar_t drive_letter = (wchar_t)path.p[0];
	wchar_t vol_path[8] = {L'\\', L'\\', L'.', L'\\', drive_letter, L':', 0};

	HANDLE h = CreateFileW(vol_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
	                       OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
	{
		h = CreateFileW(vol_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	}
	if (h == INVALID_HANDLE_VALUE)
	{
		return false;
	}

	DWORD bytes = 0;
	(void)DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &bytes, NULL);
	(void)DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &bytes, NULL);
	const BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_EJECT_MEDIA, NULL, 0, NULL, 0, &bytes, NULL);
	CloseHandle(h);
	return ok != FALSE;
}

bool df_platform_can_show_file_properties(void)
{
	return true;
}

static IDataObject* create_data_object_for_paths(dd_view_string paths, dd_arena* arena)
{
	if (paths.len == 0)
	{
		return NULL;
	}

	PIDLIST_ABSOLUTE* pidls = (PIDLIST_ABSOLUTE*)dd_arena_alloc(arena, paths.len * sizeof(PIDLIST_ABSOLUTE),
	                                                            _Alignof(PIDLIST_ABSOLUTE));
	if (pidls == NULL)
	{
		return NULL;
	}

	UINT count = 0;
	for (size_t i = 0; i < paths.len; ++i)
	{
		const wchar_t* w = to_shell_path(paths.p[i], arena);
		if (w != NULL && w[0] != 0)
		{
			PIDLIST_ABSOLUTE pidl = NULL;
			if (SUCCEEDED(SHParseDisplayName(w, NULL, &pidl, 0, NULL)) && pidl != NULL)
			{
				pidls[count++] = pidl;
			}
		}
	}

	IDataObject* data_obj = NULL;
	if (count > 0)
	{
		(void)SHCreateDataObject(NULL, count, (PCUITEMID_CHILD_ARRAY)pidls, NULL, &IID_IDataObject, (void**)&data_obj);
	}

	for (UINT i = 0; i < count; ++i)
	{
		ILFree(pidls[i]);
	}

	return data_obj;
}

void df_show_file_properties(ui_window* window, dd_view_string paths)
{
	if (paths.len == 0)
	{
		return;
	}

	HWND hwnd = window != NULL ? (HWND)pf_window_native(ui_window_key(window)) : NULL;
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);

	if (paths.len == 1)
	{
		const wchar_t* w = to_shell_path(paths.p[0], &arena);
		if (w != NULL && w[0] != 0)
		{
			SHELLEXECUTEINFOW sei;
			memset(&sei, 0, sizeof sei);
			sei.cbSize = sizeof sei;
			sei.fMask = SEE_MASK_INVOKEIDLIST;
			sei.hwnd = hwnd;
			sei.lpVerb = L"properties";
			sei.lpFile = w;
			sei.nShow = SW_SHOW;
			ShellExecuteExW(&sei);
		}
	}
	else
	{
		IDataObject* data_obj = create_data_object_for_paths(paths, &arena);
		if (data_obj != NULL)
		{
			(void)SHMultiFileProperties(data_obj, 0);
			data_obj->lpVtbl->Release(data_obj);
		}
	}

	dd_arena_free(&arena);
}

static bool verify_installer_signature(const wchar_t* file_path, dd_string expected_signer, dd_error* error)
{
	WINTRUST_FILE_INFO file_info;
	memset(&file_info, 0, sizeof file_info);
	file_info.cbStruct = sizeof file_info;
	file_info.pcwszFilePath = file_path;

	WINTRUST_DATA wtd;
	memset(&wtd, 0, sizeof wtd);
	wtd.cbStruct = sizeof wtd;
	wtd.dwUIChoice = WTD_UI_NONE;
	wtd.fdwRevocationChecks = WTD_REVOKE_NONE;
	wtd.dwUnionChoice = WTD_CHOICE_FILE;
	wtd.pFile = &file_info;
	wtd.dwStateAction = WTD_STATEACTION_VERIFY;

	GUID policy_guid = WINTRUST_ACTION_GENERIC_VERIFY_V2;
	const LONG trust_status = WinVerifyTrust(NULL, &policy_guid, &wtd);
	wtd.dwStateAction = WTD_STATEACTION_CLOSE;
	(void)WinVerifyTrust(NULL, &policy_guid, &wtd);

	if (trust_status != ERROR_SUCCESS)
	{
		if (error != NULL)
		{
			snprintf(error->text, sizeof error->text, "signature verification failed (0x%08lx)",
			         (unsigned long)trust_status);
			error->status = DD_REFUSED;
		}
		return false;
	}

	if (expected_signer.len == 0)
	{
		return true;
	}

	HCERTSTORE store = NULL;
	HCRYPTMSG msg = NULL;
	bool signer_ok = false;

	if (CryptQueryObject(CERT_QUERY_OBJECT_FILE, file_path, CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
	                     CERT_QUERY_FORMAT_FLAG_BINARY, 0, NULL, NULL, NULL, &store, &msg, NULL) &&
	    store != NULL && msg != NULL)
	{
		DWORD signer_info_size = 0;
		if (CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, NULL, &signer_info_size) && signer_info_size > 0)
		{
			dd_arena arena;
			dd_arena_init_growable(&arena, df_alloc(), 1024);
			CMSG_SIGNER_INFO* signer_info = (CMSG_SIGNER_INFO*)dd_arena_alloc(&arena, signer_info_size,
			                                                                  _Alignof(CMSG_SIGNER_INFO));
			if (signer_info != NULL && CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, signer_info, &signer_info_size))
			{
				CERT_INFO cert_info;
				memset(&cert_info, 0, sizeof cert_info);
				cert_info.Issuer = signer_info->Issuer;
				cert_info.SerialNumber = signer_info->SerialNumber;
				PCCERT_CONTEXT cert = CertFindCertificateInStore(store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0,
				                                                 CERT_FIND_SUBJECT_CERT, &cert_info, NULL);
				if (cert != NULL)
				{
					wchar_t name_w[256] = {0};
					if (CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, name_w, 256) > 1)
					{
						dd_string name_utf8 = df_string_empty();
						if (sys_utf16_to_utf8(dd_view_u16_make((const uint16_t*)name_w, wcslen(name_w)), &arena,
						                      &name_utf8) == DD_OK)
						{
							signer_ok = dd_string_eq(name_utf8, expected_signer);
						}
					}
					CertFreeCertificateContext(cert);
				}
			}
			dd_arena_free(&arena);
		}
	}

	if (msg != NULL)
	{
		CryptMsgClose(msg);
	}
	if (store != NULL)
	{
		CertCloseStore(store, 0);
	}

	if (!signer_ok && error != NULL)
	{
		df_text_copy(dd_slice_of((uint8_t*)error->text, sizeof error->text), df_cs("unexpected installer signer"));
		error->status = DD_REFUSED;
	}
	return signer_ok;
}

dd_status df_platform_install(dd_string installer_path, dd_string target_folder, dd_string expected_signer,
                              dd_error* error)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);

	const wchar_t* w_installer = to_shell_path(installer_path, &arena);
	if (w_installer == NULL || w_installer[0] == 0)
	{
		dd_arena_free(&arena);
		if (error != NULL)
		{
			df_text_copy(dd_slice_of((uint8_t*)error->text, sizeof error->text), df_cs("invalid installer path"));
			error->status = DD_INVALID_ARGUMENT;
		}
		return DD_INVALID_ARGUMENT;
	}

	if (!verify_installer_signature(w_installer, expected_signer, error))
	{
		dd_arena_free(&arena);
		return DD_REFUSED;
	}

	const wchar_t* params = NULL;
	if (target_folder.len > 0)
	{
		const wchar_t* w_target = to_shell_path(target_folder, &arena);
		if (w_target == NULL || w_target[0] == 0)
		{
			dd_arena_free(&arena);
			return dd_fail(error, DD_INVALID_ARGUMENT, df_cs("invalid installation folder"));
		}
		/* NSIS takes the rest of the command line after /D=, including spaces, without quotes. */
		const size_t cap = wcslen(w_target) + 4;
		wchar_t* pbuf = (wchar_t*)dd_arena_alloc(&arena, cap * sizeof(wchar_t), _Alignof(wchar_t));
		if (pbuf == NULL)
		{
			dd_arena_free(&arena);
			return dd_fail(error, DD_NO_MEMORY, df_cs("cannot prepare installation folder"));
		}
		_snwprintf_s(pbuf, cap, _TRUNCATE, L"/D=%s", w_target);
		params = pbuf;
	}

	SHELLEXECUTEINFOW sei;
	memset(&sei, 0, sizeof sei);
	sei.cbSize = sizeof sei;
	sei.lpVerb = L"open";
	sei.lpFile = w_installer;
	sei.lpParameters = params;
	sei.nShow = SW_SHOWNORMAL;

	if (!ShellExecuteExW(&sei))
	{
		const DWORD err_code = GetLastError();
		dd_arena_free(&arena);
		const dd_status st = err_code == ERROR_CANCELLED ? DD_CANCELLED : DD_IO;
		if (error != NULL)
		{
			snprintf(error->text, sizeof error->text, "ShellExecuteExW failed (%lu)", (unsigned long)err_code);
			error->status = st;
		}
		return st;
	}

	dd_arena_free(&arena);
	return DD_OK;
}

void df_platform_assoc_handlers(dd_string extension, df_array* out)
{
	if (extension.len == 0 || out == NULL)
	{
		return;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 512);
	const wchar_t* w_ext = to_shell_path(extension, &arena);
	if (w_ext == NULL || w_ext[0] == 0)
	{
		dd_arena_free(&arena);
		return;
	}

	IEnumAssocHandlers* enum_handlers = NULL;
	if (SUCCEEDED(SHAssocEnumHandlers(w_ext, ASSOC_FILTER_RECOMMENDED, &enum_handlers)) && enum_handlers != NULL)
	{
		IAssocHandler* handler = NULL;
		ULONG fetched = 0;
		while (enum_handlers->lpVtbl->Next(enum_handlers, 1, &handler, &fetched) == S_OK && fetched == 1 &&
		       handler != NULL)
		{
			LPWSTR ui_name = NULL;
			if (SUCCEEDED(handler->lpVtbl->GetUIName(handler, &ui_name)) && ui_name != NULL)
			{
				df_assoc_handler* item = (df_assoc_handler*)df_array_push(out);
				if (item != NULL)
				{
					item->name = utf16_to_interned(ui_name);
					item->weight = 1;
				}
				CoTaskMemFree(ui_name);
			}
			handler->lpVtbl->Release(handler);
			handler = NULL;
		}
		enum_handlers->lpVtbl->Release(enum_handlers);
	}

	dd_arena_free(&arena);
}

bool df_platform_invoke_assoc_handler(dd_string extension, dd_string handler_name, dd_view_string paths)
{
	if (extension.len == 0 || handler_name.len == 0 || paths.len == 0)
	{
		return false;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	const wchar_t* w_ext = to_shell_path(extension, &arena);
	if (w_ext == NULL || w_ext[0] == 0)
	{
		dd_arena_free(&arena);
		return false;
	}

	bool invoked = false;
	IEnumAssocHandlers* enum_handlers = NULL;
	if (SUCCEEDED(SHAssocEnumHandlers(w_ext, ASSOC_FILTER_RECOMMENDED, &enum_handlers)) && enum_handlers != NULL)
	{
		IAssocHandler* handler = NULL;
		ULONG fetched = 0;
		while (!invoked && enum_handlers->lpVtbl->Next(enum_handlers, 1, &handler, &fetched) == S_OK && fetched == 1 &&
		       handler != NULL)
		{
			LPWSTR ui_name = NULL;
			if (SUCCEEDED(handler->lpVtbl->GetUIName(handler, &ui_name)) && ui_name != NULL)
			{
				const dd_string name = utf16_to_interned(ui_name);
				if (dd_string_eq(name, handler_name))
				{
					IDataObject* data_obj = create_data_object_for_paths(paths, &arena);
					if (data_obj != NULL)
					{
						invoked = SUCCEEDED(handler->lpVtbl->Invoke(handler, data_obj));
						data_obj->lpVtbl->Release(data_obj);
					}
				}
				CoTaskMemFree(ui_name);
			}
			handler->lpVtbl->Release(handler);
			handler = NULL;
		}
		enum_handlers->lpVtbl->Release(enum_handlers);
	}

	dd_arena_free(&arena);
	return invoked;
}

dd_status df_platform_copy_symlink(dd_string src, dd_string dst, bool replace_existing, dd_error* error)
{
	(void)src;
	(void)dst;
	(void)replace_existing;
	(void)error;
	return DD_UNSUPPORTED;
}

#endif
