// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's Windows side of media: FFmpeg's D3D11VA hardware decoding, whether the driver
// decodes a stream, the decode device - one of its own on the GPU the renderer draws with - and the copy of
// its pictures into memory.

#include "av_format.h"
#include "libdesktop/platform/system.h"

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>

#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>

#include <stdio.h>
#include <string.h>

/* The one hardware decoder used. Its pictures arrive as D3D11 array textures, which the download ring copies
   into memory, so any other hwaccel the codec advertises - dxva2 among them - is deliberately not selected. */
df_av_hw_decode_target df_av_platform_hw_decode_target(void)
{
	df_av_hw_decode_target t;
	t.device_type = (int32_t)AV_HWDEVICE_TYPE_D3D11VA;
	t.pix_fmt = AV_PIX_FMT_D3D11;
	return t;
}

/* The decoder profiles FFmpeg's D3D11VA hwaccels ask the driver for (libavcodec/dxva2.c), spelled out
   so the check needs no GUID library. Values as d3d11.h's D3D11_DECODER_PROFILE_*. */
static const GUID df_profile_h264_nofgt = {0x1b81be68,
                                           0xa0c7,
                                           0x11d3,
                                           {0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5}};
static const GUID df_profile_h264_fgt = {0x1b81be69, 0xa0c7, 0x11d3, {0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5}};
static const GUID df_profile_mpeg2 = {0xee27417f, 0x5e28, 0x4e65, {0xbe, 0xea, 0x1d, 0x26, 0xb5, 0x08, 0xad, 0xc9}};
static const GUID df_profile_mpeg2and1 = {0x86695f12, 0x340e, 0x4f04, {0x9f, 0xd3, 0x92, 0x53, 0xdd, 0x32, 0x74, 0x60}};
static const GUID df_profile_vc1 = {0x1b81bea3, 0xa0c7, 0x11d3, {0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5}};
static const GUID df_profile_vc1_d2010 = {0x1b81bea4, 0xa0c7, 0x11d3, {0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5}};
static const GUID df_profile_hevc_main = {0x5b11d51b, 0x2f4c, 0x4452, {0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0}};
static const GUID df_profile_hevc_main10 = {0x107af0e0,
                                            0xef1a,
                                            0x4d19,
                                            {0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13}};
static const GUID df_profile_vp9_0 = {0x463707f8, 0xa1d0, 0x4585, {0x87, 0x6d, 0x83, 0xaa, 0x6d, 0x60, 0xb8, 0x9e}};
static const GUID df_profile_vp9_2 = {0xa4c749ef, 0x6ecf, 0x48aa, {0x84, 0x48, 0x50, 0xa7, 0xa1, 0x16, 0x5f, 0xf7}};
static const GUID df_profile_av1_0 = {0xb8be4ccb, 0xcf53, 0x46ba, {0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a}};

/* The profiles that decode this codec at this depth; any one of them will do. Returns count written (0..2). */
static size_t hw_decoder_profiles(enum AVCodecID codec, int32_t bit_depth, GUID out[2])
{
	switch ((int32_t)codec)
	{
	case AV_CODEC_ID_H264:
		if (bit_depth <= 8)
		{
			out[0] = df_profile_h264_nofgt;
			out[1] = df_profile_h264_fgt;
			return 2;
		}
		break;
	case AV_CODEC_ID_MPEG2VIDEO:
		if (bit_depth <= 8)
		{
			out[0] = df_profile_mpeg2;
			out[1] = df_profile_mpeg2and1;
			return 2;
		}
		break;
	case AV_CODEC_ID_VC1:
	case AV_CODEC_ID_WMV3:
		if (bit_depth <= 8)
		{
			out[0] = df_profile_vc1_d2010;
			out[1] = df_profile_vc1;
			return 2;
		}
		break;
	case AV_CODEC_ID_HEVC:
		if (bit_depth <= 8)
		{
			out[0] = df_profile_hevc_main;
			return 1;
		}
		if (bit_depth == 10)
		{
			out[0] = df_profile_hevc_main10;
			return 1;
		}
		break;
	case AV_CODEC_ID_VP9:
		if (bit_depth <= 8)
		{
			out[0] = df_profile_vp9_0;
			return 1;
		}
		if (bit_depth == 10)
		{
			out[0] = df_profile_vp9_2;
			return 1;
		}
		break;
	case AV_CODEC_ID_AV1:
		if (bit_depth <= 10)
		{
			out[0] = df_profile_av1_0;
			return 1;
		}
		break;
	default: break;
	}

	return 0;
}

static ID3D11VideoDevice* hw_video_device(struct AVBufferRef* device)
{
	const AVHWDeviceContext* device_ctx = device != NULL ? (const AVHWDeviceContext*)device->data : NULL;
	const AVD3D11VADeviceContext* hwctx = device_ctx != NULL ? (const AVD3D11VADeviceContext*)device_ctx->hwctx : NULL;
	return hwctx != NULL ? hwctx->video_device : NULL;
}

/* The questions FFmpeg's hwaccel asks at initialisation, asked first: the profile, the output format,
   and a decoder configuration at this size. */
bool df_av_platform_hw_decode_supported(struct AVBufferRef* device, enum AVCodecID codec, int32_t bit_depth,
                                        int32_t width, int32_t height)
{
	ID3D11VideoDevice* video_device = hw_video_device(device);
	if (video_device == NULL || width <= 0 || height <= 0)
	{
		return false;
	}

	GUID wanted[2];
	const size_t wanted_count = hw_decoder_profiles(codec, bit_depth, wanted);
	if (wanted_count == 0)
	{
		return false;
	}

	const DXGI_FORMAT format = bit_depth > 8 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
	const UINT count = video_device->lpVtbl->GetVideoDecoderProfileCount(video_device);

	for (UINT i = 0; i < count; ++i)
	{
		GUID profile;
		memset(&profile, 0, sizeof profile);
		if (FAILED(video_device->lpVtbl->GetVideoDecoderProfile(video_device, i, &profile)))
		{
			continue;
		}

		bool match = false;
		for (size_t j = 0; j < wanted_count; ++j)
		{
			if (memcmp(&profile, &wanted[j], sizeof(GUID)) == 0)
			{
				match = true;
				break;
			}
		}
		if (!match)
		{
			continue;
		}

		BOOL supported = FALSE;
		if (FAILED(video_device->lpVtbl->CheckVideoDecoderFormat(video_device, &profile, format, &supported)) ||
		    !supported)
		{
			continue;
		}

		D3D11_VIDEO_DECODER_DESC desc;
		memset(&desc, 0, sizeof desc);
		desc.Guid = profile;
		desc.SampleWidth = (UINT)width;
		desc.SampleHeight = (UINT)height;
		desc.OutputFormat = format;

		UINT configs = 0;
		if (SUCCEEDED(video_device->lpVtbl->GetVideoDecoderConfigCount(video_device, &desc, &configs)) && configs > 0)
		{
			return true;
		}
	}

	return false;
}

bool df_av_platform_hw_device_usable(struct AVBufferRef* device)
{
	const AVHWDeviceContext* device_ctx = device != NULL ? (const AVHWDeviceContext*)device->data : NULL;
	const AVD3D11VADeviceContext* hwctx = device_ctx != NULL ? (const AVD3D11VADeviceContext*)device_ctx->hwctx : NULL;
	return hwctx != NULL && hwctx->device != NULL &&
	       hwctx->device->lpVtbl->GetDeviceRemovedReason(hwctx->device) == S_OK;
}

/* FFmpeg's D3D11VA context around a device, protected the way FFmpeg protects the devices it makes. Null when
   FFmpeg refuses it. */
static AVBufferRef* wrap_decode_device(ID3D11Device* device)
{
	if (device == NULL)
	{
		return NULL;
	}

	ID3D10Multithread* multithread = NULL;
	if (SUCCEEDED(device->lpVtbl->QueryInterface(device, &IID_ID3D10Multithread, (void**)&multithread)) &&
	    multithread != NULL)
	{
		multithread->lpVtbl->SetMultithreadProtected(multithread, TRUE);
		multithread->lpVtbl->Release(multithread);
	}

	AVBufferRef* ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
	if (ref == NULL)
	{
		device->lpVtbl->Release(device);
		return NULL;
	}

	/* The context owns the device from here, and releases it on a failed init as well as with its last
	   reference. Init fills in the contexts, the video interfaces and the lock. */
	AVHWDeviceContext* device_ctx = (AVHWDeviceContext*)ref->data;
	((AVD3D11VADeviceContext*)device_ctx->hwctx)->device = device;

	if (av_hwdevice_ctx_init(ref) == 0)
	{
		return ref;
	}

	av_buffer_unref(&ref);
	return NULL;
}

static bool test_render_device_override = false;
static ID3D11Device* test_render_device = NULL;
static bool test_render_adapter_override = false;
static LUID test_render_adapter = {0};

void df_av_platform_set_render_device_for_test(void* device)
{
	test_render_device_override = true;
	test_render_device = (ID3D11Device*)device;
}

void df_av_platform_set_render_adapter_for_test(uint32_t low_part, int32_t high_part)
{
	test_render_adapter_override = true;
	test_render_adapter.LowPart = (DWORD)low_part;
	test_render_adapter.HighPart = (LONG)high_part;
}

void df_av_platform_clear_render_overrides_for_test(void)
{
	test_render_device_override = false;
	test_render_device = NULL;
	test_render_adapter_override = false;
	memset(&test_render_adapter, 0, sizeof test_render_adapter);
}

static IDXGIAdapter1* find_adapter_by_luid(LUID luid)
{
	if (luid.LowPart == 0 && luid.HighPart == 0)
	{
		return NULL;
	}

	IDXGIFactory1* factory = NULL;
	if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void**)&factory)) || factory == NULL)
	{
		return NULL;
	}

	IDXGIAdapter1* adapter = NULL;
	for (UINT i = 0; SUCCEEDED(factory->lpVtbl->EnumAdapters1(factory, i, &adapter)); ++i)
	{
		DXGI_ADAPTER_DESC1 desc;
		memset(&desc, 0, sizeof desc);
		if (SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &desc)) && desc.AdapterLuid.LowPart == luid.LowPart &&
		    desc.AdapterLuid.HighPart == luid.HighPart)
		{
			factory->lpVtbl->Release(factory);
			return adapter;
		}
		adapter->lpVtbl->Release(adapter);
		adapter = NULL;
	}

	factory->lpVtbl->Release(factory);
	return NULL;
}

void* df_av_platform_find_adapter_by_luid(uint32_t low_part, int32_t high_part)
{
	LUID luid;
	luid.LowPart = (DWORD)low_part;
	luid.HighPart = (LONG)high_part;
	return find_adapter_by_luid(luid);
}

static IDXGIAdapter1* adapter_of_device(ID3D11Device* device)
{
	if (device == NULL)
	{
		return NULL;
	}

	IDXGIDevice* dxgi_device = NULL;
	if (FAILED(device->lpVtbl->QueryInterface(device, &IID_IDXGIDevice, (void**)&dxgi_device)) || dxgi_device == NULL)
	{
		return NULL;
	}

	IDXGIAdapter* adapter = NULL;
	IDXGIAdapter1* adapter1 = NULL;
	if (SUCCEEDED(dxgi_device->lpVtbl->GetAdapter(dxgi_device, &adapter)) && adapter != NULL)
	{
		if (FAILED(adapter->lpVtbl->QueryInterface(adapter, &IID_IDXGIAdapter1, (void**)&adapter1)))
		{
			adapter1 = NULL;
		}
		adapter->lpVtbl->Release(adapter);
	}

	dxgi_device->lpVtbl->Release(dxgi_device);
	return adapter1;
}

/* A device of its own on the render adapter, never the render device. libdesktop publishes every decoded picture
   through a shared GPU texture, so sharing the render device would still not remove the cross-frame copy, while its
   immediate context would queue decoding behind the UI thread's uploads and presents. Those wait for the display's
   refresh: a 4K60 video decoded on that context reached about 42 frames a second. Left to itself FFmpeg makes the
   device on whichever adapter is the default when the first video opens, which need not be the renderer's -
   docking, or an external display becoming the primary one, moves the default. */
struct AVBufferRef* df_av_platform_create_hw_device(int32_t device_type)
{
	if (device_type != (int32_t)AV_HWDEVICE_TYPE_D3D11VA)
	{
		return NULL;
	}

	ID3D11Device* render_dev = test_render_device_override ? test_render_device : (ID3D11Device*)pf_gpu_device();
	IDXGIAdapter1* adapter = render_dev != NULL ? adapter_of_device(render_dev) : NULL;
	if (adapter == NULL && test_render_adapter_override)
	{
		adapter = find_adapter_by_luid(test_render_adapter);
	}

	if (adapter != NULL)
	{
		DXGI_ADAPTER_DESC1 desc;
		memset(&desc, 0, sizeof desc);
		adapter->lpVtbl->GetDesc1(adapter, &desc);

		char name[128];
		name[0] = '\0';
		(void)WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, (int)sizeof name, NULL, NULL);

		/* What FFmpeg's own creation asks for: the video interfaces, at the default feature levels. */
		ID3D11Device* device = NULL;
		const HRESULT hr = D3D11CreateDevice((IDXGIAdapter*)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL,
		                                     D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &device,
		                                     NULL, NULL);
		adapter->lpVtbl->Release(adapter);

		char msg[256];
		if (SUCCEEDED(hr) && device != NULL)
		{
			AVBufferRef* ref = wrap_decode_device(device);
			if (ref != NULL)
			{
				(void)snprintf(msg, sizeof msg, "hardware decode device on %s", name);
				df_log(df_cs("df_av_platform_create_hw_device"), df_cs(msg));
				return ref;
			}

			(void)snprintf(msg, sizeof msg, "FFmpeg refused the decode device on %s - using the default adapter", name);
			df_log(df_cs("df_av_platform_create_hw_device"), df_cs(msg));
		}
		else
		{
			(void)snprintf(msg, sizeof msg, "no decode device on %s (%x) - using the default adapter", name,
			               (uint32_t)hr);
			df_log(df_cs("df_av_platform_create_hw_device"), df_cs(msg));
		}
	}

	AVBufferRef* ref = NULL;
	return av_hwdevice_ctx_create(&ref, AV_HWDEVICE_TYPE_D3D11VA, NULL, NULL, 0) == 0 ? ref : NULL;
}

/* ---- Download -------------------------------------------------------------------------------------------- */

static const AVD3D11VADeviceContext* frame_device(const AVFrame* frame)
{
	if (frame == NULL || frame->format != AV_PIX_FMT_D3D11 || frame->hw_frames_ctx == NULL || frame->data[0] == NULL)
	{
		return NULL;
	}
	const AVHWFramesContext* frames = (const AVHWFramesContext*)frame->hw_frames_ctx->data;
	const AVD3D11VADeviceContext* hwctx = frames->device_ctx != NULL
	                                          ? (const AVD3D11VADeviceContext*)frames->device_ctx->hwctx
	                                          : NULL;
	return hwctx != NULL && hwctx->device != NULL && hwctx->device_context != NULL ? hwctx : NULL;
}

void df_av_platform_download_release(df_av_hw_download* download)
{
	if (download == NULL)
	{
		return;
	}
	for (int32_t i = 0; i < DF_AV_HW_DOWNLOAD_RING; ++i)
	{
		ID3D11Texture2D* staging = (ID3D11Texture2D*)download->staging[i];
		if (staging != NULL)
		{
			staging->lpVtbl->Release(staging);
		}
	}
	memset(download, 0, sizeof *download);
}

/* Staging pictures the size and format of the decoder's, made again only when those change. */
static bool ensure_staging(df_av_hw_download* download, ID3D11Device* device, const D3D11_TEXTURE2D_DESC* source)
{
	if (download->device == device && download->format == (uint32_t)source->Format &&
	    download->width == source->Width && download->height == source->Height)
	{
		return true;
	}

	df_av_platform_download_release(download);

	D3D11_TEXTURE2D_DESC desc;
	memset(&desc, 0, sizeof desc);
	desc.Width = source->Width;
	desc.Height = source->Height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = source->Format;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

	for (int32_t i = 0; i < DF_AV_HW_DOWNLOAD_RING; ++i)
	{
		ID3D11Texture2D* staging = NULL;
		if (FAILED(device->lpVtbl->CreateTexture2D(device, &desc, NULL, &staging)) || staging == NULL)
		{
			df_av_platform_download_release(download);
			return false;
		}
		download->staging[i] = staging;
	}

	download->device = device;
	download->format = (uint32_t)source->Format;
	download->width = source->Width;
	download->height = source->Height;
	download->next = 0;
	return true;
}

int32_t df_av_platform_download_queue(df_av_hw_download* download, const struct AVFrame* frame)
{
	const AVD3D11VADeviceContext* hwctx = frame_device(frame);
	if (download == NULL || hwctx == NULL)
	{
		return -1;
	}

	ID3D11Texture2D* source = (ID3D11Texture2D*)frame->data[0];
	const UINT index = (UINT)(intptr_t)frame->data[1];
	D3D11_TEXTURE2D_DESC desc;
	memset(&desc, 0, sizeof desc);
	source->lpVtbl->GetDesc(source, &desc);

	if ((desc.Format != DXGI_FORMAT_NV12 && desc.Format != DXGI_FORMAT_P010) ||
	    !ensure_staging(download, hwctx->device, &desc))
	{
		return -1;
	}

	const int32_t slot = download->next;
	download->next = (slot + 1) % DF_AV_HW_DOWNLOAD_RING;

	/* Flushed, so the copy is under way by the time its slot is read. */
	ID3D11DeviceContext* context = hwctx->device_context;
	hwctx->lock(hwctx->lock_ctx);
	context->lpVtbl->CopySubresourceRegion(context, (ID3D11Resource*)download->staging[slot], 0, 0, 0, 0,
	                                       (ID3D11Resource*)source, index, NULL);
	context->lpVtbl->Flush(context);
	hwctx->unlock(hwctx->lock_ctx);
	return slot;
}

bool df_av_platform_download_map(df_av_hw_download* download, int32_t slot, const struct AVFrame* frame,
                                 struct AVFrame* view)
{
	const AVD3D11VADeviceContext* hwctx = frame_device(frame);
	if (download == NULL || view == NULL || hwctx == NULL || slot < 0 || slot >= DF_AV_HW_DOWNLOAD_RING ||
	    download->staging[slot] == NULL || download->device != hwctx->device)
	{
		return false;
	}

	ID3D11DeviceContext* context = hwctx->device_context;
	ID3D11Resource* staging = (ID3D11Resource*)download->staging[slot];
	D3D11_MAPPED_SUBRESOURCE mapped;
	memset(&mapped, 0, sizeof mapped);

	/* Normally finished a picture ago. When the GPU is behind, the wait is the one FFmpeg's transfer has
	   every time. */
	hwctx->lock(hwctx->lock_ctx);
	HRESULT hr = context->lpVtbl->Map(context, staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
	if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
	{
		hr = context->lpVtbl->Map(context, staging, 0, D3D11_MAP_READ, 0, &mapped);
	}
	hwctx->unlock(hwctx->lock_ctx);

	if (FAILED(hr) || mapped.pData == NULL)
	{
		return false;
	}

	const AVHWFramesContext* frames = (const AVHWFramesContext*)frame->hw_frames_ctx->data;
	av_frame_unref(view);
	view->format = frames->sw_format;
	view->width = frame->width;
	view->height = frame->height;
	view->data[0] = (uint8_t*)mapped.pData;
	view->linesize[0] = (int)mapped.RowPitch;
	view->data[1] = (uint8_t*)mapped.pData + (size_t)mapped.RowPitch * download->height;
	view->linesize[1] = (int)mapped.RowPitch;

	if (av_frame_copy_props(view, frame) < 0)
	{
		df_av_platform_download_unmap(download, slot, frame);
		av_frame_unref(view);
		return false;
	}
	return true;
}

void df_av_platform_download_unmap(df_av_hw_download* download, int32_t slot, const struct AVFrame* frame)
{
	const AVD3D11VADeviceContext* hwctx = frame_device(frame);
	if (download == NULL || hwctx == NULL || slot < 0 || slot >= DF_AV_HW_DOWNLOAD_RING ||
	    download->staging[slot] == NULL)
	{
		return;
	}

	ID3D11DeviceContext* context = hwctx->device_context;
	hwctx->lock(hwctx->lock_ctx);
	context->lpVtbl->Unmap(context, (ID3D11Resource*)download->staging[slot], 0);
	hwctx->unlock(hwctx->lock_ctx);
}

#endif
