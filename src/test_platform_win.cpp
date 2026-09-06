// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for Diffractor's own Windows integration, the counterpart of test_platform_linux.cpp:
// the application manifest, FFmpeg D3D11VA decode-device selection on the render adapter/device,
// clipboard materialization of loaded images, and the Recycle Bin's translated wording. Library-level
// Windows platform and renderer tests live in libdesktop's own test suites.

#include "pch.h"
#include "libdesktop/platform/win32.h"
#include "libdesktop/render/win32.h"
#include "av_format.h"

#include "test_fixtures.h"
#include "app_text.h"

extern "C"
{
#include "libavutil/hwcontext.h"
#include "libavutil/hwcontext_d3d11va.h"
}

// The manifest makes Windows report its own version, which Share and the snap layouts are offered by, lends the
// process Common Controls 6 for its task dialogs, makes its code page UTF-8 and declares per-monitor DPI. Windows
// reads it for an executable only as resource 1: under any other number the program still built and ran, as if on
// Windows 8 and with none of them.
static void should_run_under_the_application_manifest()
{
	assert_equal(true, FindResourceW(nullptr, CREATEPROCESS_MANIFEST_RESOURCE_ID, RT_MANIFEST) != nullptr,
	             "the manifest is the resource Windows reads for a process");

	// RtlGetVersion answers the version whatever the manifest says, so it is what the manifest is held to.
	using rtl_get_version_fn = LONG(WINAPI*)(OSVERSIONINFOW*);
	const auto ntdll = GetModuleHandleW(L"ntdll.dll");
	const auto rtl_get_version = ntdll ? reinterpret_cast<rtl_get_version_fn>(GetProcAddress(ntdll, "RtlGetVersion"))
	                                   : nullptr;
	OSVERSIONINFOW actual = {};
	actual.dwOSVersionInfoSize = sizeof(actual);
	if (!rtl_get_version || rtl_get_version(&actual) != 0) return;

#pragma warning(push)
#pragma warning(disable : 4996)
	OSVERSIONINFOW reported = {};
	reported.dwOSVersionInfoSize = sizeof(reported);
	GetVersionExW(&reported);
#pragma warning(pop)
	assert_equal(static_cast<uint32_t>(actual.dwMajorVersion), static_cast<uint32_t>(reported.dwMajorVersion),
	             "Windows reports its own version to the process");

	// Windows 10 version 1903 is the first to honour a manifest's UTF-8 code page.
	if (actual.dwMajorVersion > 10 || (actual.dwMajorVersion == 10 && actual.dwBuildNumber >= 18362))
		assert_equal(static_cast<uint32_t>(CP_UTF8), static_cast<uint32_t>(GetACP()), "the process code page is UTF-8");
}

static bool same_adapter(const LUID a, const LUID b)
{
	return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

struct listed_adapter
{
	LUID luid = {};
	bool makes_video_devices = false;
};

// In the order Windows lists them, so the first is the default FFmpeg would take when left to choose.
static std::vector<listed_adapter> list_adapters()
{
	std::vector<listed_adapter> result;
	ComPtr<IDXGIFactory1> factory;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return result;

	ComPtr<IDXGIAdapter1> adapter;

	for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i)
	{
		DXGI_ADAPTER_DESC1 desc = {};
		if (FAILED(adapter->GetDesc1(&desc))) continue;

		ComPtr<ID3D11Device> device;
		const auto makes_video = SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
		                                                     D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
		                                                     D3D11_SDK_VERSION, &device, nullptr, nullptr));
		result.push_back({desc.AdapterLuid, makes_video});
	}

	return result;
}

static LUID adapter_of(const AVBufferRef* hw_device)
{
	const auto* const ctx = reinterpret_cast<const AVHWDeviceContext*>(hw_device->data);
	const auto* const hwctx = static_cast<const AVD3D11VADeviceContext*>(ctx->hwctx);
	ComPtr<IDXGIDevice> dxgi_device;
	ComPtr<IDXGIAdapter> adapter;
	DXGI_ADAPTER_DESC desc = {};

	if (hwctx->device && SUCCEEDED(hwctx->device->QueryInterface(IID_PPV_ARGS(&dxgi_device))) &&
	    SUCCEEDED(dxgi_device->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc)))
	{
		return desc.AdapterLuid;
	}

	return {};
}

// Left to itself FFmpeg made the decode device on whichever adapter was the default when the first
// video opened. Where that was not the renderer's, the shared-texture bridge could not cross to it and
// every frame went through system memory. The adapters asked about here are the last ones listed,
// which are never that default wherever there are two: on every machine since Windows 8 the
// Microsoft Basic Render Driver is listed after the GPUs.
static void should_create_the_decode_device_on_the_render_adapter()
{
	assert_equal(true, av_platform_create_hw_device(AV_HWDEVICE_TYPE_DXVA2) == nullptr,
	             "a device the renderer cannot present from is not made");

	const auto adapters = list_adapters();
	if (adapters.empty()) return;

	const auto last = adapters.back().luid;
	DXGI_ADAPTER_DESC1 found = {};
	const auto adapter = find_adapter_by_luid(last);
	assert_equal(true, adapter && SUCCEEDED(adapter->GetDesc1(&found)) && same_adapter(last, found.AdapterLuid),
	             "an adapter is found by what it is, not where it is listed");
	assert_equal(true, find_adapter_by_luid({}) == nullptr, "and none for the renderer that is not there");

	const auto video = std::ranges::find_if(adapters.rbegin(), adapters.rend(),
	                                        [](const listed_adapter& a) { return a.makes_video_devices; });
	if (video == adapters.rend()) return;

	const auto previous = render_adapter();
	const auto previous_device = render_device();
	const core::scope_exit restore([previous, previous_device]
	{
		publish_render_adapter(previous);
		publish_render_device(previous_device);
	});
	publish_render_adapter(video->luid);
	// Without a render device to decode on, the decoder is given a device of its own on that adapter.
	publish_render_device(nullptr);

	auto* device = av_platform_create_hw_device(AV_HWDEVICE_TYPE_D3D11VA);
	const core::scope_exit release([&device] { av_buffer_unref(&device); });

	assert_equal(true, device != nullptr, "a decode device is made");
	if (!device) return;

	assert_equal(true, same_adapter(video->luid, adapter_of(device)), "on the adapter the renderer draws with");
	assert_equal(true, av_platform_hw_device_usable(device), "and FFmpeg can decode on it");
}

// Decoding on the render device copies each picture once, on one device, into the texture the renderer
// draws, where a device of its own costs two copies a frame through a texture shared between the devices.
// So a render device that carries the video interfaces is the decode device.
static void should_decode_on_the_render_device_when_it_carries_video()
{
	const auto adapters = list_adapters();
	assert_equal(true, !adapters.empty(), "an adapter is listed");

	const auto video = std::ranges::find_if(adapters, [](const listed_adapter& a) { return a.makes_video_devices; });
	if (video == adapters.end()) return;

	const auto adapter = find_adapter_by_luid(video->luid);
	ComPtr<ID3D11Device> render;
	assert_equal(true,
	             adapter &&
	                 SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
	                                             D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
	                                             nullptr, 0, D3D11_SDK_VERSION, &render, nullptr, nullptr)),
	             "a render device with the video interfaces");
	if (!render) return;

	const auto previous = render_adapter();
	const auto previous_device = render_device();
	const core::scope_exit restore([previous, previous_device]
	{
		publish_render_adapter(previous);
		publish_render_device(previous_device);
	});
	publish_render_adapter(video->luid);
	publish_render_device(render);

	auto* device = av_platform_create_hw_device(AV_HWDEVICE_TYPE_D3D11VA);
	const core::scope_exit release([&device] { av_buffer_unref(&device); });

	assert_equal(true, device != nullptr, "a decode device is made");
	if (!device) return;

	const auto* const ctx = reinterpret_cast<const AVHWDeviceContext*>(device->data);
	const auto* const hwctx = static_cast<const AVD3D11VADeviceContext*>(ctx->hwctx);
	assert_equal(true, hwctx->device == render.Get(), "and it is the render device itself");
	assert_equal(true, av_platform_hw_device_usable(device), "which FFmpeg can decode on");
}

// The renderer copies a hardware picture out of the decoder's surface under the lock the decoder takes
// around it, so the lock a picture lends must be that device's own: its functions, with its context.
static void should_lend_the_renderer_the_decode_device_lock()
{
	auto* device = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
	assert_equal(true, device != nullptr, "a D3D11VA device context");
	if (!device) return;
	const core::scope_exit release_device([&device] { av_buffer_unref(&device); });

	auto held = 0;
	auto* const hwctx = static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(device->data)->hwctx);
	hwctx->lock = [](void* context)
	{
		++*static_cast<int*>(context);
	};
	hwctx->unlock = [](void* context)
	{
		--*static_cast<int*>(context);
	};
	hwctx->lock_ctx = &held;

	auto* frames = av_hwframe_ctx_alloc(device);
	assert_equal(true, frames != nullptr, "a frames context on it");
	if (!frames) return;
	const core::scope_exit release_frames([&frames] { av_buffer_unref(&frames); });

	render::video_picture picture;
	av_platform_decode_lock(reinterpret_cast<const AVHWFramesContext*>(frames->data), picture);
	assert_equal(true, picture.lock != nullptr && picture.unlock != nullptr, "the picture carries a lock");

	if (picture.lock && picture.unlock)
	{
		picture.lock(picture.lock_context);
		assert_equal(1, held, "which is the device's own");
		picture.unlock(picture.lock_context);
		assert_equal(0, held, "and is released with the device's own");
	}

	render::video_picture none;
	av_platform_decode_lock(nullptr, none);
	assert_equal(true, none.lock == nullptr && none.unlock == nullptr, "a picture with no device carries none");
}

static void should_materialize_advertised_clipboard_images()
{
	files ff;
	const auto loaded = ff.load(test_files_folder().combine_file("Test.jpg"), false);
	assert_equal(true, loaded.success, "test image loads");

	const auto probe = platform::probe_drag_data_object(clipboard_image_of(loaded));

	assert_equal(true, probe.advertises_bitmap, "captured image advertises CF_BITMAP");
	assert_equal(true, probe.advertises_dib, "captured image advertises CF_DIB");
	assert_equal(true, probe.bitmap_retrieved, "advertised bitmap retrieves");
	assert_equal(true, probe.dib_retrieved, "advertised DIB retrieves");
	assert_equal(loaded.dimensions().cx, probe.bitmap_dimensions.cx, "bitmap width");
	assert_equal(loaded.dimensions().cy, probe.bitmap_dimensions.cy, "bitmap height");
	assert_equal(loaded.dimensions().cx, probe.dib_dimensions.cx, "DIB width");
	assert_equal(loaded.dimensions().cy, probe.dib_dimensions.cy, "DIB height");
	assert_equal(3, static_cast<int>(probe.image_formats.size()), "three image formats advertised");
	assert_equal(static_cast<uint32_t>(CF_BITMAP), probe.image_formats[0], "bitmap is first image offer");
	assert_equal(static_cast<uint32_t>(TYMED_GDI), probe.image_tymed[0], "bitmap uses GDI medium");
	assert_equal(static_cast<uint32_t>(CF_DIB), probe.image_formats[1], "DIB is second image offer");
	assert_equal(static_cast<uint32_t>(TYMED_HGLOBAL), probe.image_tymed[1], "DIB uses global memory");
	assert_equal(static_cast<uint32_t>(RegisterClipboardFormatW(L"PNG")), probe.image_formats[2],
	             "PNG is third image offer");
	assert_equal(true, probe.advertises_png, "captured image advertises PNG");

	// The PNG holds the rows the bitmap does: the picture upright, at its size.
	const auto png = load_png({probe.png.data(), probe.png.size()});
	assert_equal(true, is_valid(png), "advertised PNG decodes");
	assert_equal(loaded.dimensions().cx, is_valid(png) ? png->dimensions().cx : 0, "PNG width");
	assert_equal(loaded.dimensions().cy, is_valid(png) ? png->dimensions().cy : 0, "PNG height");
}

static void should_keep_the_recycle_bins_words_on_windows()
{
	// Windows keeps the text its translations are of; the Trash's is Linux's.
	assert_equal(false, wastebasket_is_trash(platform::environment().family), "Windows' wastebasket is not a Trash");
	assert_equal(true,
	             &wastebasket_text(tt.delete_no_recycle_warning, tt.delete_no_trash_warning) ==
	                 &tt.delete_no_recycle_warning,
	             "so the warning is the one about a network path");
	assert_equal(true, &wastebasket_text(tt.delete_info_fmt, tt.delete_info_trash_fmt) == &tt.delete_info_fmt,
	             "and Delete says it will recycle when Windows can");
}

void register_platform_tests(view_state& /*state*/, test_registry& tests)
{
	tests.add("Should run under the application manifest"s, should_run_under_the_application_manifest);
	tests.add("Should create the decode device on the render adapter"s,
	          should_create_the_decode_device_on_the_render_adapter);
	tests.add("Should decode on the render device when it carries video"s,
	          should_decode_on_the_render_device_when_it_carries_video);
	tests.add("Should lend the renderer the decode device's lock"s, should_lend_the_renderer_the_decode_device_lock);
	// PLAT-004 - advertised clipboard image formats are materializable.
	tests.add("Should materialize advertised clipboard images"s, should_materialize_advertised_clipboard_images);
	tests.add("Should keep the Recycle Bin's words on Windows"s, should_keep_the_recycle_bins_words_on_windows);
}
