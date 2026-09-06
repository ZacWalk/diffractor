// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The libmtp-backed device behind the Linux portable-device logic: libmtp is started once, devices are
// detected and opened uncached, and read and copied from. It is the one file that includes libmtp, linked shared, and
// the part that only a real device exercises.

#include "pch.h"
#include "platform_media_shell.h"
#include "platform_linux_mtp_internal.h"

#include <libmtp.h>

#include <cerrno>
#include <unistd.h>

namespace
{
	using namespace df::mtp;

	static_assert(mtp_root_folder == LIBMTP_FILES_AND_FOLDERS_ROOT,
	              "the logic asks for a storage's top by libmtp's number");

	struct libmtp_free
	{
		void operator()(void* memory) const { std::free(memory); }
	};

	// A string libmtp allocated for the caller.
	std::string take_text(char* text)
	{
		const std::unique_ptr<char, libmtp_free> owned(text);
		return text ? std::string(core::trim(text)) : std::string();
	}

	// A string that stays libmtp's own.
	std::string borrowed_text(const char* text)
	{
		return text ? std::string(core::trim(text)) : std::string();
	}

	// The PTP layer's own codes for a transport that failed or timed out, as libmtp words them: "PTP Layer error 02ff".
	bool is_transport_failure(const mtp_stack_entry& entry)
	{
		switch (entry.number)
		{
		case LIBMTP_ERROR_USB_LAYER:
		case LIBMTP_ERROR_CONNECTING:
		case LIBMTP_ERROR_NO_DEVICE_ATTACHED: return true;
		case LIBMTP_ERROR_PTP_LAYER: break;
		default: return false;
		}

		constexpr std::string_view prefix = "PTP Layer error ";
		if (!entry.text.starts_with(prefix) || entry.text.size() < prefix.size() + 4) return false;

		uint32_t code = 0;
		const auto* const first = entry.text.data() + prefix.size();
		const auto [end, error] = std::from_chars(first, first + 4, code, 16);

		// No device, a timeout, and an input or output error.
		return error == std::errc{} && end == first + 4 && (code == 0x02f9 || code == 0x02fa || code == 0x02ff);
	}

	// What a transfer reports as it goes: libmtp asks, as the data arrives, whether to go on.
	struct transfer_watch
	{
		const std::function<bool()>* cancel = nullptr;
		mutable bool cancelled = false;
	};

	int watch_transfer(const uint64_t, const uint64_t, const void* data)
	{
		const auto* const watch = static_cast<const transfer_watch*>(data);
		if (!(*watch->cancel)()) return 0;

		watch->cancelled = true;
		return 1;
	}

	class libmtp_device final : public mtp_device
	{
		LIBMTP_mtpdevice_t* _device;

		// What libmtp has kept of the calls that went wrong, which it keeps until asked to forget.
		std::vector<mtp_stack_entry> take_errors() const
		{
			std::vector<mtp_stack_entry> result;

			for (const auto* entry = LIBMTP_Get_Errorstack(_device); entry; entry = entry->next)
				result.push_back({static_cast<int>(entry->errornumber), entry->error_text ? entry->error_text : ""});

			LIBMTP_Clear_Errorstack(_device);
			return result;
		}

	public:
		explicit libmtp_device(LIBMTP_mtpdevice_t* device) : _device(device) {}
		libmtp_device(const libmtp_device&) = delete;
		libmtp_device& operator=(const libmtp_device&) = delete;

		~libmtp_device() override { LIBMTP_Release_Device(_device); }

		std::string friendly_name() override
		{
			auto result = take_text(LIBMTP_Get_Friendlyname(_device));
			LIBMTP_Clear_Errorstack(_device);
			return result;
		}

		std::string manufacturer() override { return take_text(LIBMTP_Get_Manufacturername(_device)); }

		std::string model() override { return take_text(LIBMTP_Get_Modelname(_device)); }

		std::string serial() override { return take_text(LIBMTP_Get_Serialnumber(_device)); }

		std::vector<mtp_storage> storages() override
		{
			// A device that gave no storage on opening is asked once more.
			if (!_device->storage) (void)LIBMTP_Get_Storage(_device, LIBMTP_STORAGE_SORTBY_NOTSORTED);

			std::vector<mtp_storage> result;

			for (const auto* storage = _device->storage; storage; storage = storage->next)
			{
				auto name = borrowed_text(storage->StorageDescription);
				if (name.empty()) name = borrowed_text(storage->VolumeIdentifier);
				result.push_back({storage->id, std::move(name)});
			}

			LIBMTP_Clear_Errorstack(_device);
			return result;
		}

		mtp_listing children(const uint32_t storage_id, const uint32_t folder_id) override
		{
			mtp_listing result;
			LIBMTP_Clear_Errorstack(_device);

			auto* file = LIBMTP_Get_Files_And_Folders(_device, storage_id, folder_id);
			const auto listed = file != nullptr;

			while (file)
			{
				auto* const next = file->next;
				result.objects.push_back({file->item_id, file->filename ? file->filename : "",
				                          file->filetype == LIBMTP_FILETYPE_FOLDER, file->filesize,
				                          static_cast<int64_t>(file->modificationdate)});
				LIBMTP_destroy_file_t(file);
				file = next;
			}

			// An empty folder and a folder that would not list both give nothing, and only the second leaves an error;
			// the errors of a folder that listed are of files libmtp passed over.
			const auto errors = take_errors();

			if (!listed && !errors.empty())
			{
				result.result.error = std::ranges::any_of(errors, is_transport_failure) ? mtp_error::lost
				                                                                        : mtp_error::refused;
				result.result.detail = errors.back().text;
			}

			return result;
		}

		mtp_result get_file(const uint32_t object_id, const std::string& path,
		                    const std::function<bool()>& cancel) override
		{
			const transfer_watch watch{&cancel};
			LIBMTP_Clear_Errorstack(_device);

			if (LIBMTP_Get_File_To_File(_device, object_id, path.c_str(), watch_transfer, &watch) == 0)
			{
				LIBMTP_Clear_Errorstack(_device);
				return {};
			}

			return classify_libmtp_failure(take_errors(), watch.cancelled);
		}
	};

	// libmtp says only that it could not open a device, on its standard error: the device's node says whether this user
	// may open it at all, and the rest - an interface another program holds, a phone that does not answer - is one
	// answer.
	mtp_open_failure why_not_open(const mtp_location& where)
	{
		const auto node = std::format("/dev/bus/usb/{:03}/{:03}", where.bus, where.device);
		const auto accessible = ::access(node.c_str(), R_OK | W_OK) == 0;
		const auto error = errno;

		core::log(__FUNCTION__,
		          std::format("libmtp could not open {}: {}", node,
		                      accessible ? "it reports why on its standard error" : std::strerror(error)));

		if (accessible) return mtp_open_failure::busy;
		return error == ENOENT ? mtp_open_failure::gone : mtp_open_failure::denied;
	}

	class libmtp_backend final : public mtp_backend
	{
		std::mutex _detecting;

	public:
		libmtp_backend()
		{
			// Never again: libmtp builds its tables in this call.
			static std::once_flag started;
			std::call_once(started, LIBMTP_Init);
		}

		std::vector<mtp_raw_device> detect() override
		{
			// libmtp starts its USB context on first use, without a lock of its own.
			const std::scoped_lock lock(_detecting);

			LIBMTP_raw_device_t* detected = nullptr;
			auto count = 0;
			const auto error = LIBMTP_Detect_Raw_Devices(&detected, &count);
			const std::unique_ptr<LIBMTP_raw_device_t, libmtp_free> owned(detected);

			std::vector<mtp_raw_device> result;

			if (error != LIBMTP_ERROR_NONE)
			{
				if (error != LIBMTP_ERROR_NO_DEVICE_ATTACHED)
					core::log(__FUNCTION__,
					          std::format("libmtp could not look for devices (error {})", static_cast<int>(error)));
				return result;
			}

			result.reserve(static_cast<size_t>(count));

			for (auto i = 0; i < count; ++i)
			{
				const auto& entry = detected[i].device_entry;
				result.push_back({entry.vendor_id,
				                  entry.product_id,
				                  {detected[i].bus_location, detected[i].devnum},
				                  borrowed_text(entry.vendor),
				                  borrowed_text(entry.product),
				                  entry.device_flags});
			}

			return result;
		}

		mtp_open_result open(const mtp_raw_device& raw) override
		{
			// The names in libmtp's entry are for display, and what it opens by is these.
			LIBMTP_raw_device_t device = {};
			device.device_entry.vendor_id = raw.vendor_id;
			device.device_entry.product_id = raw.product_id;
			device.device_entry.device_flags = raw.flags;
			device.bus_location = raw.location.bus;
			device.devnum = static_cast<uint8_t>(raw.location.device);

			if (auto* const opened = LIBMTP_Open_Raw_Device_Uncached(&device))
				return {std::make_unique<libmtp_device>(opened), mtp_open_failure::busy};

			return {nullptr, why_not_open(raw.location)};
		}
	};
}

mtp_result df::mtp::classify_libmtp_failure(const std::span<const mtp_stack_entry> stack,
                                            const bool cancelled_by_caller)
{
	mtp_result result;
	if (!stack.empty()) result.detail = stack.back().text;

	if (cancelled_by_caller)
	{
		result.error = mtp_error::cancelled;
		return result;
	}

	// libmtp reports a destination it could not create or write as a cancelled transfer or a file it could not create.
	const auto is_local = [](const mtp_stack_entry& entry)
	{
		return entry.number == LIBMTP_ERROR_CANCELLED || entry.text.contains("Could not create file");
	};

	if (std::ranges::any_of(stack, is_local)) result.error = mtp_error::local;
	else if (std::ranges::any_of(stack, is_transport_failure)) result.error = mtp_error::lost;
	else result.error = mtp_error::refused;

	return result;
}

std::shared_ptr<mtp_backend> df::mtp::make_libmtp_backend()
{
	return std::make_shared<libmtp_backend>();
}
