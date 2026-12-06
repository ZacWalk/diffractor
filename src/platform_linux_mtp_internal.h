// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the Linux backend's portable-device logic asks of a device - detect, open, name, list a folder, copy
// one object - as an interface, so a test drives listing, naming, walking and copying with a fake device and no USB,
// and libmtp is touched by one translation unit alone.

#pragma once

#include "platform_media_shell.h"

namespace df::mtp
{
	// The parent a storage's top-level objects have.
	constexpr uint32_t mtp_root_folder = 0xffffffffu;

	// Where a device sits on the USB bus: what tells two of one model apart before either is opened.
	struct mtp_location
	{
		uint32_t bus = 0;
		uint32_t device = 0;

		friend auto operator<=>(const mtp_location&, const mtp_location&) = default;
	};

	// A device as detection shows it, before it is opened.
	struct mtp_raw_device
	{
		uint16_t vendor_id = 0;
		uint16_t product_id = 0;
		mtp_location location;
		// The names libmtp's table gives the model; empty for one it does not know.
		std::string vendor;
		std::string product;
		// What the backend needs to open it again.
		uint32_t flags = 0;
	};

	// Why a device would not open. libmtp answers only that it did not, so the real backend tells these apart by what
	// the system says of the device's node. They run from the least to the most telling, and a call that tries several
	// devices reports the most telling it met.
	enum class mtp_open_failure
	{
		// Not there now.
		gone,
		// The device's node is not this user's to open.
		denied,
		// Another program holds it - on a desktop usually the file manager - or it did not answer, as a locked phone
		// does.
		busy,
	};

	struct mtp_storage
	{
		uint32_t id = 0;
		std::string name;
	};

	struct mtp_object
	{
		uint32_t id = 0;
		std::string name;
		bool is_folder = false;
		uint64_t size = 0;
		// Seconds since 1970 UTC, the device's own wall-clock time read in this machine's zone as libmtp reads it;
		// 0 where the device gave none.
		int64_t modified = 0;
	};

	// How a call to an open device ended, short of success.
	enum class mtp_error
	{
		none,
		// The caller asked for it to stop.
		cancelled,
		// The device would not give up what was asked for.
		refused,
		// The device went away or stopped answering, so nothing more can be asked of it.
		lost,
		// What the device gave could not be written here.
		local,
	};

	struct mtp_result
	{
		mtp_error error = mtp_error::none;
		// What the device or libmtp said, for the log and the message.
		std::string detail;

		bool ok() const { return error == mtp_error::none; }
	};

	struct mtp_listing
	{
		std::vector<mtp_object> objects;
		mtp_result result;
	};

	// One open device. Closed when destroyed, and used by one thread at a time.
	class mtp_device
	{
	public:
		virtual ~mtp_device() = default;

		// Each is empty where the device has no such property.
		virtual std::string friendly_name() = 0;
		virtual std::string manufacturer() = 0;
		virtual std::string model() = 0;
		virtual std::string serial() = 0;

		virtual std::vector<mtp_storage> storages() = 0;

		// The files and folders directly in a folder, or in a storage's top for mtp_root_folder.
		virtual mtp_listing children(uint32_t storage_id, uint32_t folder_id) = 0;

		// Copies one object into the file at `path`, which exists and is the caller's to overwrite. `cancel` is asked
		// as the data arrives, and answering true stops the copy.
		virtual mtp_result get_file(uint32_t object_id, const std::string& path,
		                            const std::function<bool()>& cancel) = 0;
	};

	struct mtp_open_result
	{
		std::unique_ptr<mtp_device> device;
		// Why there is no device.
		mtp_open_failure failure = mtp_open_failure::busy;
	};

	class mtp_backend
	{
	public:
		virtual ~mtp_backend() = default;

		virtual std::vector<mtp_raw_device> detect() = 0;
		virtual mtp_open_result open(const mtp_raw_device& raw) = 0;
	};

	// One entry of the error stack libmtp keeps for a device.
	struct mtp_stack_entry
	{
		int number = 0;
		std::string text;
	};

	// How a transfer libmtp reports failed ended, from the stack it left. libmtp reports a destination it could not
	// write as a cancelled transfer, so that is told from the caller's own cancel by `cancelled_by_caller`.
	mtp_result classify_libmtp_failure(std::span<const mtp_stack_entry> stack, bool cancelled_by_caller);

	// The libmtp-backed backend (platform_linux_mtp_libmtp.cpp), which starts libmtp once.
	std::shared_ptr<mtp_backend> make_libmtp_backend();

	// Test seam: the portable-device calls use this backend instead of libmtp. Null restores libmtp.
	void test_set_mtp_backend(std::shared_ptr<mtp_backend> backend);
}
