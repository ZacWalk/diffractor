// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows implementations of Diffractor's media-shell integrations: WIA scanner, CD burning,
// desktop wallpaper, and Windows Shell property store / cloud-placeholder thumbnails.

#include "pch.h"
#include "app_text.h"
#include "platform_media_shell.h"
#include "libdesktop/platform/win32.h"

#include <wininet.h>
#include <ShlObj.h>
#include <Shlwapi.h>
#include <Thumbcache.h>
#include <Wia.h>
#include <comdef.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shobjidl.h>
#include <wincodec.h>

#pragma comment(lib, "wiaguid")
#pragma comment(lib, "propsys")

namespace
{
	std::string string_var(const PROPVARIANT& propVariant)
	{
		std::wstring value;
		if (VT_VECTOR & propVariant.vt)
		{
			LPWSTR* strings = nullptr;
			ULONG numStrings = 0;
			if (SUCCEEDED(PropVariantToStringVectorAlloc(propVariant, &strings, &numStrings)))
			{
				for (ULONG index = 0; index < numStrings; index++)
				{
					if (strings[index])
					{
						if (!value.empty()) value += L", ";
						value += strings[index];
						CoTaskMemFree(strings[index]);
					}
				}
				CoTaskMemFree(strings);
			}
		}
		else if (VT_LPWSTR == propVariant.vt && propVariant.pwszVal)
		{
			value = propVariant.pwszVal;
		}
		return core::utf16_to_utf8(value);
	}

	ComPtr<IDataObject> make_items_data_object(const std::vector<core::file_path>& files,
	                                           const std::vector<core::folder_path>& folders)
	{
		std::vector<PIDLIST_ABSOLUTE> pidls;
		pidls.reserve(files.size() + folders.size());

		for (const auto& f : files)
		{
			PIDLIST_ABSOLUTE pidl = nullptr;
			if (SUCCEEDED(SHParseDisplayName(platform::to_shell_path(f).c_str(), nullptr, &pidl, 0, nullptr)) && pidl)
				pidls.push_back(pidl);
		}
		for (const auto& d : folders)
		{
			PIDLIST_ABSOLUTE pidl = nullptr;
			if (SUCCEEDED(SHParseDisplayName(platform::to_shell_path(d).c_str(), nullptr, &pidl, 0, nullptr)) && pidl)
				pidls.push_back(pidl);
		}

		const core::scope_exit free_pidls([&pidls]
		{
			for (auto* p : pidls) ILFree(p);
		});

		if (pidls.empty()) return {};

		std::vector<PCIDLIST_ABSOLUTE> const_pidls(pidls.begin(), pidls.end());
		ComPtr<IShellItemArray> array;
		if (FAILED(
				SHCreateShellItemArrayFromIDLists(static_cast<UINT>(const_pidls.size()), const_pidls.data(), &array)))
			return {};

		ComPtr<IDataObject> data;
		array->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data));
		return data;
	}

	constexpr int max_shell_thumbnail_bytes = 0x1000000;
}

bool df::can_set_desktop_wallpaper()
{
	return true;
}

void df::set_desktop_wallpaper(const core::file_path path)
{
	const auto path_w = platform::to_shell_path(path);

	ComPtr<IActiveDesktop> sAD;
	const auto hr = CoCreateInstance(CLSID_ActiveDesktop, nullptr, CLSCTX_ALL, IID_PPV_ARGS(sAD.GetAddressOf()));

	if (SUCCEEDED(hr))
	{
		constexpr WALLPAPEROPT options = {sizeof(WALLPAPEROPT), WPSTYLE_CENTER};
		sAD->SetWallpaper(path_w.c_str(), 0);
		sAD->SetWallpaperOptions(&options, 0);
		sAD->ApplyChanges(AD_APPLY_ALL);
	}

	SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, const_cast<LPWSTR>(path_w.c_str()), SPIF_SENDCHANGE);
}

bool df::has_burner()
{
	bool result = false;

	ComPtr<ICDBurn> spBurn;
	if (SUCCEEDED(CoCreateInstance(CLSID_CDBurn, nullptr, CLSCTX_ALL, IID_PPV_ARGS(spBurn.GetAddressOf()))))
	{
		BOOL has_default_burner = FALSE;
		if (SUCCEEDED(spBurn->HasRecordableDrive(&has_default_burner))) result = has_default_burner != FALSE;
	}

	return result;
}

bool df::burn_to_cd(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders)
{
	if (platform::is_agent_session()) return false;
	bool result = false;

	ComPtr<ICDBurn> spBurn;
	if (SUCCEEDED(CoCreateInstance(CLSID_CDBurn, nullptr, CLSCTX_ALL, IID_PPV_ARGS(spBurn.GetAddressOf()))))
	{
		WCHAR szDefaultBurnerPath[4];
		if (SUCCEEDED(spBurn->GetRecorderDriveLetter(szDefaultBurnerPath, std::size(szDefaultBurnerPath))))
		{
			PIDLIST_ABSOLUTE pidlBurner = nullptr;
			if (SUCCEEDED(SHParseDisplayName(szDefaultBurnerPath, nullptr, &pidlBurner, 0, nullptr)) && pidlBurner)
			{
				const core::scope_exit free_pidl([pidlBurner] { ILFree(pidlBurner); });
				ComPtr<IShellFolder> spShellFolder;
				if (SUCCEEDED(SHBindToObject(nullptr, pidlBurner, nullptr, IID_PPV_ARGS(&spShellFolder))))
				{
					ComPtr<IDropTarget> spDropTarget;
					if (SUCCEEDED(spShellFolder->CreateViewObject(app_wnd(), IID_PPV_ARGS(&spDropTarget))))
					{
						if (const auto data = make_items_data_object(files, folders))
						{
							constexpr POINTL pt = {0};
							DWORD dwEffect = DROPEFFECT_LINK | DROPEFFECT_MOVE | DROPEFFECT_COPY;
							if (SUCCEEDED(spDropTarget->DragEnter(data.Get(), MK_LBUTTON, pt, &dwEffect)))
								result = SUCCEEDED(spDropTarget->Drop(data.Get(), MK_LBUTTON, pt, &dwEffect));
						}
					}
				}
			}
		}
	}

	return result;
}

bool df::can_scan()
{
	return true;
}

df::scan_result df::scan(const core::folder_path save_path)
{
	scan_result result;

	LONG num_files = 0;
	BSTR* file_paths = nullptr;
	ComPtr<IWiaItem2> pItem;

	ComPtr<IWiaDevMgr2> pWiaDevMgr2;
	auto hr = CoCreateInstance(CLSID_WiaDevMgr2, nullptr, CLSCTX_LOCAL_SERVER,
	                           IID_PPV_ARGS(pWiaDevMgr2.GetAddressOf()));

	if (SUCCEEDED(hr))
	{
		const _bstr_t folder(platform::to_shell_path(save_path).c_str());
		const _bstr_t name(L"scan");

		hr = pWiaDevMgr2->GetImageDlg(0, nullptr, app_wnd(), folder, name, &num_files, &file_paths, &pItem);

		if (SUCCEEDED(hr) && num_files > 0 && file_paths)
		{
			result.saved_file_path = core::file_path(core::utf16_to_utf8(file_paths[0]));
			result.success = true;
		}

		if (SUCCEEDED(hr) && num_files && file_paths)
		{
			for (auto i = 0; i < num_files; i++) SysFreeString(file_paths[i]);
			CoTaskMemFree(file_paths);
		}
	}

	if (FAILED(hr))
	{
		if (WIA_S_NO_DEVICE_AVAILABLE == hr) result.error_message = tt.error_connect_scanner;
		else result.error_message = tt.error_scanner;
	}

	return result;
}

platform::file_op_result df::write_shell_tags(const core::file_path path, const std::vector<std::string>& tags)
{
	const auto fail = [](const std::string_view step, const HRESULT hr)
	{
		return platform::file_op_result{platform::file_op_result_code::failed,
		                                std::format("{} failed: {:#010x}", step, static_cast<uint32_t>(hr))};
	};

	ComPtr<IPropertyStore> propStore;
	const auto w = platform::to_shell_path(path);
	HRESULT hr = SHGetPropertyStoreFromParsingName(w.c_str(), nullptr, GPS_READWRITE, IID_PPV_ARGS(&propStore));

	if (FAILED(hr)) return fail("SHGetPropertyStoreFromParsingName"sv, hr);

	PROPVARIANT propVar;
	PropVariantInit(&propVar);

	if (tags.empty())
	{
		propVar.vt = VT_EMPTY;
	}
	else
	{
		std::vector<std::wstring> wide_tags;
		wide_tags.reserve(tags.size());
		for (const auto& t : tags) wide_tags.emplace_back(core::utf8_to_utf16(t));

		std::vector<PCWSTR> ptrs;
		ptrs.reserve(wide_tags.size());
		for (const auto& wt : wide_tags) ptrs.push_back(wt.c_str());

		hr = InitPropVariantFromStringVector(ptrs.data(), static_cast<ULONG>(ptrs.size()), &propVar);
		if (FAILED(hr)) return fail("InitPropVariantFromStringVector"sv, hr);
	}

	hr = propStore->SetValue(PKEY_Keywords, propVar);
	PropVariantClear(&propVar);
	if (FAILED(hr)) return fail("IPropertyStore::SetValue"sv, hr);

	hr = propStore->Commit();
	if (FAILED(hr)) return fail("IPropertyStore::Commit"sv, hr);

	return {platform::file_op_result_code::ok};
}

namespace
{
	std::optional<std::string> read_shell_text(IPropertyStore& store, const PROPERTYKEY& key)
	{
		std::optional<std::string> result;
		PROPVARIANT value;
		PropVariantInit(&value);

		if (SUCCEEDED(store.GetValue(key, &value)))
		{
			if (value.vt == VT_LPWSTR && value.pwszVal) result = core::utf16_to_utf8(value.pwszVal);
			PropVariantClear(&value);
		}

		return result;
	}

	std::vector<std::string> read_shell_texts(IPropertyStore& store, const PROPERTYKEY& key)
	{
		std::vector<std::string> result;
		PROPVARIANT value;
		PropVariantInit(&value);

		if (SUCCEEDED(store.GetValue(key, &value)))
		{
			if (value.vt == (VT_VECTOR | VT_LPWSTR))
			{
				for (ULONG i = 0; i < value.calpwstr.cElems; ++i)
					result.emplace_back(core::utf16_to_utf8(value.calpwstr.pElems[i]));
			}
			PropVariantClear(&value);
		}

		return result;
	}

	// The store takes its own copy of the value, which is cleared here whether it took it or not.
	HRESULT write_shell_value(IPropertyStore& store, const PROPERTYKEY& key, PROPVARIANT& value)
	{
		const auto hr = store.SetValue(key, value);
		PropVariantClear(&value);
		return hr;
	}

	HRESULT write_shell_text(IPropertyStore& store, const PROPERTYKEY& key, const std::optional<std::string>& text)
	{
		if (!text) return S_OK;

		PROPVARIANT value;
		PropVariantInit(&value);

		if (!text->empty())
		{
			const auto hr = InitPropVariantFromString(core::utf8_to_utf16(*text).c_str(), &value);
			if (FAILED(hr)) return hr;
		}

		return write_shell_value(store, key, value);
	}

	HRESULT write_shell_texts(IPropertyStore& store, const PROPERTYKEY& key, const std::vector<std::string>& texts)
	{
		if (texts.empty()) return S_OK;

		std::vector<std::wstring> wide;
		wide.reserve(texts.size());
		for (const auto& text : texts) wide.emplace_back(core::utf8_to_utf16(text));

		std::vector<PCWSTR> pointers;
		pointers.reserve(wide.size());
		for (const auto& text : wide) pointers.push_back(text.c_str());

		PROPVARIANT value;
		const auto hr = InitPropVariantFromStringVector(pointers.data(), static_cast<ULONG>(pointers.size()), &value);
		return FAILED(hr) ? hr : write_shell_value(store, key, value);
	}
}

platform::file_op_result df::write_shell_metadata(const core::file_path path, const metadata_result& values)
{
	const auto fail = [](const std::string_view step, const HRESULT hr)
	{
		return platform::file_op_result{platform::file_op_result_code::failed,
		                                std::format("{} failed: {:#010x}", step, static_cast<uint32_t>(hr))};
	};

	ComPtr<IPropertyStore> store;
	const auto w = platform::to_shell_path(path);
	auto hr = SHGetPropertyStoreFromParsingName(w.c_str(), nullptr, GPS_READWRITE, IID_PPV_ARGS(&store));
	if (FAILED(hr)) return fail("SHGetPropertyStoreFromParsingName"sv, hr);

	hr = write_shell_text(*store.Get(), PKEY_Title, values.title);
	if (SUCCEEDED(hr)) hr = write_shell_text(*store.Get(), PKEY_Comment, values.comment);
	if (SUCCEEDED(hr)) hr = write_shell_text(*store.Get(), PKEY_Subject, values.subject);
	if (SUCCEEDED(hr)) hr = write_shell_text(*store.Get(), PKEY_Copyright, values.copyright);
	if (SUCCEEDED(hr)) hr = write_shell_texts(*store.Get(), PKEY_Author, values.authors);
	if (SUCCEEDED(hr)) hr = write_shell_texts(*store.Get(), PKEY_Keywords, values.tags);

	if (SUCCEEDED(hr) && values.rating)
	{
		PROPVARIANT value;
		hr = InitPropVariantFromUInt32(static_cast<ULONG>(*values.rating), &value);
		if (SUCCEEDED(hr)) hr = write_shell_value(*store.Get(), PKEY_Rating, value);
	}

	if (SUCCEEDED(hr) && values.date_taken)
	{
		// The shell holds a time as UTC, and turns it into the photo's local time as it writes it.
		const auto utc = ts_to_ft(platform::local_to_utc(*values.date_taken).to_int64());
		PROPVARIANT value;
		hr = InitPropVariantFromFileTime(&utc, &value);
		if (SUCCEEDED(hr)) hr = write_shell_value(*store.Get(), PKEY_Photo_DateTaken, value);
	}

	if (FAILED(hr)) return fail("IPropertyStore::SetValue"sv, hr);

	hr = store->Commit();
	if (FAILED(hr)) return fail("IPropertyStore::Commit"sv, hr);

	return {platform::file_op_result_code::ok};
}

df::metadata_result df::read_shell_metadata(const core::file_path path)
{
	metadata_result result;

	ComPtr<IPropertyStore> store;
	const auto w = platform::to_shell_path(path);
	if (FAILED(SHGetPropertyStoreFromParsingName(w.c_str(), nullptr, GPS_DEFAULT, IID_PPV_ARGS(&store)))) return result;

	result.title = read_shell_text(*store.Get(), PKEY_Title);
	result.comment = read_shell_text(*store.Get(), PKEY_Comment);
	result.subject = read_shell_text(*store.Get(), PKEY_Subject);
	result.copyright = read_shell_text(*store.Get(), PKEY_Copyright);
	result.authors = read_shell_texts(*store.Get(), PKEY_Author);
	result.tags = read_shell_texts(*store.Get(), PKEY_Keywords);

	PROPVARIANT value;
	PropVariantInit(&value);
	if (SUCCEEDED(store->GetValue(PKEY_Rating, &value)))
	{
		if (value.vt == VT_UI4) result.rating = static_cast<int>(value.ulVal);
		PropVariantClear(&value);
	}

	PropVariantInit(&value);
	if (SUCCEEDED(store->GetValue(PKEY_Photo_DateTaken, &value)))
	{
		if (value.vt == VT_FILETIME) result.date_taken = platform::utc_to_local(core::date_t(ft_to_ts(value.filetime)));
		PropVariantClear(&value);
	}

	return result;
}

df::get_cached_file_properties_response df::read_shell_properties(const core::file_path path,
                                                                  shell_properties& properties_out)
{
	auto result = get_cached_file_properties_response::fail;

	ComPtr<IShellItem2> item;
	HRESULT hr = SHCreateItemFromParsingName(platform::to_shell_path(path).c_str(), nullptr, IID_PPV_ARGS(&item));

	if (SUCCEEDED(hr))
	{
		constexpr GETPROPERTYSTOREFLAGS flags = GPS_DEFAULT;
		ComPtr<IPropertyStore> propStore;
		hr = item->GetPropertyStore(flags, IID_PPV_ARGS(&propStore));

		if (SUCCEEDED(hr))
		{
			result = get_cached_file_properties_response::ok;
			DWORD propCount = 0;
			hr = propStore->GetCount(&propCount);

			bool has_gps_lat = false;
			bool has_gps_lon = false;
			double gps_lat = 0.0;
			double gps_lon = 0.0;
			std::wstring gps_lat_ref;
			std::wstring gps_lon_ref;

			if (SUCCEEDED(hr))
			{
				for (DWORD i = 0; i < propCount; i++)
				{
					PROPERTYKEY propKey = {0};
					if (SUCCEEDED(propStore->GetAt(i, &propKey)))
					{
						PROPVARIANT propVar;
						if (SUCCEEDED(propStore->GetValue(propKey, &propVar)))
						{
							if (PKEY_Music_AlbumArtist == propKey) properties_out.album_artist = string_var(propVar);
							else if (PKEY_Music_Artist == propKey) properties_out.artist = string_var(propVar);
							else if (PKEY_Title == propKey) properties_out.title = string_var(propVar);
							else if (PKEY_Music_Genre == propKey) properties_out.genre = string_var(propVar);
							else if (PKEY_Music_AlbumTitle == propKey) properties_out.album = string_var(propVar);
							else if (PKEY_Comment == propKey) properties_out.comment = string_var(propVar);
							else if (PKEY_Media_Year == propKey && VT_UI4 == propVar.vt)
								properties_out.year = propVar.ulVal;
							else if (PKEY_Music_TrackNumber == propKey && VT_UI4 == propVar.vt)
								properties_out.track = propVar.ulVal;
							else if (PKEY_Image_HorizontalSize == propKey && VT_UI4 == propVar.vt)
								properties_out.width = propVar.ulVal;
							else if (PKEY_Image_VerticalSize == propKey && VT_UI4 == propVar.vt)
								properties_out.height = propVar.ulVal;
							else if (PKEY_Photo_Orientation == propKey && VT_UI2 == propVar.vt && propVar.uiVal >= 1 &&
							         propVar.uiVal <= 8)
								properties_out.orientation = propVar.uiVal;
							else if (PKEY_Photo_DateTaken == propKey && VT_FILETIME == propVar.vt)
								properties_out.date_taken = ft_to_ts(propVar.filetime);
							else if (PKEY_Keywords == propKey)
							{
								LPWSTR* strings = nullptr;
								ULONG numStrings = 0;
								if (SUCCEEDED(PropVariantToStringVectorAlloc(propVar, &strings, &numStrings)))
								{
									std::vector<std::string> keywords;
									keywords.reserve(numStrings);
									for (ULONG s = 0; s < numStrings; ++s)
									{
										keywords.emplace_back(core::utf16_to_utf8(strings[s]));
										CoTaskMemFree(strings[s]);
									}
									CoTaskMemFree(strings);
									properties_out.keywords = std::move(keywords);
								}
							}
							else if (PKEY_GPS_LatitudeDecimal == propKey && VT_R8 == propVar.vt)
							{
								gps_lat = propVar.dblVal;
								has_gps_lat = true;
							}
							else if (PKEY_GPS_LongitudeDecimal == propKey && VT_R8 == propVar.vt)
							{
								gps_lon = propVar.dblVal;
								has_gps_lon = true;
							}
							else if (PKEY_GPS_LatitudeRef == propKey && VT_LPWSTR == propVar.vt && propVar.pwszVal)
								gps_lat_ref = propVar.pwszVal;
							else if (PKEY_GPS_LongitudeRef == propKey && VT_LPWSTR == propVar.vt && propVar.pwszVal)
								gps_lon_ref = propVar.pwszVal;
							else if ((PKEY_ThumbnailStream == propKey || PKEY_Thumbnail == propKey) &&
							         VT_STREAM == propVar.vt && propVar.pStream != nullptr)
							{
								IStream* stream = propVar.pStream;
								STATSTG stats = {};
								if (SUCCEEDED(stream->Stat(&stats, STATFLAG_NONAME)))
								{
									const auto thumbnail_size = stats.cbSize.QuadPart;
									if (thumbnail_size > 0 && thumbnail_size <= max_shell_thumbnail_bytes)
									{
										core::blob blob;
										blob.resize(static_cast<size_t>(thumbnail_size));
										size_t total_read = 0;
										while (total_read < blob.size())
										{
											ULONG bytes_read = 0;
											if (FAILED(stream->Read(blob.data() + total_read,
											                        static_cast<ULONG>(blob.size() - total_read),
											                        &bytes_read)) ||
											    bytes_read == 0)
												break;
											total_read += bytes_read;
										}
										if (total_read == blob.size()) properties_out.thumbnail = std::move(blob);
									}
								}
							}
							PropVariantClear(&propVar);
						}
					}
				}
			}

			if (has_gps_lat && has_gps_lon)
			{
				auto lat = std::abs(gps_lat);
				auto lon = std::abs(gps_lon);
				if (gps_lat_ref.empty()) lat = gps_lat;
				else if (gps_lat_ref == L"S" || gps_lat_ref == L"s") lat = -lat;
				if (gps_lon_ref.empty()) lon = gps_lon;
				else if (gps_lon_ref == L"W" || gps_lon_ref == L"w") lon = -lon;
				properties_out.latitude = lat;
				properties_out.longitude = lon;
			}
		}
	}

	return result;
}

df::get_cached_file_properties_response df::get_shell_thumbnail(const core::file_path path,
                                                                const core::sizei requested_extent,
                                                                const bool allow_network, bgra_pixels& thumbnail_out)
{
	auto result = get_cached_file_properties_response::fail;
	const auto path_w = platform::to_shell_path(path);

	ComPtr<IShellItemImageFactory> factory;
	auto hr = SHCreateItemFromParsingName(path_w.c_str(), nullptr, IID_PPV_ARGS(&factory));
	if (FAILED(hr)) return result;

	const auto extent = std::max({requested_extent.cx, requested_extent.cy, 32});
	const SIZE size{extent, extent};

	int flags = SIIGBF_RESIZETOFIT;
	if (!allow_network) flags |= SIIGBF_INCACHEONLY;

	HBITMAP hbitmap = nullptr;
	hr = factory->GetImage(size, flags, &hbitmap);
	const core::scope_exit free_bitmap([&hbitmap]
	{
		if (hbitmap) DeleteObject(hbitmap);
	});

	if (hr == WTS_E_EXTRACTIONPENDING || hr == E_PENDING) return get_cached_file_properties_response::pending;
	if (FAILED(hr) || hbitmap == nullptr) return result;

	ComPtr<IWICImagingFactory> wic;
	hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

	ComPtr<IWICBitmap> wic_bitmap;
	if (SUCCEEDED(hr)) hr = wic->CreateBitmapFromHBITMAP(hbitmap, nullptr, WICBitmapUseAlpha, &wic_bitmap);

	ComPtr<IWICFormatConverter> converter;
	if (SUCCEEDED(hr)) hr = wic->CreateFormatConverter(&converter);

	if (SUCCEEDED(hr))
	{
		hr = converter->Initialize(wic_bitmap.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
		                           0.0f, WICBitmapPaletteTypeMedianCut);
	}

	uint32_t w = 0;
	uint32_t h = 0;
	if (SUCCEEDED(hr)) hr = converter->GetSize(&w, &h);

	if (SUCCEEDED(hr) && w > 0 && h > 0)
	{
		bgra_pixels pixels;
		pixels.width = w;
		pixels.height = h;
		const auto stride = static_cast<size_t>(w) * 4u;
		pixels.pixels.resize(stride * h);

		if (SUCCEEDED(converter->CopyPixels(nullptr, static_cast<uint32_t>(stride),
		                                    static_cast<uint32_t>(pixels.pixels.size()), pixels.pixels.data())))
		{
			const auto* const px = pixels.pixels.data();
			size_t transparent = 0;
			size_t sampled = 0;

			for (uint32_t y = 0; y < h; y += 2)
			{
				const auto* const row = px + static_cast<size_t>(y) * stride;
				for (uint32_t x = 0; x < w; x += 2)
				{
					if (row[static_cast<size_t>(x) * 4 + 3] == 0) ++transparent;
					++sampled;
				}
			}

			const auto transparent_fraction = sampled ? static_cast<double>(transparent) / sampled : 1.0;
			if (transparent_fraction > 0.10) return get_cached_file_properties_response::pending;

			thumbnail_out = std::move(pixels);
			result = get_cached_file_properties_response::ok;
		}
	}

	return result;
}
