// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The screen recorder on Windows. A thread of its own copies the window's client area as
// the desktop shows it - menus, bubbles and the pointer included - by DXGI desktop duplication, or by GDI where
// the system offers no duplication, at a steady rate, and writes it through Diffractor's movie writer, Media
// Foundation's here. A script's pointer, gliding and clicking, is drawn into the frames, as the system's arrow
// is, and the moments it names are written beside the movie, both as app_record.c keeps them for every platform.

#include "app_record.h"

#if defined(_WIN32)

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN

#include "av_movie_writer.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <objbase.h>
#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* Duplication lost this many times in a row gives way to GDI. */
	DF_WIN_DUPLICATION_ATTEMPTS = 30
};

static const DWORD create_waitable_timer_high_resolution = 0x00000002u;
static const DWORD dwm_corner_preference = 33u;
static const DWORD dwm_border_color = 34u;
static const DWORD dwm_corners_default = 0u;
static const DWORD dwm_corners_square = 1u;
static const COLORREF dwm_color_default = 0xFFFFFFFFu;
static const COLORREF dwm_color_none = 0xFFFFFFFEu;
static const double scripted_pointer_scale = 1.5;

typedef struct presented_window
{
	HWND window;
	bool made_topmost;
	bool restyled;
} presented_window;

static void presented_window_init(presented_window* pw, HWND window)
{
	memset(pw, 0, sizeof *pw);
	pw->window = window;
	if (window == NULL || !IsWindow(window))
	{
		return;
	}

	if ((GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0)
	{
		pw->made_topmost = SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) !=
		                   FALSE;
	}

	const DWORD corners = dwm_corners_square;
	const COLORREF border = dwm_color_none;
	pw->restyled = SUCCEEDED(DwmSetWindowAttribute(window, dwm_corner_preference, &corners, sizeof corners));
	if (SUCCEEDED(DwmSetWindowAttribute(window, dwm_border_color, &border, sizeof border)))
	{
		pw->restyled = true;
	}
}

static void presented_window_restore(presented_window* pw)
{
	if (pw->window == NULL || !IsWindow(pw->window))
	{
		return;
	}

	if (pw->made_topmost)
	{
		SetWindowPos(pw->window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
		pw->made_topmost = false;
	}

	if (pw->restyled)
	{
		const DWORD corners = dwm_corners_default;
		const COLORREF border = dwm_color_default;
		DwmSetWindowAttribute(pw->window, dwm_corner_preference, &corners, sizeof corners);
		DwmSetWindowAttribute(pw->window, dwm_border_color, &border, sizeof border);
		pw->restyled = false;
	}
}

static RECT client_on_screen(HWND hwnd)
{
	RECT rc;
	memset(&rc, 0, sizeof rc);
	POINT origin = {0, 0};
	if (!GetClientRect(hwnd, &rc) || !ClientToScreen(hwnd, &origin))
	{
		RECT empty;
		memset(&empty, 0, sizeof empty);
		return empty;
	}
	OffsetRect(&rc, origin.x, origin.y);
	return rc;
}

static void fill_black(df_image* frame)
{
	const int32_t w = frame->pixels.width;
	const int32_t h = frame->pixels.height;
	for (int32_t y = 0; y < h; ++y)
	{
		uint32_t* const line = (uint32_t*)(void*)(frame->pixels.pixels + (size_t)y * (size_t)frame->pixels.stride);
		for (int32_t x = 0; x < w; ++x)
		{
			line[x] = UINT32_C(0xFF000000);
		}
	}
}

static bool is_screen_locked_win(void)
{
	HDESK desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
	if (desk == NULL)
	{
		return true;
	}
	wchar_t name[64];
	DWORD needed = 0;
	const BOOL ok = GetUserObjectInformationW(desk, UOI_NAME, name, sizeof name, &needed);
	CloseDesktop(desk);
	if (!ok)
	{
		return true;
	}
	return _wcsicmp(name, L"Default") != 0;
}

/* ---- DXGI Desktop Duplication -------------------------------------------------------------------------------- */

typedef enum dupl_result
{
	DUPL_CAPTURED = 0,
	DUPL_UNCHANGED,
	DUPL_FAILED
} dupl_result;

typedef struct desktop_duplication
{
	ID3D11Device* device;
	ID3D11DeviceContext* context;
	IDXGIOutputDuplication* duplication;
	ID3D11Texture2D* staging;
	ld_size staging_extent;
	HMONITOR monitor;
	RECT desktop;
} desktop_duplication;

static void dupl_close(desktop_duplication* d)
{
	if (d->duplication != NULL)
	{
		IDXGIOutputDuplication_Release(d->duplication);
		d->duplication = NULL;
	}
	if (d->staging != NULL)
	{
		ID3D11Texture2D_Release(d->staging);
		d->staging = NULL;
	}
	if (d->context != NULL)
	{
		ID3D11DeviceContext_Release(d->context);
		d->context = NULL;
	}
	if (d->device != NULL)
	{
		ID3D11Device_Release(d->device);
		d->device = NULL;
	}
	d->staging_extent.width = 0;
	d->staging_extent.height = 0;
	d->monitor = NULL;
}

static bool dupl_open_output(desktop_duplication* d, IDXGIAdapter1* adapter, IDXGIOutput* output,
                             const DXGI_OUTPUT_DESC* desc)
{
	if (FAILED(D3D11CreateDevice((IDXGIAdapter*)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
	                             &d->device, NULL, &d->context)))
	{
		dupl_close(d);
		return false;
	}

	IDXGIOutput1* output1 = NULL;
	HRESULT hr = IDXGIOutput_QueryInterface(output, &IID_IDXGIOutput1, (void**)&output1);
	if (SUCCEEDED(hr) && output1 != NULL)
	{
		hr = IDXGIOutput1_DuplicateOutput(output1, (IUnknown*)d->device, &d->duplication);
		IDXGIOutput1_Release(output1);
	}

	if (FAILED(hr) || d->duplication == NULL)
	{
		char msg[128];
		snprintf(msg, sizeof msg, "desktop duplication refused (%x)", (uint32_t)hr);
		df_log(df_cs("desktop_duplication"), df_cs(msg));
		dupl_close(d);
		return false;
	}

	DXGI_OUTDUPL_DESC duplicated;
	memset(&duplicated, 0, sizeof duplicated);
	IDXGIOutputDuplication_GetDesc(d->duplication, &duplicated);

	if (duplicated.Rotation != DXGI_MODE_ROTATION_IDENTITY && duplicated.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)
	{
		dupl_close(d);
		return false;
	}

	d->monitor = desc->Monitor;
	d->desktop = desc->DesktopCoordinates;
	return true;
}

static bool dupl_open(desktop_duplication* d, HMONITOR monitor)
{
	dupl_close(d);

	IDXGIFactory1* factory = NULL;
	if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void**)&factory)) || factory == NULL)
	{
		return false;
	}

	bool opened = false;
	IDXGIAdapter1* adapter = NULL;
	for (UINT a = 0; !opened && IDXGIFactory1_EnumAdapters1(factory, a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a)
	{
		IDXGIOutput* output = NULL;
		for (UINT o = 0; !opened && IDXGIAdapter1_EnumOutputs(adapter, o, &output) != DXGI_ERROR_NOT_FOUND; ++o)
		{
			DXGI_OUTPUT_DESC desc;
			memset(&desc, 0, sizeof desc);
			if (SUCCEEDED(IDXGIOutput_GetDesc(output, &desc)) && desc.Monitor == monitor)
			{
				opened = dupl_open_output(d, adapter, output, &desc);
			}
			IDXGIOutput_Release(output);
		}
		IDXGIAdapter1_Release(adapter);
	}

	IDXGIFactory1_Release(factory);
	return opened;
}

static bool dupl_copy(desktop_duplication* d, const RECT* area, IDXGIResource* resource, df_image* frame)
{
	ID3D11Texture2D* desktop = NULL;
	if (FAILED(IDXGIResource_QueryInterface(resource, &IID_ID3D11Texture2D, (void**)&desktop)) || desktop == NULL)
	{
		return false;
	}

	D3D11_TEXTURE2D_DESC desktop_desc;
	memset(&desktop_desc, 0, sizeof desktop_desc);
	ID3D11Texture2D_GetDesc(desktop, &desktop_desc);

	if (desktop_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desktop_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
	{
		ID3D11Texture2D_Release(desktop);
		return false;
	}

	RECT shown;
	memset(&shown, 0, sizeof shown);
	const ld_size size = {frame->pixels.width, frame->pixels.height};
	const bool covered = IntersectRect(&shown, area, &d->desktop) != FALSE;
	const bool whole = covered && EqualRect(&shown, area) != FALSE;
	if (!whole)
	{
		fill_black(frame);
	}
	if (!covered)
	{
		ID3D11Texture2D_Release(desktop);
		return true;
	}

	if (d->staging == NULL || d->staging_extent.width != size.width || d->staging_extent.height != size.height)
	{
		D3D11_TEXTURE2D_DESC staging_desc;
		memset(&staging_desc, 0, sizeof staging_desc);
		staging_desc.Width = (UINT)size.width;
		staging_desc.Height = (UINT)size.height;
		staging_desc.MipLevels = 1;
		staging_desc.ArraySize = 1;
		staging_desc.Format = desktop_desc.Format;
		staging_desc.SampleDesc.Count = 1;
		staging_desc.Usage = D3D11_USAGE_STAGING;
		staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

		if (d->staging != NULL)
		{
			ID3D11Texture2D_Release(d->staging);
			d->staging = NULL;
		}
		if (FAILED(ID3D11Device_CreateTexture2D(d->device, &staging_desc, NULL, &d->staging)) || d->staging == NULL)
		{
			ID3D11Texture2D_Release(desktop);
			return false;
		}
		d->staging_extent = size;
	}

	const int32_t x = (int32_t)(shown.left - area->left);
	const int32_t y = (int32_t)(shown.top - area->top);
	const int32_t cx = (int32_t)(shown.right - shown.left);
	const int32_t cy = (int32_t)(shown.bottom - shown.top);

	D3D11_BOX box;
	memset(&box, 0, sizeof box);
	box.left = (UINT)(shown.left - d->desktop.left);
	box.top = (UINT)(shown.top - d->desktop.top);
	box.right = box.left + (UINT)cx;
	box.bottom = box.top + (UINT)cy;
	box.back = 1;

	ID3D11DeviceContext_CopySubresourceRegion(d->context, (ID3D11Resource*)d->staging, 0, (UINT)x, (UINT)y, 0,
	                                          (ID3D11Resource*)desktop, 0, &box);
	ID3D11Texture2D_Release(desktop);

	D3D11_MAPPED_SUBRESOURCE mapped;
	memset(&mapped, 0, sizeof mapped);
	if (FAILED(ID3D11DeviceContext_Map(d->context, (ID3D11Resource*)d->staging, 0, D3D11_MAP_READ, 0, &mapped)))
	{
		return false;
	}

	const uint8_t* const pixels = (const uint8_t*)mapped.pData;
	for (int32_t row = y; row < y + cy; ++row)
	{
		memcpy(frame->pixels.pixels + (size_t)row * (size_t)frame->pixels.stride + (size_t)x * 4u,
		       pixels + (size_t)row * mapped.RowPitch + (size_t)x * 4u, (size_t)cx * 4u);
	}

	ID3D11DeviceContext_Unmap(d->context, (ID3D11Resource*)d->staging, 0);
	return true;
}

static dupl_result dupl_capture(desktop_duplication* d, const RECT* area, df_image* frame)
{
	DXGI_OUTDUPL_FRAME_INFO info;
	memset(&info, 0, sizeof info);
	IDXGIResource* resource = NULL;
	const HRESULT hr = IDXGIOutputDuplication_AcquireNextFrame(d->duplication, 0, &info, &resource);
	if (hr == DXGI_ERROR_WAIT_TIMEOUT)
	{
		return DUPL_UNCHANGED;
	}
	if (FAILED(hr) || resource == NULL)
	{
		return DUPL_FAILED;
	}

	const bool copied = dupl_copy(d, area, resource, frame);
	IDXGIResource_Release(resource);
	IDXGIOutputDuplication_ReleaseFrame(d->duplication);
	return copied ? DUPL_CAPTURED : DUPL_FAILED;
}

/* ---- GDI Bitmap & Capture ------------------------------------------------------------------------------------ */

typedef struct gdi_bitmap
{
	HDC dc;
	HBITMAP bitmap;
	HGDIOBJ previous;
	uint8_t* bits;
	ld_size size;
} gdi_bitmap;

static void gdi_bitmap_release(gdi_bitmap* b)
{
	if (b->dc != NULL && b->previous != NULL)
	{
		SelectObject(b->dc, b->previous);
	}
	if (b->bitmap != NULL)
	{
		DeleteObject(b->bitmap);
	}
	if (b->dc != NULL)
	{
		DeleteDC(b->dc);
	}
	memset(b, 0, sizeof *b);
}

static bool gdi_bitmap_ensure(gdi_bitmap* b, ld_size size)
{
	if (b->bitmap != NULL && b->size.width == size.width && b->size.height == size.height)
	{
		return true;
	}
	gdi_bitmap_release(b);

	b->dc = CreateCompatibleDC(NULL);
	if (b->dc == NULL)
	{
		return false;
	}

	BITMAPINFO info;
	memset(&info, 0, sizeof info);
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = size.width;
	info.bmiHeader.biHeight = -size.height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;

	void* bits = NULL;
	b->bitmap = CreateDIBSection(b->dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
	if (b->bitmap == NULL || bits == NULL)
	{
		gdi_bitmap_release(b);
		return false;
	}

	b->previous = SelectObject(b->dc, b->bitmap);
	b->bits = (uint8_t*)bits;
	b->size = size;
	return true;
}

static bool capture_with_gdi(gdi_bitmap* bitmap, const RECT* area, df_image* frame)
{
	const ld_size size = {frame->pixels.width, frame->pixels.height};
	if (!gdi_bitmap_ensure(bitmap, size))
	{
		return false;
	}

	HDC screen = GetDC(NULL);
	if (screen == NULL)
	{
		return false;
	}
	const BOOL copied = BitBlt(bitmap->dc, 0, 0, size.width, size.height, screen, area->left, area->top,
	                           SRCCOPY | CAPTUREBLT);
	ReleaseDC(NULL, screen);
	if (!copied)
	{
		return false;
	}

	GdiFlush();
	const size_t row_bytes = (size_t)size.width * 4u;
	for (int32_t y = 0; y < size.height; ++y)
	{
		memcpy(frame->pixels.pixels + (size_t)y * (size_t)frame->pixels.stride, bitmap->bits + (size_t)y * row_bytes,
		       row_bytes);
	}
	return true;
}

/* ---- Frame overlay ------------------------------------------------------------------------------------------- */

typedef struct frame_overlay
{
	df_array saved; /* uint8_t */
	ld_rect kept;
} frame_overlay;

static void frame_overlay_init(frame_overlay* o)
{
	memset(o, 0, sizeof *o);
	df_array_init(&o->saved, 1);
}

static void frame_overlay_free(frame_overlay* o)
{
	df_array_free(&o->saved);
}

static void frame_overlay_restore(frame_overlay* o, df_image* frame)
{
	if (o->kept.left >= o->kept.right || o->kept.top >= o->kept.bottom)
	{
		return;
	}

	const size_t row_bytes = (size_t)(o->kept.right - o->kept.left) * 4u;
	for (int32_t y = o->kept.top; y < o->kept.bottom; ++y)
	{
		memcpy(frame->pixels.pixels + (size_t)y * (size_t)frame->pixels.stride + (size_t)o->kept.left * 4u,
		       o->saved.p + (size_t)(y - o->kept.top) * row_bytes, row_bytes);
	}
	memset(&o->kept, 0, sizeof o->kept);
}

static void frame_overlay_keep(frame_overlay* o, df_image* frame, ld_rect area)
{
	frame_overlay_restore(o, frame);

	const ld_rect kept = {df_max_i32(0, area.left), df_max_i32(0, area.top),
	                      df_min_i32(frame->pixels.width, area.right), df_min_i32(frame->pixels.height, area.bottom)};
	if (kept.left >= kept.right || kept.top >= kept.bottom)
	{
		return;
	}

	const size_t row_bytes = (size_t)(kept.right - kept.left) * 4u;
	const size_t needed = row_bytes * (size_t)(kept.bottom - kept.top);
	if (df_array_reserve(&o->saved, needed) != DD_OK)
	{
		return;
	}
	o->saved.count = needed;

	for (int32_t y = kept.top; y < kept.bottom; ++y)
	{
		memcpy(o->saved.p + (size_t)(y - kept.top) * row_bytes,
		       frame->pixels.pixels + (size_t)y * (size_t)frame->pixels.stride + (size_t)kept.left * 4u, row_bytes);
	}
	o->kept = kept;
}

/* ---- Cursor image & scripted cursor -------------------------------------------------------------------------- */

typedef struct cursor_image
{
	HCURSOR cursor;
	ld_size extent;
	ld_point hot_spot;
	ld_point at;
} cursor_image;

static ld_rect cursor_image_bounds(const cursor_image* c)
{
	ld_rect rc;
	rc.left = c->at.x - c->hot_spot.x;
	rc.top = c->at.y - c->hot_spot.y;
	rc.right = rc.left + c->extent.width;
	rc.bottom = rc.top + c->extent.height;
	return rc;
}

static bool measure_cursor(HCURSOR cursor, cursor_image* out)
{
	ICONINFO icon;
	memset(&icon, 0, sizeof icon);
	if (cursor == NULL || !GetIconInfo(cursor, &icon))
	{
		return false;
	}

	BITMAP mask;
	memset(&mask, 0, sizeof mask);
	const bool measured = icon.hbmMask != NULL && GetObjectW(icon.hbmMask, sizeof mask, &mask) != 0;
	if (icon.hbmMask != NULL)
	{
		DeleteObject(icon.hbmMask);
	}
	if (icon.hbmColor != NULL)
	{
		DeleteObject(icon.hbmColor);
	}

	const ld_size extent = {(int32_t)mask.bmWidth,
	                        (int32_t)(icon.hbmColor != NULL ? mask.bmHeight : mask.bmHeight / 2)};
	if (!measured || extent.width <= 0 || extent.height <= 0)
	{
		return false;
	}

	out->cursor = cursor;
	out->extent = extent;
	out->hot_spot.x = (int32_t)icon.xHotspot;
	out->hot_spot.y = (int32_t)icon.yHotspot;
	out->at.x = 0;
	out->at.y = 0;
	return true;
}

static bool system_cursor(const RECT* area, cursor_image* out)
{
	CURSORINFO info;
	memset(&info, 0, sizeof info);
	info.cbSize = sizeof info;
	if (!GetCursorInfo(&info) || (info.flags & CURSOR_SHOWING) == 0)
	{
		return false;
	}
	if (!measure_cursor(info.hCursor, out))
	{
		return false;
	}
	out->at.x = (int32_t)(info.ptScreenPos.x - area->left);
	out->at.y = (int32_t)(info.ptScreenPos.y - area->top);
	return true;
}

static void draw_cursor(gdi_bitmap* bitmap, const cursor_image* image, df_image* frame)
{
	const ld_rect bounds = cursor_image_bounds(image);
	const ld_rect drawn = {df_max_i32(0, bounds.left), df_max_i32(0, bounds.top),
	                       df_min_i32(frame->pixels.width, bounds.right),
	                       df_min_i32(frame->pixels.height, bounds.bottom)};
	if (drawn.left >= drawn.right || drawn.top >= drawn.bottom || !gdi_bitmap_ensure(bitmap, image->extent))
	{
		return;
	}

	const size_t row_bytes = (size_t)(drawn.right - drawn.left) * 4u;
	for (int32_t y = drawn.top; y < drawn.bottom; ++y)
	{
		uint8_t* dst = bitmap->bits +
		               ((size_t)(y - bounds.top) * (size_t)image->extent.width + (size_t)(drawn.left - bounds.left)) *
		                   4u;
		memcpy(dst, frame->pixels.pixels + (size_t)y * (size_t)frame->pixels.stride + (size_t)drawn.left * 4u,
		       row_bytes);
	}

	GdiFlush();
	DrawIconEx(bitmap->dc, 0, 0, image->cursor, image->extent.width, image->extent.height, 0, NULL, DI_NORMAL);
	GdiFlush();

	for (int32_t y = drawn.top; y < drawn.bottom; ++y)
	{
		const uint8_t* src = bitmap->bits + ((size_t)(y - bounds.top) * (size_t)image->extent.width +
		                                     (size_t)(drawn.left - bounds.left)) *
		                                        4u;
		uint8_t* pixels = frame->pixels.pixels + (size_t)y * (size_t)frame->pixels.stride + (size_t)drawn.left * 4u;
		memcpy(pixels, src, row_bytes);
		for (size_t x = 0; x < row_bytes; x += 4u)
		{
			pixels[x + 3] = 0xff;
		}
	}
}

static UINT window_dpi(HWND window)
{
	typedef UINT(WINAPI * get_dpi_for_window_fn)(HWND);
	HMODULE user32 = GetModuleHandleW(L"user32.dll");
	if (user32 != NULL && window != NULL)
	{
		const get_dpi_for_window_fn proc = (get_dpi_for_window_fn)(void*)GetProcAddress(user32, "GetDpiForWindow");
		if (proc != NULL)
		{
			const UINT dpi = proc(window);
			return dpi > USER_DEFAULT_SCREEN_DPI ? dpi : USER_DEFAULT_SCREEN_DPI;
		}
	}

	HDC dc = GetDC(window);
	const UINT dpi = dc != NULL ? (UINT)GetDeviceCaps(dc, LOGPIXELSX) : USER_DEFAULT_SCREEN_DPI;
	if (dc != NULL)
	{
		ReleaseDC(window, dc);
	}
	return dpi > USER_DEFAULT_SCREEN_DPI ? dpi : USER_DEFAULT_SCREEN_DPI;
}

static bool arrow_cursor_file(wchar_t* out, DWORD cap)
{
	wchar_t value[MAX_PATH];
	memset(value, 0, sizeof value);
	DWORD bytes = sizeof value;
	const wchar_t* src = L"%SystemRoot%\\Cursors\\aero_arrow.cur";

	if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Cursors", L"Arrow",
	                 RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, value, &bytes) == ERROR_SUCCESS &&
	    value[0] != L'\0')
	{
		src = value;
	}

	const DWORD len = ExpandEnvironmentStringsW(src, out, cap);
	return len > 0 && len <= cap;
}

typedef struct scripted_cursor
{
	HCURSOR cursor;
	bool owned;
	bool has_image;
	cursor_image image;
} scripted_cursor;

static void scripted_cursor_init(scripted_cursor* sc, HWND window)
{
	memset(sc, 0, sizeof *sc);
	const int32_t size = (int32_t)llround(32.0 * (double)window_dpi(window) / (double)USER_DEFAULT_SCREEN_DPI *
	                                      scripted_pointer_scale);

	wchar_t file[MAX_PATH];
	if (arrow_cursor_file(file, MAX_PATH))
	{
		sc->cursor = (HCURSOR)LoadImageW(NULL, file, IMAGE_CURSOR, size, size, LR_LOADFROMFILE);
	}

	if (sc->cursor != NULL)
	{
		sc->owned = true;
		sc->has_image = measure_cursor(sc->cursor, &sc->image);
		return;
	}

	sc->cursor = LoadCursorW(NULL, IDC_ARROW);
	sc->has_image = measure_cursor(sc->cursor, &sc->image);
	if (sc->has_image)
	{
		const ld_size native = sc->image.extent;
		sc->image.extent.width = size;
		sc->image.extent.height = size;
		sc->image.hot_spot.x = sc->image.hot_spot.x * size / (native.width > 1 ? native.width : 1);
		sc->image.hot_spot.y = sc->image.hot_spot.y * size / (native.height > 1 ? native.height : 1);
	}
}

static void scripted_cursor_free(scripted_cursor* sc)
{
	if (sc->owned && sc->cursor != NULL)
	{
		DestroyCursor(sc->cursor);
	}
	memset(sc, 0, sizeof *sc);
}

/* ---- High-resolution frame timer ----------------------------------------------------------------------------- */

typedef struct frame_timer
{
	HANDLE timer;
} frame_timer;

static void frame_timer_init(frame_timer* ft)
{
	ft->timer = CreateWaitableTimerExW(NULL, NULL, create_waitable_timer_high_resolution, TIMER_ALL_ACCESS);
	if (ft->timer == NULL)
	{
		ft->timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
	}
}

static void frame_timer_free(frame_timer* ft)
{
	if (ft->timer != NULL)
	{
		CloseHandle(ft->timer);
		ft->timer = NULL;
	}
}

static void frame_timer_wait(const frame_timer* ft, double seconds)
{
	if (seconds <= 0.0)
	{
		return;
	}
	if (ft->timer != NULL)
	{
		LARGE_INTEGER due;
		due.QuadPart = -(LONGLONG)(seconds * 10000000.0);
		if (SetWaitableTimer(ft->timer, &due, 0, NULL, NULL, FALSE) &&
		    WaitForSingleObject(ft->timer, INFINITE) == WAIT_OBJECT_0)
		{
			return;
		}
	}
	Sleep((DWORD)(seconds * 1000.0));
}

/* ---- Windows screen recording implementation ----------------------------------------------------------------- */

typedef struct df_win_screen_recording
{
	df_screen_recording base;
	const dd_allocator* alloc;
	df_screen_recording_request request;
	char path_buf[DF_PATH_CAP];
	HWND window;
	presented_window presented;
	uint32_t stopping; /* atomic */
	uint32_t finished; /* atomic */
	sys_mutex time_mutex;
	bool has_started;
	uint64_t started_ns;
	sys_mutex summary_mutex;
	char summary[DF_LINE_CAP];
	df_recording_script script;
	sys_thread thread;
} df_win_screen_recording;

static double win_screen_elapsed(const df_screen_recording* rec)
{
	df_win_screen_recording* r = (df_win_screen_recording*)(uintptr_t)rec;
	sys_mutex_lock_shared(&r->time_mutex);
	const bool started = r->has_started;
	const uint64_t s_ns = r->started_ns;
	sys_mutex_unlock_shared(&r->time_mutex);
	if (!started)
	{
		return -1.0;
	}
	return (double)(sys_monotonic_ns() - s_ns) / 1e9;
}

static bool win_screen_is_finished(const df_screen_recording* rec)
{
	const df_win_screen_recording* r = (const df_win_screen_recording*)rec;
	return sys_atomic_load_u32(&r->finished) != 0;
}

static void win_screen_stop(df_screen_recording* rec)
{
	df_win_screen_recording* r = (df_win_screen_recording*)rec;
	sys_atomic_store_u32(&r->stopping, 1u);
	sys_thread_join(&r->thread);
	presented_window_restore(&r->presented);
}

static void win_screen_destroy(df_screen_recording* rec)
{
	df_win_screen_recording* r = (df_win_screen_recording*)rec;
	win_screen_stop(rec);
	df_recording_script_free(&r->script);
	dd_free(r->alloc, r, sizeof *r);
}

static dd_string win_screen_summary(const df_screen_recording* rec, dd_slice_u8 out)
{
	df_win_screen_recording* r = (df_win_screen_recording*)(uintptr_t)rec;
	sys_mutex_lock_shared(&r->summary_mutex);
	const dd_string res = df_text_copy(out, df_cs(r->summary));
	sys_mutex_unlock_shared(&r->summary_mutex);
	return res;
}

static void win_screen_pointer(df_screen_recording* rec, bool shown, ld_point screen, double glide_seconds)
{
	df_win_screen_recording* r = (df_win_screen_recording*)rec;
	const double t = win_screen_elapsed(rec);
	df_recording_script_pointer(&r->script, shown, screen, glide_seconds, t > 0.0 ? t : 0.0);
}

static void win_screen_click(df_screen_recording* rec)
{
	df_win_screen_recording* r = (df_win_screen_recording*)rec;
	const double t = win_screen_elapsed(rec);
	df_recording_script_click(&r->script, t > 0.0 ? t : 0.0);
}

static void win_screen_mark(df_screen_recording* rec, dd_string name)
{
	df_win_screen_recording* r = (df_win_screen_recording*)rec;
	const double t = win_screen_elapsed(rec);
	df_recording_script_mark(&r->script, name, t > 0.0 ? t : 0.0);
}

static const df_screen_recording_ops win_screen_recording_ops = {
	.is_finished = win_screen_is_finished,
	.stop = win_screen_stop,
	.destroy = win_screen_destroy,
	.summary = win_screen_summary,
	.elapsed = win_screen_elapsed,
	.pointer = win_screen_pointer,
	.click = win_screen_click,
	.mark = win_screen_mark,
};

static ld_rect rect_union(ld_rect a, ld_rect b)
{
	ld_rect u;
	u.left = df_min_i32(a.left, b.left);
	u.top = df_min_i32(a.top, b.top);
	u.right = df_max_i32(a.right, b.right);
	u.bottom = df_max_i32(a.bottom, b.bottom);
	return u;
}

static void draw_pointers(df_win_screen_recording* r, const RECT* area, double t, const cursor_image* arrow,
                          gdi_bitmap* bitmap, frame_overlay* overlay, df_image* frame)
{
	const df_recording_script_view script = df_recording_script_current(&r->script);

	cursor_image sys_cur;
	const bool has_sys = r->request.draw_pointer && system_cursor(area, &sys_cur);

	cursor_image drawn;
	const bool has_drawn = script.pointer.shown && arrow != NULL;
	if (has_drawn)
	{
		drawn = *arrow;
		const ld_point pt = df_scripted_pointer_at(&script.pointer, t);
		drawn.at.x = pt.x - (int32_t)area->left;
		drawn.at.y = pt.y - (int32_t)area->top;
	}

	df_click_ring ring;
	const bool has_ring = df_recording_script_ring(&script, t, arrow != NULL ? arrow->extent.width : 48, &ring);
	if (has_ring)
	{
		ring.center.x -= (int32_t)area->left;
		ring.center.y -= (int32_t)area->top;
	}

	ld_rect covered = {0, 0, 0, 0};
	bool has_covered = false;
	if (has_sys)
	{
		covered = cursor_image_bounds(&sys_cur);
		has_covered = true;
	}
	if (has_drawn)
	{
		const ld_rect b = cursor_image_bounds(&drawn);
		covered = has_covered ? rect_union(covered, b) : b;
		has_covered = true;
	}
	if (has_ring)
	{
		const ld_rect b = df_click_ring_bounds(&ring);
		covered = has_covered ? rect_union(covered, b) : b;
		has_covered = true;
	}
	if (!has_covered || covered.left >= covered.right || covered.top >= covered.bottom)
	{
		return;
	}

	frame_overlay_keep(overlay, frame, covered);
	if (has_sys)
	{
		draw_cursor(bitmap, &sys_cur, frame);
	}
	if (has_ring)
	{
		df_draw_click_ring(frame, &ring);
	}
	if (has_drawn)
	{
		draw_cursor(bitmap, &drawn, frame);
	}
}

static void record_win_body(df_win_screen_recording* r, dd_slice_u8 out_summary)
{
	if (r->window == NULL || !IsWindow(r->window))
	{
		(void)df_text_copy(out_summary, df_cs("Recording failed: there is no window to record"));
		return;
	}

	const int32_t fps = r->request.frame_rate > 0 ? r->request.frame_rate : DF_SCREEN_RECORDING_FRAME_RATE;
	const RECT client = client_on_screen(r->window);
	const ld_size extent = {(int32_t)((uint32_t)(client.right - client.left) & ~1u),
	                        (int32_t)((uint32_t)(client.bottom - client.top) & ~1u)};
	if (extent.width < 16 || extent.height < 16)
	{
		(void)df_text_copy(out_summary, df_cs("Recording failed: the window has no client area to record"));
		return;
	}

	df_movie_writer_request mreq;
	memset(&mreq, 0, sizeof mreq);
	mreq.path = r->request.path;
	mreq.extent = extent;
	mreq.frame_rate = fps;
	mreq.video_bitrate = df_screen_recording_bitrate(extent, fps);

	df_movie_writer* writer = df_create_movie_writer(&mreq);
	if (writer == NULL)
	{
		char msg[DF_LINE_CAP];
		snprintf(msg, sizeof msg, "Recording failed: no movie can be written to %s", r->path_buf);
		(void)df_text_copy(out_summary, df_cs(msg));
		return;
	}

	df_image* frame = df_image_create(DD_PIXEL_BGRX8, extent.width, extent.height);
	if (frame == NULL)
	{
		df_movie_writer_abandon(writer);
		df_movie_writer_destroy(writer);
		(void)df_text_copy(out_summary, df_cs("Recording failed: no memory for a frame"));
		return;
	}

	fill_black(frame);

	desktop_duplication duplication;
	memset(&duplication, 0, sizeof duplication);
	gdi_bitmap gdi;
	memset(&gdi, 0, sizeof gdi);
	gdi_bitmap pointer_bitmap;
	memset(&pointer_bitmap, 0, sizeof pointer_bitmap);
	frame_overlay overlay;
	frame_overlay_init(&overlay);
	scripted_cursor arrow;
	scripted_cursor_init(&arrow, r->window);
	frame_timer timer;
	frame_timer_init(&timer);

	bool use_gdi = false;
	int32_t duplication_failures = 0;

	const int64_t max_frames = r->request.seconds > 0.0 ? ((int64_t)llround(r->request.seconds * (double)fps) > 1
	                                                           ? (int64_t)llround(r->request.seconds * (double)fps)
	                                                           : 1)
	                                                    : INT64_MAX;

	const uint64_t started_ns = sys_monotonic_ns();
	sys_mutex_lock_exclusive(&r->time_mutex);
	r->started_ns = started_ns;
	r->has_started = true;
	sys_mutex_unlock_exclusive(&r->time_mutex);

	int64_t written = 0;
	int64_t captures = 0;
	int64_t late = 0;
	int64_t hidden = 0;
	bool desktop_shown = true;
	double capture_seconds = 0.0;
	char failure[DF_LINE_CAP];
	failure[0] = '\0';

	while (sys_atomic_load_u32(&r->stopping) == 0 && written < max_frames && IsWindow(r->window))
	{
		const RECT origin = client_on_screen(r->window);
		const RECT area = {origin.left, origin.top, origin.left + extent.width, origin.top + extent.height};
		const double capture_started = win_screen_elapsed(&r->base);

		if (captures % (fps / 2 + 1) == 0)
		{
			desktop_shown = !is_screen_locked_win();
		}

		if (!use_gdi)
		{
			const HMONITOR monitor = MonitorFromWindow(r->window, MONITOR_DEFAULTTONEAREST);
			const bool opened = (duplication.duplication == NULL || duplication.monitor != monitor) &&
			                    dupl_open(&duplication, monitor);
			const dupl_result res = duplication.duplication != NULL ? dupl_capture(&duplication, &area, frame)
			                                                        : DUPL_FAILED;

			if (res == DUPL_FAILED)
			{
				dupl_close(&duplication);
				if (++duplication_failures >= DF_WIN_DUPLICATION_ATTEMPTS)
				{
					df_log(df_cs("win_screen_recording"),
					       df_cs("desktop duplication is unavailable: recording with GDI"));
					use_gdi = true;
				}
			}
			else
			{
				duplication_failures = 0;
				if (opened && res == DUPL_UNCHANGED)
				{
					(void)capture_with_gdi(&gdi, &area, frame);
				}
			}
		}

		if (use_gdi)
		{
			(void)capture_with_gdi(&gdi, &area, frame);
		}

		capture_seconds += win_screen_elapsed(&r->base) - capture_started;
		++captures;

		draw_pointers(r, &area, capture_started, arrow.has_image ? &arrow.image : NULL, &pointer_bitmap, &overlay,
		              frame);

		const int64_t elapsed_frames = (int64_t)(win_screen_elapsed(&r->base) * (double)fps);
		const int64_t due = elapsed_frames < max_frames - 1 ? elapsed_frames : max_frames - 1;
		if (due > written)
		{
			late += due - written;
		}
		const int64_t first = written;

		for (; written <= due; ++written)
		{
			if (!df_movie_writer_write_frame(writer, frame, (double)written / (double)fps))
			{
				(void)df_movie_writer_last_error(writer, dd_slice_of((uint8_t*)failure, sizeof failure));
				break;
			}
		}

		if (!desktop_shown)
		{
			hidden += written - first;
		}

		frame_overlay_restore(&overlay, frame);
		if (failure[0] != '\0')
		{
			break;
		}

		frame_timer_wait(&timer, (double)written / (double)fps - win_screen_elapsed(&r->base));
	}

	dupl_close(&duplication);
	gdi_bitmap_release(&gdi);
	gdi_bitmap_release(&pointer_bitmap);
	frame_overlay_free(&overlay);
	scripted_cursor_free(&arrow);
	frame_timer_free(&timer);
	df_image_release(frame);

	if (failure[0] != '\0')
	{
		char msg[DF_LINE_CAP];
		snprintf(msg, sizeof msg, "Recording failed: %s", failure);
		df_movie_writer_abandon(writer);
		df_movie_writer_destroy(writer);
		(void)df_text_copy(out_summary, df_cs(msg));
		return;
	}

	if (written == 0)
	{
		df_movie_writer_abandon(writer);
		df_movie_writer_destroy(writer);
		(void)df_text_copy(out_summary, df_cs("Recording failed: no frame was written"));
		return;
	}

	if (!df_movie_writer_close(writer))
	{
		char err[DF_LINE_CAP];
		char msg[DF_LINE_CAP];
		(void)df_movie_writer_last_error(writer, dd_slice_of((uint8_t*)err, sizeof err));
		df_movie_writer_destroy(writer);
		snprintf(msg, sizeof msg, "Recording failed to finish %s: %s", r->path_buf, err);
		(void)df_text_copy(out_summary, df_cs(msg));
		return;
	}

	df_movie_writer_destroy(writer);

	const double length = (double)written / (double)fps;
	(void)df_recording_script_write_markers(&r->script, r->request.path, length);

	char hidden_note[256];
	hidden_note[0] = '\0';
	if (hidden > 0)
	{
		snprintf(
			hidden_note, sizeof hidden_note,
			"; %.1f s of it while the screen was locked or held by a secure prompt, so it shows that and not the window",
			(double)hidden / (double)fps);
	}

	char msg[DF_LINE_CAP];
	snprintf(msg, sizeof msg,
	         "Recorded %s: %dx%d at %d fps, %.2f s in %" PRId64 " frames (%" PRId64 " late) by %s, %.1f ms a capture%s",
	         r->path_buf, extent.width, extent.height, fps, length, written, late,
	         use_gdi ? "GDI" : "desktop duplication", captures > 0 ? capture_seconds * 1000.0 / (double)captures : 0.0,
	         hidden_note);
	(void)df_text_copy(out_summary, df_cs(msg));
}

static void win_screen_thread(void* ctx)
{
	df_win_screen_recording* r = (df_win_screen_recording*)ctx;
	const HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	char summary[DF_LINE_CAP];
	memset(summary, 0, sizeof summary);
	record_win_body(r, dd_slice_of((uint8_t*)summary, sizeof summary));
	if (SUCCEEDED(com))
	{
		CoUninitialize();
	}

	df_log(df_cs("win_screen_recording"), df_cs(summary));

	sys_mutex_lock_exclusive(&r->summary_mutex);
	df_text_copy(dd_slice_of((uint8_t*)r->summary, sizeof r->summary), df_cs(summary));
	sys_mutex_unlock_exclusive(&r->summary_mutex);
	sys_atomic_store_u32(&r->finished, 1u);
}

df_screen_recording* df_start_screen_recording(const df_screen_recording_request* request)
{
	if (request == NULL)
	{
		return NULL;
	}

	const dd_allocator* alloc = df_alloc();
	df_win_screen_recording* r = (df_win_screen_recording*)dd_alloc(alloc, sizeof *r);
	if (r == NULL)
	{
		return NULL;
	}

	memset(r, 0, sizeof *r);
	r->base.ops = &win_screen_recording_ops;
	r->alloc = alloc;
	r->request = *request;
	r->request.path = df_path_copy(dd_slice_of((uint8_t*)r->path_buf, sizeof r->path_buf), request->path);
	r->window = (HWND)pf_window_native(request->window);
	df_recording_script_init(&r->script);

	if (request->present_window)
	{
		presented_window_init(&r->presented, r->window);
	}

	if (sys_thread_start(&r->thread, win_screen_thread, r, NULL) != DD_OK)
	{
		sys_mutex_lock_exclusive(&r->summary_mutex);
		df_text_copy(dd_slice_of((uint8_t*)r->summary, sizeof r->summary),
		             df_cs("Recording failed: no thread to record on"));
		sys_mutex_unlock_exclusive(&r->summary_mutex);
		sys_atomic_store_u32(&r->finished, 1u);
	}

	return &r->base;
}

#endif
