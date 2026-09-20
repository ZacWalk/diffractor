// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for Diffractor's own Windows integration, the counterpart of test_platform_linux.c:
// the application manifest, FFmpeg D3D11VA decode-device selection on the render adapter/device,
// clipboard materialization of loaded images, and the Recycle Bin's translated wording. Library-level
// Windows platform and renderer tests live in libdesktop's own test suites.

#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#if defined(_WIN32)

#include "app_text.h"
#include "av_format.h"
#include "files.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <d3d11.h>
#include <dxgi.h>
#include <windows.h>

#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>

#include <stdio.h>
#include <string.h>

// The manifest makes Windows report its own version, which Share and the snap layouts are offered by, lends the
// process Common Controls 6 for its task dialogs, makes its code page UTF-8 and declares per-monitor DPI. Windows
// reads it for an executable only as resource 1: under any other number the program still built and ran, as if on
// Windows 8 and with none of them.
static void should_run_under_the_application_manifest(dd_test* t)
{
	df_expect_bool_eq(t, true, FindResourceW(NULL, CREATEPROCESS_MANIFEST_RESOURCE_ID, RT_MANIFEST) != NULL,
	                  "the manifest is the resource Windows reads for a process", __FILE__, __LINE__);

	// RtlGetVersion answers the version whatever the manifest says, so it is what the manifest is held to.
	typedef LONG(WINAPI * rtl_get_version_fn)(OSVERSIONINFOW*);
	const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
	const rtl_get_version_fn rtl_get_version =
		ntdll != NULL ? (rtl_get_version_fn)GetProcAddress(ntdll, "RtlGetVersion") : NULL;
	OSVERSIONINFOW actual = {0};
	actual.dwOSVersionInfoSize = sizeof actual;
	if (rtl_get_version == NULL || rtl_get_version(&actual) != 0)
	{
		return;
	}

	typedef BOOL(WINAPI * get_version_ex_fn)(OSVERSIONINFOW*);
	const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
	const get_version_ex_fn get_version_ex =
		kernel32 != NULL ? (get_version_ex_fn)GetProcAddress(kernel32, "GetVersionExW") : NULL;
	OSVERSIONINFOW reported = {0};
	reported.dwOSVersionInfoSize = sizeof reported;
	if (get_version_ex != NULL && get_version_ex(&reported))
	{
		df_expect_u32_eq(t, (uint32_t)actual.dwMajorVersion, (uint32_t)reported.dwMajorVersion,
		                 "Windows reports its own version to the process", __FILE__, __LINE__);
	}

	// Windows 10 version 1903 is the first to honour a manifest's UTF-8 code page.
	if (actual.dwMajorVersion > 10 || (actual.dwMajorVersion == 10 && actual.dwBuildNumber >= 18362))
	{
		df_expect_u32_eq(t, (uint32_t)CP_UTF8, (uint32_t)GetACP(), "the process code page is UTF-8", __FILE__,
		                 __LINE__);
	}
}

static bool same_adapter(const LUID a, const LUID b)
{
	return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

typedef struct listed_adapter
{
	LUID luid;
	bool makes_video_devices;
} listed_adapter;

// In the order Windows lists them, so the first is the default FFmpeg would take when left to choose.
static df_array list_adapters(void)
{
	df_array result;
	df_array_init(&result, sizeof(listed_adapter));
	IDXGIFactory1* factory = NULL;
	if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void**)&factory)) || factory == NULL)
	{
		return result;
	}

	IDXGIAdapter1* adapter = NULL;
	for (UINT i = 0; SUCCEEDED(factory->lpVtbl->EnumAdapters1(factory, i, &adapter)); ++i)
	{
		DXGI_ADAPTER_DESC1 desc = {0};
		if (SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &desc)))
		{
			ID3D11Device* device = NULL;
			const bool makes_video = SUCCEEDED(D3D11CreateDevice((IDXGIAdapter*)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL,
			                                                     D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0,
			                                                     D3D11_SDK_VERSION, &device, NULL, NULL));
			if (device != NULL)
			{
				device->lpVtbl->Release(device);
			}
			listed_adapter* slot = (listed_adapter*)df_array_push(&result);
			if (slot != NULL)
			{
				slot->luid = desc.AdapterLuid;
				slot->makes_video_devices = makes_video;
			}
		}
		adapter->lpVtbl->Release(adapter);
		adapter = NULL;
	}

	factory->lpVtbl->Release(factory);
	return result;
}

static LUID adapter_of(const AVBufferRef* hw_device)
{
	LUID empty = {0};
	const AVHWDeviceContext* ctx = (const AVHWDeviceContext*)hw_device->data;
	const AVD3D11VADeviceContext* hwctx = (const AVD3D11VADeviceContext*)ctx->hwctx;
	IDXGIDevice* dxgi_device = NULL;
	IDXGIAdapter* adapter = NULL;
	DXGI_ADAPTER_DESC desc = {0};
	LUID out = empty;

	if (hwctx->device != NULL &&
	    SUCCEEDED(hwctx->device->lpVtbl->QueryInterface(hwctx->device, &IID_IDXGIDevice, (void**)&dxgi_device)) &&
	    dxgi_device != NULL)
	{
		if (SUCCEEDED(dxgi_device->lpVtbl->GetAdapter(dxgi_device, &adapter)) && adapter != NULL)
		{
			if (SUCCEEDED(adapter->lpVtbl->GetDesc(adapter, &desc)))
			{
				out = desc.AdapterLuid;
			}
			adapter->lpVtbl->Release(adapter);
		}
		dxgi_device->lpVtbl->Release(dxgi_device);
	}

	return out;
}

// Left to itself FFmpeg made the decode device on whichever adapter was the default when the first
// video opened. Where that was not the renderer's, the shared-texture bridge could not cross to it and
// every frame went through system memory. The adapters asked about here are the last ones listed,
// which are never that default wherever there are two: on every machine since Windows 8 the
// Microsoft Basic Render Driver is listed after the GPUs.
static void should_create_the_decode_device_on_the_render_adapter(dd_test* t)
{
	df_expect_bool_eq(t, true, df_av_platform_create_hw_device((int32_t)AV_HWDEVICE_TYPE_DXVA2) == NULL,
	                  "a device the renderer cannot present from is not made", __FILE__, __LINE__);

	df_array adapters = list_adapters();
	if (adapters.count == 0)
	{
		df_array_free(&adapters);
		return;
	}

	const listed_adapter* last_entry = (const listed_adapter*)df_array_at(&adapters, adapters.count - 1);
	const LUID last = last_entry->luid;
	DXGI_ADAPTER_DESC1 found = {0};
	IDXGIAdapter1* adapter =
		(IDXGIAdapter1*)df_av_platform_find_adapter_by_luid((uint32_t)last.LowPart, (int32_t)last.HighPart);
	df_expect_bool_eq(t, true,
	                  adapter != NULL && SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &found)) &&
	                      same_adapter(last, found.AdapterLuid),
	                  "an adapter is found by what it is, not where it is listed", __FILE__, __LINE__);
	if (adapter != NULL)
	{
		adapter->lpVtbl->Release(adapter);
	}
	IDXGIAdapter1* none_adapter = (IDXGIAdapter1*)df_av_platform_find_adapter_by_luid(0, 0);
	df_expect_bool_eq(t, true, none_adapter == NULL, "and none for the renderer that is not there", __FILE__, __LINE__);
	if (none_adapter != NULL)
	{
		none_adapter->lpVtbl->Release(none_adapter);
	}

	const listed_adapter* video = NULL;
	for (size_t i = adapters.count; i > 0; --i)
	{
		const listed_adapter* cand = (const listed_adapter*)df_array_at(&adapters, i - 1);
		if (cand->makes_video_devices)
		{
			video = cand;
			break;
		}
	}
	if (video == NULL)
	{
		df_array_free(&adapters);
		return;
	}

	df_av_platform_set_render_adapter_for_test((uint32_t)video->luid.LowPart, (int32_t)video->luid.HighPart);
	// Without a render device to decode on, the decoder is given a device of its own on that adapter.
	df_av_platform_set_render_device_for_test(NULL);

	AVBufferRef* device = df_av_platform_create_hw_device((int32_t)AV_HWDEVICE_TYPE_D3D11VA);
	if (df_expect_bool_eq(t, true, device != NULL, "a decode device is made", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, same_adapter(video->luid, adapter_of(device)),
		                  "on the adapter the renderer draws with", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_av_platform_hw_device_usable(device), "and FFmpeg can decode on it", __FILE__,
		                  __LINE__);
	}
	av_buffer_unref(&device);

	df_av_platform_clear_render_overrides_for_test();
	df_array_free(&adapters);
}

// Decoding on the render device copies each picture once, on one device, into the texture the renderer
// draws, where a device of its own costs two copies a frame through a texture shared between the devices.
// So a render device that carries the video interfaces is the decode device.
static void should_decode_on_the_render_device_when_it_carries_video(dd_test* t)
{
	df_array adapters = list_adapters();
	df_expect_bool_eq(t, true, adapters.count > 0, "an adapter is listed", __FILE__, __LINE__);

	const listed_adapter* video = NULL;
	for (size_t i = 0; i < adapters.count; ++i)
	{
		const listed_adapter* cand = (const listed_adapter*)df_array_at(&adapters, i);
		if (cand->makes_video_devices)
		{
			video = cand;
			break;
		}
	}
	if (video == NULL)
	{
		df_array_free(&adapters);
		return;
	}

	IDXGIAdapter1* adapter =
		(IDXGIAdapter1*)df_av_platform_find_adapter_by_luid((uint32_t)video->luid.LowPart, (int32_t)video->luid.HighPart);
	ID3D11Device* render = NULL;
	const bool created =
		adapter != NULL &&
		SUCCEEDED(D3D11CreateDevice((IDXGIAdapter*)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL,
	                                D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0,
	                                D3D11_SDK_VERSION, &render, NULL, NULL));
	if (adapter != NULL)
	{
		adapter->lpVtbl->Release(adapter);
	}
	if (!df_expect_bool_eq(t, true, created && render != NULL, "a render device with the video interfaces", __FILE__,
	                       __LINE__))
	{
		if (render != NULL)
		{
			render->lpVtbl->Release(render);
		}
		df_array_free(&adapters);
		return;
	}

	df_av_platform_set_render_adapter_for_test((uint32_t)video->luid.LowPart, (int32_t)video->luid.HighPart);
	df_av_platform_set_render_device_for_test(render);

	AVBufferRef* device = df_av_platform_create_hw_device((int32_t)AV_HWDEVICE_TYPE_D3D11VA);
	if (df_expect_bool_eq(t, true, device != NULL, "a decode device is made", __FILE__, __LINE__))
	{
		const AVHWDeviceContext* ctx = (const AVHWDeviceContext*)device->data;
		const AVD3D11VADeviceContext* hwctx = (const AVD3D11VADeviceContext*)ctx->hwctx;
		df_expect_bool_eq(t, true, hwctx->device == render, "and it is the render device itself", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_av_platform_hw_device_usable(device), "which FFmpeg can decode on", __FILE__,
		                  __LINE__);
	}
	av_buffer_unref(&device);

	df_av_platform_clear_render_overrides_for_test();
	render->lpVtbl->Release(render);
	df_array_free(&adapters);
}

static void test_lock_inc(void* context)
{
	int32_t* held = (int32_t*)context;
	*held += 1;
}

static void test_lock_dec(void* context)
{
	int32_t* held = (int32_t*)context;
	*held -= 1;
}

// The renderer copies a hardware picture out of the decoder's surface under the lock the decoder takes
// around it, so the lock a picture lends must be that device's own: its functions, with its context.
static void should_lend_the_renderer_the_decode_device_lock(dd_test* t)
{
	AVBufferRef* device = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
	if (!df_expect_bool_eq(t, true, device != NULL, "a D3D11VA device context", __FILE__, __LINE__))
	{
		return;
	}

	int32_t held = 0;
	AVD3D11VADeviceContext* hwctx = (AVD3D11VADeviceContext*)((AVHWDeviceContext*)device->data)->hwctx;
	hwctx->lock = test_lock_inc;
	hwctx->unlock = test_lock_dec;
	hwctx->lock_ctx = &held;

	AVBufferRef* frames = av_hwframe_ctx_alloc(device);
	if (!df_expect_bool_eq(t, true, frames != NULL, "a frames context on it", __FILE__, __LINE__))
	{
		av_buffer_unref(&device);
		return;
	}

	df_av_video_picture picture = {0};
	df_av_platform_decode_lock((const AVHWFramesContext*)frames->data, &picture);
	df_expect_bool_eq(t, true, picture.lock != NULL && picture.unlock != NULL, "the picture carries a lock", __FILE__,
	                  __LINE__);

	if (picture.lock != NULL && picture.unlock != NULL)
	{
		picture.lock(picture.lock_ctx);
		df_expect_i32_eq(t, 1, held, "which is the device's own", __FILE__, __LINE__);
		picture.unlock(picture.lock_ctx);
		df_expect_i32_eq(t, 0, held, "and is released with the device's own", __FILE__, __LINE__);
	}

	df_av_video_picture none = {0};
	df_av_platform_decode_lock(NULL, &none);
	df_expect_bool_eq(t, true, none.lock == NULL && none.unlock == NULL, "a picture with no device carries none",
	                  __FILE__, __LINE__);

	av_buffer_unref(&frames);
	av_buffer_unref(&device);
}

/* The C++ case probed the OLE data object the platform made of the picture: CF_BITMAP, CF_DIB and PNG offers. The offers
   are libdesktop's now (pf_clipboard_set: DIB, DIBV5 and PNG, tested in its platform tests); what Diffractor hands it is
   checked here. */
static void should_materialize_advertised_clipboard_images(dd_test* t)
{
	df_files ff;
	if (!DD_EXPECT_OK(t, df_files_init(&ff)))
	{
		return;
	}

	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string test_folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string test_jpg = df_path_combine(test_folder, df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));

	df_file_load_result loaded = df_files_load(&ff, test_jpg, false, DF_DECODE_INTENT_DISPLAY);
	if (!df_expect_bool_eq(t, true, loaded.success, "test image loads", __FILE__, __LINE__))
	{
		df_file_load_result_free(&loaded);
		df_files_free(&ff);
		return;
	}

	const ld_size dims = df_file_load_result_dimensions(&loaded);
	const pf_clip_data clip = df_clipboard_image_of(&loaded);

	df_expect_bool_eq(t, true, clip.image.pixels != NULL, "clipboard image carries pixels", __FILE__, __LINE__);
	df_expect_i32_eq(t, dims.width, clip.image.width, "clipboard image width", __FILE__, __LINE__);
	df_expect_i32_eq(t, dims.height, clip.image.height, "clipboard image height", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  clip.image.format == DD_PIXEL_BGRA8 || clip.image.format == DD_PIXEL_BGRX8,
	                  "clipboard image is BGRA8 or BGRX8", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, clip.image.stride >= (ptrdiff_t)dims.width * 4, "clipboard image stride", __FILE__,
	                  __LINE__);

	(void)df_clipboard_image_of(NULL);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
}

static void should_keep_the_recycle_bins_words_on_windows(dd_test* t)
{
	// Windows keeps the text its translations are of; the Trash's is Linux's.
	const sys_environment_facts facts = sys_environment_facts_now();
	df_expect_bool_eq(t, false, df_wastebasket_is_trash((sys_os_family)facts.family),
	                  "Windows' wastebasket is not a Trash", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_wastebasket_text(DF_T_DELETE_NO_RECYCLE_WARNING, DF_T_DELETE_NO_TRASH_WARNING) ==
	                      DF_T_DELETE_NO_RECYCLE_WARNING,
	                  "so the warning is the one about a network path", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_wastebasket_plural(DF_P_DELETE_INFO_FMT, DF_P_DELETE_INFO_TRASH_FMT) == DF_P_DELETE_INFO_FMT,
	                  "and Delete says it will recycle when Windows can", __FILE__, __LINE__);
}

static const dd_test_case platform_win_cases[] = {
	{"Should run under the application manifest", should_run_under_the_application_manifest},
	{"Should create the decode device on the render adapter", should_create_the_decode_device_on_the_render_adapter},
	{"Should decode on the render device when it carries video", should_decode_on_the_render_device_when_it_carries_video},
	{"Should lend the renderer the decode device's lock", should_lend_the_renderer_the_decode_device_lock},
	// PLAT-004 - advertised clipboard image formats are materializable.
	{"Should materialize advertised clipboard images", should_materialize_advertised_clipboard_images},
	{"Should keep the Recycle Bin's words on Windows", should_keep_the_recycle_bins_words_on_windows},
};

const dd_test_suite df_test_platform_win_suite = {
	"platform_win",
	platform_win_cases,
	sizeof platform_win_cases / sizeof platform_win_cases[0],
};

#endif
