// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Linux portable-device calls over a fake device and no USB: listing and naming, ids that outlast the
// port, the top folders found and walked, copies staged and renamed into place with the device's dates, a file that
// fails among several, a device that goes, cancelling in a walk and in a copy, a device another program holds, and one
// device's access serialised; and, with no device attached, the real libmtp's answer.

#include "pch.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "platform_linux_mtp_internal.h"

#include <libmtp.h>

#include <sys/stat.h>

#include <atomic>
#include <future>
#include <thread>

using namespace std::literals;
using namespace df::mtp;

namespace
{
	namespace fs = std::filesystem;

	// 2024-05-01 10:00:00 UTC, and a day later.
	constexpr int64_t taken = 1'714'557'600;
	constexpr int64_t later = taken + 86'400;

	constexpr uint32_t internal_storage = 65537;
	constexpr uint32_t card_storage = 131073;

	// file_attributes_t's ticks: 100 ns since 1601 UTC.
	uint64_t ticks(const int64_t seconds)
	{
		return static_cast<uint64_t>(seconds + 11'644'473'600) * 10'000'000;
	}

	struct fake_object
	{
		mtp_object object;
		uint32_t storage = 0;
		uint32_t parent = mtp_root_folder;
		std::string content;
		// How reading it goes wrong, once the first of its bytes are written.
		mtp_error read_error = mtp_error::none;
	};

	fake_object make_folder(const uint32_t id, const uint32_t storage, const uint32_t parent,
	                        const std::string_view name)
	{
		return {{id, std::string(name), true, 0, 0}, storage, parent, {}, mtp_error::none};
	}

	fake_object make_file(const uint32_t id, const uint32_t storage, const uint32_t parent, const std::string_view name,
	                      const std::string_view content, const int64_t modified = taken)
	{
		return {{id, std::string(name), false, content.size(), modified},
		        storage,
		        parent,
		        std::string(content),
		        mtp_error::none};
	}

	struct fake_phone
	{
		mtp_raw_device raw;
		std::string friendly_name;
		std::string manufacturer;
		std::string model;
		std::string serial;
		std::vector<mtp_storage> storages;
		std::vector<fake_object> objects;
		// Set when the phone will not open, and why.
		std::optional<mtp_open_failure> will_not_open;
	};

	// A phone with an internal storage and a card: the camera's folders, a pictures folder, and folders that are not
	// for an import to walk.
	fake_phone make_pixel()
	{
		fake_phone phone;
		phone.raw = {0x18d1, 0x4ee1, {1, 4}, "Google Inc (for LG Electronics/Samsung)", "Nexus/Pixel (MTP)", 0};
		phone.friendly_name = "Pixel 7";
		phone.manufacturer = "Google";
		phone.model = "Pixel 7";
		phone.serial = "2A1B3C4D5E";
		phone.storages = {{internal_storage, "Internal shared storage"}, {card_storage, "SD card"}};
		phone.objects = {
			make_folder(1, internal_storage, mtp_root_folder, "DCIM"),
			make_folder(2, internal_storage, 1, "Camera"),
			make_file(3, internal_storage, 2, "IMG_0001.jpg", "first photo", taken),
			make_file(4, internal_storage, 2, "IMG_0002.jpg", "second photo", later),
			make_file(5, internal_storage, 2, "VID_0003.mp4", "a video", 0),
			make_folder(6, internal_storage, 1, ".thumbnails"),
			make_file(7, internal_storage, 6, "1234.jpg", "thumb"),
			make_folder(8, internal_storage, mtp_root_folder, "Pictures"),
			make_folder(9, internal_storage, 8, "Screenshots"),
			make_file(10, internal_storage, 9, "shot.png", "screen"),
			make_file(11, internal_storage, 9, "", "nameless"),
			make_folder(12, internal_storage, mtp_root_folder, "Download"),
			make_file(13, internal_storage, 12, "invoice.pdf", "invoice"),
			make_folder(14, internal_storage, mtp_root_folder, "Android"),
			make_folder(15, internal_storage, 14, "data"),
			make_file(16, internal_storage, 15, "secret.bin", "secret"),
			make_file(17, internal_storage, mtp_root_folder, "notes.txt", "notes"),
			make_folder(20, card_storage, mtp_root_folder, "dcim"),
			make_folder(21, card_storage, 20, "100CANON"),
			make_file(22, card_storage, 21, "IMG_9000.jpg", "card photo"),
			make_folder(23, card_storage, mtp_root_folder, "Movies"),
			make_file(24, card_storage, 23, "clip.mp4", "clip"),
		};
		return phone;
	}

	const std::string pixel_id = "mtp:18d1:4ee1:2A1B3C4D5E";

	class fake_backend;

	class fake_device final : public mtp_device
	{
		fake_backend& _backend;
		fake_phone& _phone;

		const fake_object* find(uint32_t id) const;

	public:
		fake_device(fake_backend& backend, fake_phone& phone) : _backend(backend), _phone(phone) {}

		~fake_device() override;

		std::string friendly_name() override { return _phone.friendly_name; }

		std::string manufacturer() override { return _phone.manufacturer; }

		std::string model() override { return _phone.model; }

		std::string serial() override { return _phone.serial; }

		std::vector<mtp_storage> storages() override { return _phone.storages; }

		mtp_listing children(uint32_t storage_id, uint32_t folder_id) override;

		mtp_result get_file(uint32_t object_id, const std::string& path, const std::function<bool()>& cancel) override;
	};

	class fake_backend final : public mtp_backend
	{
	public:
		std::vector<fake_phone> phones;

		// Run as a device opens, once a transfer has begun, and after each folder listing with the count so far, for a
		// test to hold, cancel or disturb them; and what decides whether a listing fails, by its count, storage and
		// folder.
		std::function<void()> while_opening;
		std::function<void(const fake_object&)> during_transfer;
		std::function<void(size_t)> after_listing;
		std::function<mtp_result(size_t, uint32_t, uint32_t)> listing_failure;

		// What the devices were asked.
		std::mutex mutex;
		std::vector<std::pair<uint32_t, uint32_t>> listings;
		std::vector<std::string> stages;
		std::vector<char> stages_existed;
		int opens = 0;
		int most_open_at_once = 0;
		std::map<mtp_location, int> open_now;

		std::vector<mtp_raw_device> detect() override
		{
			std::vector<mtp_raw_device> result;
			result.reserve(phones.size());
			for (const auto& phone : phones) result.push_back(phone.raw);
			return result;
		}

		mtp_open_result open(const mtp_raw_device& raw) override
		{
			fake_phone* found = nullptr;

			for (auto& phone : phones)
				if (phone.raw.location == raw.location) found = &phone;

			if (!found) return {nullptr, mtp_open_failure::gone};
			if (found->will_not_open) return {nullptr, *found->will_not_open};

			{
				const std::scoped_lock lock(mutex);
				++opens;
				most_open_at_once = std::max(most_open_at_once, ++open_now[raw.location]);
			}

			if (while_opening) while_opening();
			return {std::make_unique<fake_device>(*this, *found), mtp_open_failure::busy};
		}

		void closed(const mtp_location where)
		{
			const std::scoped_lock lock(mutex);
			--open_now[where];
		}

		int open_devices()
		{
			const std::scoped_lock lock(mutex);
			auto total = 0;
			for (const auto& entry : open_now) total += entry.second;
			return total;
		}
	};

	fake_device::~fake_device()
	{
		_backend.closed(_phone.raw.location);
	}

	const fake_object* fake_device::find(const uint32_t id) const
	{
		for (const auto& candidate : _phone.objects)
			if (candidate.object.id == id) return &candidate;

		return nullptr;
	}

	mtp_listing fake_device::children(const uint32_t storage_id, const uint32_t folder_id)
	{
		mtp_listing result;
		size_t count = 0;

		{
			const std::scoped_lock lock(_backend.mutex);
			_backend.listings.emplace_back(storage_id, folder_id);
			count = _backend.listings.size();
		}

		if (_backend.listing_failure) result.result = _backend.listing_failure(count, storage_id, folder_id);

		if (result.result.ok())
		{
			for (const auto& candidate : _phone.objects)
				if (candidate.storage == storage_id && candidate.parent == folder_id)
					result.objects.push_back(candidate.object);
		}

		if (_backend.after_listing) _backend.after_listing(count);
		return result;
	}

	mtp_result fake_device::get_file(const uint32_t object_id, const std::string& path,
	                                 const std::function<bool()>& cancel)
	{
		{
			const std::scoped_lock lock(_backend.mutex);
			_backend.stages.push_back(path);
			_backend.stages_existed.push_back(fs::exists(path) ? 1 : 0);
		}

		const auto* const object = find(object_id);
		if (!object || object->object.is_folder) return {mtp_error::refused, "Error 2009: Invalid ObjectHandle"};

		// As libmtp does: write into the file the caller made, a piece at a time, asking as it goes.
		std::ofstream out(path, std::ios::binary | std::ios::trunc);

		for (size_t at = 0; at < object->content.size(); at += 4)
		{
			if (cancel()) return {mtp_error::cancelled, "Cancelled transfer"};

			const auto piece = std::min<size_t>(4, object->content.size() - at);
			out.write(object->content.data() + at, static_cast<std::streamsize>(piece));
			out.flush();

			if (at == 0 && _backend.during_transfer) _backend.during_transfer(*object);

			if (object->read_error == mtp_error::refused) return {mtp_error::refused, "Error 200f: Access Denied"};
			if (object->read_error == mtp_error::lost) return {mtp_error::lost, "Error 02ff: PTP I/O error"};
			if (object->read_error == mtp_error::local) return {mtp_error::local, "Cancelled transfer"};
		}

		return {};
	}

	// The fake in place of libmtp for a test, and libmtp put back after it.
	class backend_guard
	{
	public:
		explicit backend_guard(const std::shared_ptr<fake_backend>& backend) { test_set_mtp_backend(backend); }

		backend_guard(const backend_guard&) = delete;
		backend_guard& operator=(const backend_guard&) = delete;

		~backend_guard() { test_set_mtp_backend(nullptr); }
	};

	std::shared_ptr<fake_backend> backend_with(std::vector<fake_phone> phones)
	{
		auto result = std::make_shared<fake_backend>();
		result->phones = std::move(phones);
		return result;
	}

	const std::vector<std::string_view> camera_folders = {"DCIM", "Pictures", "Movies"};

	const df::portable_file_t* file_named(const std::vector<df::portable_file_t>& files, const std::string_view name)
	{
		const auto found = std::ranges::find_if(files, [name](const auto& f) { return f.name == name; });
		return found == files.end() ? nullptr : &*found;
	}

	// The ids of the files, in order of id and joined by ",".
	std::string ids_of(const std::vector<df::portable_file_t>& files)
	{
		std::vector<int> ids;
		ids.reserve(files.size());
		for (const auto& file : files) ids.push_back(std::stoi(file.id));
		std::ranges::sort(ids);

		std::string result;
		for (const auto id : ids) result += (result.empty() ? "" : ",") + std::to_string(id);
		return result;
	}

	std::string joined(const std::vector<size_t>& numbers)
	{
		std::string result;
		for (const auto number : numbers) result += (result.empty() ? "" : ",") + std::to_string(number);
		return result;
	}

	// The names in a folder, sorted and joined by "|".
	std::string names_in(const core::folder_path folder)
	{
		std::vector<std::string> names;
		std::error_code error;

		for (const auto& entry : fs::directory_iterator(std::string(folder.text()), error))
			names.push_back(entry.path().filename().string());

		std::ranges::sort(names);

		std::string result;
		for (const auto& name : names) result += (result.empty() ? "" : "|") + name;
		return result;
	}

	unsigned mode_of(const core::file_path path)
	{
		struct stat info = {};
		return ::stat(path.str().c_str(), &info) == 0 ? (info.st_mode & 07777) : 0;
	}

	bool says(const std::string& message, const std::string_view text)
	{
		return message.contains(text);
	}

	// A copy begun on a thread of its own that stays part-way through its first file, and so holds the device, until
	// it is released.
	class held_copy
	{
		std::promise<void> _started;
		std::promise<void> _release;
		std::thread _thread;
		bool _released = false;

	public:
		df::portable_copy_result result;

		held_copy(const std::shared_ptr<fake_backend>& fake, const core::file_path destination)
		{
			const auto release = _release.get_future().share();

			fake->during_transfer = [this, release](const fake_object&)
			{
				_started.set_value();
				release.wait();
			};

			_thread = std::thread([this, destination]
			{ result = df::copy_from_portable_device(pixel_id, {{"3", destination, 0, 0}}, {}); });
		}

		held_copy(const held_copy&) = delete;
		held_copy& operator=(const held_copy&) = delete;

		~held_copy() { finish(); }

		bool has_the_device() { return _started.get_future().wait_for(10s) == std::future_status::ready; }

		// Lets the copy go on and waits for it to end.
		void finish()
		{
			if (!_released) _release.set_value();
			_released = true;
			if (_thread.joinable()) _thread.join();
		}
	};

	void should_list_devices_by_friendly_name_or_maker_and_model()
	{
		auto samsung = make_pixel();
		samsung.raw = {0x04e8, 0x6860, {1, 5}, "Samsung", "Galaxy models (MTP)", 0};
		samsung.friendly_name.clear();
		samsung.manufacturer = "Samsung";
		samsung.model = "Galaxy S21";
		samsung.serial = "S1";

		auto named_for_its_maker = samsung;
		named_for_its_maker.raw.location = {1, 6};
		named_for_its_maker.model = "samsung Galaxy Tab";
		named_for_its_maker.serial = "S2";

		auto unnamed = samsung;
		unnamed.raw = {0x1234, 0x5678, {1, 7}, "Acme", "Camera X", 0};
		unnamed.manufacturer.clear();
		unnamed.model.clear();
		unnamed.serial = "S3";

		const auto fake = backend_with({make_pixel(), samsung, named_for_its_maker, unnamed});
		const backend_guard guard(fake);

		const auto devices = df::portable_devices();
		assert_equal(4, static_cast<int>(devices.size()), "every device libmtp detects is listed");
		if (devices.size() != 4) return;

		assert_equal_strict("Pixel 7", devices[0].name, "a device is named", "by its friendly name");
		assert_equal_strict("Samsung Galaxy S21", devices[1].name, "with none", "by its maker and model");
		assert_equal_strict("samsung Galaxy Tab", devices[2].name, "a model that begins with its maker",
		                    "is not given it twice");
		assert_equal_strict("Acme Camera X", devices[3].name, "a device that says nothing of itself",
		                    "by what libmtp knows of the model");
		assert_equal(4, fake->opens, "each device was opened to be asked");
		assert_equal(0, fake->open_devices(), "and each was closed again");

		for (const auto& device : devices)
			assert_equal_strict("", device.unavailable, device.name, "opened, so it is not unavailable");
	}

	void should_give_a_device_one_id_whichever_port_it_is_in()
	{
		const auto fake = backend_with({make_pixel()});
		const backend_guard guard(fake);

		const auto first = df::portable_devices();
		fake->phones[0].raw.location = {3, 19};
		const auto second = df::portable_devices();

		assert_equal(1, static_cast<int>(first.size()), "one device is listed");
		assert_equal(1, static_cast<int>(second.size()), "and again, once it is in another port");
		if (first.size() != 1 || second.size() != 1) return;

		assert_equal_strict(pixel_id, first[0].id, "the id", "is its USB ids and serial number");
		assert_equal_strict(first[0].id, second[0].id, "the id", "is the same in another port");

		// The serial number is the rest of the id, whatever is in it.
		fake->phones[0].serial = "AB:CD@1.2";
		const auto odd = df::portable_devices();
		assert_equal(1, static_cast<int>(odd.size()), "a device with an odd serial number is listed");
		if (odd.size() != 1) return;

		assert_equal_strict("mtp:18d1:4ee1:AB:CD@1.2", odd[0].id, "its id", "carries the serial number whole");
		assert_equal(false, df::portable_device_files(odd[0].id, camera_folders, {}).empty(), "and reaches it");
	}

	void should_tell_devices_with_no_serial_number_by_where_they_are()
	{
		auto none = make_pixel();
		none.serial.clear();

		auto zeros = none;
		zeros.raw.location = {1, 9};
		zeros.serial = "0000000000000000";

		// Two of one model that report one serial number.
		auto twin = make_pixel();
		twin.raw.location = {2, 3};
		auto clone = twin;
		clone.raw.location = {2, 4};
		clone.storages = {{internal_storage, "Clone"}};
		clone.objects = {make_folder(1, internal_storage, mtp_root_folder, "DCIM"),
		                 make_file(2, internal_storage, 1, "CLONE.jpg", "clone")};

		const auto fake = backend_with({none, zeros, twin, clone});
		const backend_guard guard(fake);

		const auto devices = df::portable_devices();
		assert_equal(4, static_cast<int>(devices.size()), "all four are listed");
		if (devices.size() != 4) return;

		assert_equal_strict("mtp:18d1:4ee1@1.4", devices[0].id, "a device with no serial number",
		                    "is named by its place");
		assert_equal_strict("mtp:18d1:4ee1@1.9", devices[1].id, "a run of zeros", "is no serial number either");
		assert_equal_strict(pixel_id, devices[2].id, "the first to report a serial number", "is named by it");
		assert_equal_strict("mtp:18d1:4ee1@2.4", devices[3].id, "the second to report the same",
		                    "is told apart by its place");

		const auto files = df::portable_device_files(devices[3].id, camera_folders, {});
		assert_equal(1, static_cast<int>(files.size()), "a place names one device");
		if (files.size() == 1)
			assert_equal_strict("CLONE.jpg", files[0].name, "and it is that device", "whose file this is");
	}

	void should_find_only_the_device_an_id_names()
	{
		auto second = make_pixel();
		second.raw.location = {1, 5};
		second.serial = "SECOND";
		second.storages = {{internal_storage, "Phone"}};
		second.objects = {make_folder(1, internal_storage, mtp_root_folder, "DCIM"),
		                  make_file(2, internal_storage, 1, "SECOND.jpg", "two")};

		const auto fake = backend_with({make_pixel(), second});
		const backend_guard guard(fake);

		const auto of_second = df::portable_device_files("mtp:18d1:4ee1:SECOND", camera_folders, {});
		assert_equal(1, static_cast<int>(of_second.size()), "a serial number finds its own device");
		if (of_second.size() == 1)
			assert_equal_strict("Phone/DCIM", of_second[0].folder, "its files", "are the second's");
		assert_equal(2, fake->opens, "the first of the model was opened to see whose it was, and the second kept");
		assert_equal(0, fake->open_devices(), "and both were closed");

		assert_equal(7, static_cast<int>(df::portable_device_files(pixel_id, camera_folders, {}).size()),
		             "another serial number finds the first");

		const auto opens = fake->opens;
		assert_equal(1, static_cast<int>(df::portable_device_files("mtp:18d1:4ee1@1.5", camera_folders, {}).size()),
		             "a place finds what is there");
		assert_equal(opens + 1, fake->opens, "and opens nothing else");

		assert_equal(true, df::portable_device_files("mtp:18d1:4ee1:NOBODY", camera_folders, {}).empty(),
		             "a serial number no device has finds none");
		assert_equal(true, df::portable_device_files("mtp:18d1:4ee1@7.7", camera_folders, {}).empty(),
		             "nor does a place with nothing in it");

		// What is no id of ours is not looked for, and no device is opened for it.
		const auto before = fake->opens;

		for (const auto id : {""sv, "mtp:"sv, "mtp:18d1"sv, "mtp:18d1:4ee1"sv, "mtp:18d1:4ee1:"sv, "mtp:zzzz:4ee1:S"sv,
		                      "mtp:18d1:4ee1@x.y"sv, "mtp:18d1:4ee1@1"sv, "mtp:18d1:4ee1@1."sv, "mtp:18d1:4ee1@.1"sv,
		                      "18d1:4ee1:2A1B3C4D5E"sv, "not-a-device"sv})
		{
			assert_equal(true, df::portable_device_files(id, camera_folders, {}).empty(), "an id that is not ours", id);
			assert_equal(true,
			             df::copy_from_portable_device(id, {{"3", core::file_path("/nowhere/a.jpg"), 0, 0}}, {})
			                 .stopped.failed(),
			             "copies nothing", id);
		}

		assert_equal(before, fake->opens, "no device is opened for an id that is not ours");
	}

	void should_walk_the_top_folders_of_every_storage()
	{
		const auto fake = backend_with({make_pixel()});
		const backend_guard guard(fake);

		const auto files = df::portable_device_files(pixel_id, camera_folders, {});
		assert_equal_strict("3,4,5,7,10,22,24", ids_of(files), "the files at any depth",
		                    "under the folders named, in each storage");
		assert_equal(10, static_cast<int>(fake->listings.size()), "and the folders left alone are not read");

		for (const auto& listing : fake->listings)
			assert_equal(true, listing.second != 12 && listing.second != 14 && listing.second != 15,
			             "Download and Android are not walked");

		const auto* const first = file_named(files, "IMG_0001.jpg");
		const auto* const second = file_named(files, "IMG_0002.jpg");
		const auto* const video = file_named(files, "VID_0003.mp4");
		const auto* const thumb = file_named(files, "1234.jpg");
		const auto* const shot = file_named(files, "shot.png");
		const auto* const card = file_named(files, "IMG_9000.jpg");
		const auto* const clip = file_named(files, "clip.mp4");

		if (!first || !second || !video || !thumb || !shot || !card || !clip)
		{
			assert_equal(true, false, "every file is found");
			return;
		}

		assert_equal_strict("Internal shared storage/DCIM/Camera", first->folder, "a file's folder",
		                    "is from its storage down");
		assert_equal_strict("Internal shared storage/DCIM/.thumbnails", thumb->folder, "its folder",
		                    "has what the device calls it");
		assert_equal_strict("Internal shared storage/Pictures/Screenshots", shot->folder, "another", "at any depth");
		assert_equal_strict("SD card/dcim/100CANON", card->folder, "the card's",
		                    "spells the top folder as the card does");
		assert_equal_strict("SD card/Movies", clip->folder, "a file", "straight under a top folder");
		assert_equal_strict("3", first->id, "its id", "is the device's own");
		assert_equal(11, static_cast<int>(first->size.to_int64()), "its size is the device's");
		assert_equal(ticks(taken), first->modified, "its date", "is in the units file attributes carry");
		assert_equal(ticks(later), second->modified, "another's");
		assert_equal(uint64_t{0}, video->modified, "a date the device did not give", "stays none");
		assert_equal(uint64_t{0}, first->created, "libmtp gives no creation date", "so it is none");
		assert_equal(0, fake->open_devices(), "the device is closed again");

		// The top folders are found at the top of a storage, whatever the case of what is asked for.
		assert_equal_strict("3,4,5,7,22", ids_of(df::portable_device_files(pixel_id, {"dcim"sv}, {})),
		                    "a lower-case name", "finds both cases");
		assert_equal(true, df::portable_device_files(pixel_id, {"Camera"sv}, {}).empty(),
		             "a folder that is not at the top of a storage is not found");
		assert_equal(true, df::portable_device_files(pixel_id, {}, {}).empty(), "no folders asked for lists none");
	}

	void should_keep_a_name_with_a_separator_as_one_step_of_a_path()
	{
		auto phone = make_pixel();
		phone.storages = {{1, "Card/1"}, {2, ""}};
		phone.objects = {make_folder(1, 1, mtp_root_folder, "DCIM"), make_folder(2, 1, 1, "a\\b"),
		                 make_file(3, 1, 2, "p.jpg", "p"), make_folder(4, 2, mtp_root_folder, "DCIM"),
		                 make_file(5, 2, 4, "q.jpg", "q")};

		const auto fake = backend_with({phone});
		const backend_guard guard(fake);

		const auto files = df::portable_device_files(pixel_id, {"DCIM"sv}, {});
		const auto* const p = file_named(files, "p.jpg");
		const auto* const q = file_named(files, "q.jpg");

		assert_equal(true, p != nullptr && q != nullptr, "both files are found");
		if (!p || !q) return;

		assert_equal_strict("Card_1/DCIM/a_b", p->folder, "a separator in a name", "does not make it two steps");
		assert_equal_strict("Storage/DCIM", q->folder, "a storage with no name", "is called Storage");
	}

	void should_stop_a_walk_when_cancelled()
	{
		const auto fake = backend_with({make_pixel()});
		const backend_guard guard(fake);

		std::atomic_bool cancel{false};
		const core::cancel_token token(cancel);

		// The third folder read is the card's Movies, and the fourth, which cancels, its dcim: what was listed stays.
		fake->after_listing = [&cancel](const size_t count)
		{
			if (count == 4) cancel = true;
		};

		const auto files = df::portable_device_files(pixel_id, camera_folders, token);
		assert_equal(4, static_cast<int>(fake->listings.size()), "no folder is read once cancelled");
		assert_equal(1, static_cast<int>(files.size()), "what was found before stays");
		if (files.size() == 1) assert_equal_strict("clip.mp4", files[0].name, "that is", "the file of the folder read");

		cancel = false;
		fake->listings.clear();
		fake->after_listing = [&cancel](const size_t count)
		{
			if (count == 1) cancel = true;
		};

		assert_equal(true, df::portable_device_files(pixel_id, camera_folders, token).empty(),
		             "cancelled while the top folders are looked for, nothing is listed");
		assert_equal(1, static_cast<int>(fake->listings.size()), "and the walk goes no further");
		assert_equal(0, fake->open_devices(), "the device is closed again");
	}

	void should_skip_a_folder_the_device_will_not_list_and_stop_at_a_device_that_is_gone()
	{
		const auto fake = backend_with({make_pixel()});
		const backend_guard guard(fake);

		// The camera folder is one the device will not list.
		fake->listing_failure = [](const size_t, const uint32_t, const uint32_t folder)
		{
			return folder == 2 ? mtp_result{mtp_error::refused, "Error 200f: Access Denied"} : mtp_result{};
		};

		assert_equal_strict("7,10,22,24", ids_of(df::portable_device_files(pixel_id, camera_folders, {})),
		                    "a folder the device will not list", "is passed over, and the rest walked");
		assert_equal(10, static_cast<int>(fake->listings.size()), "every folder was still asked for");

		// A device that goes ends the walk, with what was found before it.
		fake->listings.clear();
		fake->listing_failure = [](const size_t count, const uint32_t, const uint32_t)
		{
			return count == 5 ? mtp_result{mtp_error::lost, "Error 02ff: PTP I/O error"} : mtp_result{};
		};

		assert_equal_strict("24", ids_of(df::portable_device_files(pixel_id, camera_folders, {})),
		                    "a device that has gone", "leaves what was found before");
		assert_equal(5, static_cast<int>(fake->listings.size()), "and is asked for no more folders");
		assert_equal(0, fake->open_devices(), "the device is closed again");
	}

	void should_copy_through_a_staged_name_and_rename_it_into_place()
	{
		const auto fake = backend_with({make_pixel()});
		const backend_guard guard(fake);

		const auto folder = test_temps.next_folder("mtp");
		const auto first = folder.combine("Camera").combine_file("IMG_0001.jpg");
		const auto second = folder.combine("Camera").combine_file("IMG_0002.jpg");
		const auto third = folder.combine("Video").combine_file("VID_0003.mp4");

		const std::vector<df::portable_copy_t> copies = {
			{"3", first, ticks(taken), 0},
			{"4", second, 0, ticks(later)},
			{"5", third, 0, 0},
		};

		std::vector<size_t> heard;
		const auto copied = df::copy_from_portable_device(pixel_id, copies, {},
		                                                  [&heard](const size_t tried) { heard.push_back(tried); });

		assert_equal(true, copied.stopped.success(), "the copy runs to its end");
		assert_equal(3, static_cast<int>(copied.copied.size()), "and copies all three");
		assert_equal(true, copied.unreadable.empty(), "none unread");
		assert_equal_strict("1,2,3", joined(heard), "progress", "counts the files tried, after each");
		if (copied.copied.size() != 3) return;

		assert_equal(true, copied.copied[0] == first && copied.copied[1] == second && copied.copied[2] == third,
		             "the copies are in the order asked for");
		assert_equal_strict("first photo", read_test_file(first), "the bytes", "are the device's");
		assert_equal_strict("second photo", read_test_file(second), "the bytes", "are the device's");
		assert_equal_strict("a video", read_test_file(third), "the bytes", "are the device's");

		assert_equal(ticks(taken), platform::file_attributes(first).modified, "a copy has the device's modified date");
		assert_equal(ticks(later), platform::file_attributes(second).modified,
		             "and where the device gave a created date alone, that one");
		assert_equal(true, platform::file_age_seconds(third).value_or(1e9) < 60.0,
		             "and with neither it has the time of the copy");
		assert_equal(0u, mode_of(first) & 0111u, "a copy is not made executable");

		// Each was written under a name of its own beside its destination, found made, and renamed into place.
		assert_equal(3, static_cast<int>(fake->stages.size()), "each file went through one stage");
		if (fake->stages.size() != 3) return;

		for (size_t i = 0; i < 3; ++i)
		{
			const fs::path stage(fake->stages[i]);
			assert_equal_strict(std::string(copies[i].destination.folder().text()), stage.parent_path().string(),
			                    "the stage", "is beside its destination");
			assert_equal(true, stage.filename().string().starts_with(".diffractor-stage-"), "under a name of its own");
			assert_equal(true, fake->stages_existed[i] != 0, "libmtp found it made");
		}

		assert_equal_strict("IMG_0001.jpg|IMG_0002.jpg", names_in(folder.combine("Camera")), "no stage is left",
		                    "beside the first two");
		assert_equal_strict("VID_0003.mp4", names_in(folder.combine("Video")), "no stage is left", "beside the other");
		assert_equal(0, fake->open_devices(), "and the device is closed again");
	}

	void should_not_replace_a_destination_that_exists()
	{
		const auto fake = backend_with({make_pixel()});
		const backend_guard guard(fake);

		const auto folder = test_temps.next_folder("mtp");
		const auto existing = folder.combine_file("existing.jpg");
		const auto other = folder.combine_file("other.jpg");
		write_test_file(existing, "mine");

		const auto copied = df::copy_from_portable_device(pixel_id, {{"3", existing, 0, 0}, {"4", other, 0, 0}}, {});
		assert_equal(true, copied.stopped.code == platform::file_op_result_code::already_exists,
		             "a destination that exists stops the copy");
		assert_equal_strict("Could not create " + existing.str(), copied.stopped.error_message, "and says", "which");
		assert_equal(true, copied.copied.empty(), "nothing is said to be copied");
		assert_equal_strict("mine", read_test_file(existing), "what was there", "is kept");
		assert_equal(true, fake->stages.empty(), "and the device is not asked for the file");
		assert_equal_strict("existing.jpg", names_in(folder), "nothing else is made", "beside it");

		// One that appears while its file is on the way is not replaced either.
		const auto racer = folder.combine_file("racer.jpg");
		fake->during_transfer = [racer](const fake_object&)
		{
			write_test_file(racer, "racer");
		};

		const auto raced = df::copy_from_portable_device(pixel_id, {{"3", racer, 0, 0}}, {});
		assert_equal(true, raced.stopped.code == platform::file_op_result_code::already_exists,
		             "a destination made meanwhile stops the copy");
		assert_equal_strict("racer", read_test_file(racer), "what was made", "is kept");
		assert_equal_strict("existing.jpg|racer.jpg", names_in(folder), "and the stage", "is removed");
	}

	void should_pass_over_a_file_the_device_will_not_give_up()
	{
		auto phone = make_pixel();
		phone.objects[3].read_error = mtp_error::refused;
		const auto fake = backend_with({phone});
		const backend_guard guard(fake);

		const auto folder = test_temps.next_folder("mtp");
		const std::vector<df::portable_copy_t> copies = {
			{"3", folder.combine_file("a.jpg"), 0, 0},         {"4", folder.combine_file("refused.jpg"), 0, 0},
			{"5", folder.combine_file("c.jpg"), 0, 0},         {"abc", folder.combine_file("not-an-id.jpg"), 0, 0},
			{"999", folder.combine_file("missing.jpg"), 0, 0},
		};

		std::vector<size_t> heard;
		const auto copied = df::copy_from_portable_device(pixel_id, copies, {},
		                                                  [&heard](const size_t tried) { heard.push_back(tried); });

		assert_equal(true, copied.stopped.success(), "files that will not be read do not stop the copy");
		assert_equal(2, static_cast<int>(copied.copied.size()), "the rest are copied");
		assert_equal(3, static_cast<int>(copied.unreadable.size()), "and each that would not be read is reported");
		assert_equal_strict("1,2,3,4,5", joined(heard), "progress", "is heard after each, read or not");
		assert_equal_strict("a.jpg|c.jpg", names_in(folder), "nothing", "is left of the others");
		if (copied.unreadable.size() != 3) return;

		assert_equal(1, static_cast<int>(copied.unreadable[0].first), "the first is named by its index");
		assert_equal_strict("Could not read refused.jpg from the device (Error 200f: Access Denied)",
		                    copied.unreadable[0].second, "and says why", "as the device did");
		assert_equal(3, static_cast<int>(copied.unreadable[1].first), "an id that is no object's");
		assert_equal_strict("Could not read not-an-id.jpg from the device (it holds no such file)",
		                    copied.unreadable[1].second, "is unread", "too");
		assert_equal(4, static_cast<int>(copied.unreadable[2].first), "so is one the device does not know");
		assert_equal(true, says(copied.unreadable[2].second, "Invalid ObjectHandle"), "which says why");
	}

	void should_stop_a_copy_when_the_device_is_lost_or_a_file_cannot_be_written()
	{
		auto phone = make_pixel();
		phone.objects[3].read_error = mtp_error::lost;
		const auto fake = backend_with({phone});
		const backend_guard guard(fake);

		const auto folder = test_temps.next_folder("mtp");
		const std::vector<df::portable_copy_t> copies = {
			{"3", folder.combine_file("a.jpg"), 0, 0},
			{"4", folder.combine_file("b.jpg"), 0, 0},
			{"5", folder.combine_file("c.jpg"), 0, 0},
		};

		std::vector<size_t> heard;
		const auto lost = df::copy_from_portable_device(pixel_id, copies, {},
		                                                [&heard](const size_t tried) { heard.push_back(tried); });

		assert_equal(true, lost.stopped.failed(), "a device that is gone stops the copy");
		assert_equal_strict("The device was disconnected or stopped answering.", lost.stopped.error_message, "and says",
		                    "so");
		assert_equal(1, static_cast<int>(lost.copied.size()), "what was copied before stays");
		assert_equal(true, lost.unreadable.empty(), "and the file it was on is not one that would not be read");
		assert_equal_strict("1", joined(heard), "progress", "was heard only of the file copied");
		assert_equal(2, static_cast<int>(fake->stages.size()), "and no file after it is tried");
		assert_equal_strict("a.jpg", names_in(folder), "nothing is left", "of the file it was on");

		// A file that cannot be written here ends the copy too.
		fake->phones[0].objects[3].read_error = mtp_error::local;
		const auto other = test_temps.next_folder("mtp");
		const auto unwritten = other.combine_file("b.jpg");

		const auto local = df::copy_from_portable_device(pixel_id,
		                                                 {{"3", other.combine_file("a.jpg"), 0, 0},
		                                                  {"4", unwritten, 0, 0},
		                                                  {"5", other.combine_file("c.jpg"), 0, 0}},
		                                                 {});

		assert_equal(true, local.stopped.failed(), "a file that cannot be written stops the copy");
		assert_equal_strict("Could not write " + unwritten.str(), local.stopped.error_message, "and says", "which");
		assert_equal(1, static_cast<int>(local.copied.size()), "what was copied before stays");
		assert_equal_strict("a.jpg", names_in(other), "nothing is left", "of the one that failed");
	}

	void should_cancel_a_copy_and_leave_nothing_behind()
	{
		const auto fake = backend_with({make_pixel()});
		const backend_guard guard(fake);

		std::atomic_bool cancel{false};
		const core::cancel_token token(cancel);

		// The second file is cancelled once its first piece is written, as the user would.
		fake->during_transfer = [&cancel](const fake_object& object)
		{
			if (object.object.id == 4) cancel = true;
		};

		const auto folder = test_temps.next_folder("mtp");
		const std::vector<df::portable_copy_t> copies = {
			{"3", folder.combine_file("a.jpg"), 0, 0},
			{"4", folder.combine_file("b.jpg"), 0, 0},
			{"5", folder.combine_file("c.jpg"), 0, 0},
		};

		std::vector<size_t> heard;
		const auto copied = df::copy_from_portable_device(pixel_id, copies, token,
		                                                  [&heard](const size_t tried) { heard.push_back(tried); });

		assert_equal(true, copied.stopped.code == platform::file_op_result_code::cancelled, "a cancelled copy says so");
		assert_equal(1, static_cast<int>(copied.copied.size()), "the file before it was copied");
		assert_equal(true, copied.unreadable.empty(), "and none is said to be unread");
		assert_equal_strict("1", joined(heard), "progress", "was heard only of the file copied");
		assert_equal(2, static_cast<int>(fake->stages.size()), "none after it is tried");
		assert_equal_strict("a.jpg", names_in(folder), "what was part-way", "is gone, stage and all");

		// Cancelled before the first, nothing is asked of the device.
		fake->stages.clear();
		const auto empty = test_temps.next_folder("mtp");
		const auto none = df::copy_from_portable_device(pixel_id, {{"3", empty.combine_file("a.jpg"), 0, 0}}, token);

		assert_equal(true, none.stopped.code == platform::file_op_result_code::cancelled,
		             "a copy cancelled at the start says so");
		assert_equal(true, none.copied.empty() && fake->stages.empty(), "and copies nothing");
		assert_equal_strict("", names_in(empty), "and leaves nothing", "behind");
		assert_equal(0, fake->open_devices(), "the device is closed again");
	}

	void should_say_when_another_program_holds_a_device()
	{
		auto phone = make_pixel();
		phone.will_not_open = mtp_open_failure::busy;
		const auto fake = backend_with({phone});
		const backend_guard guard(fake);

		const auto devices = df::portable_devices();
		assert_equal(1, static_cast<int>(devices.size()), "a device that will not open is still listed");
		if (devices.size() != 1) return;

		assert_equal_strict("Google Inc (for LG Electronics/Samsung) Nexus/Pixel (MTP)", devices[0].name,
		                    "by what libmtp knows", "of the model");
		assert_equal_strict("mtp:18d1:4ee1@1.4", devices[0].id, "and by its place",
		                    "since its serial number is not known");

		const auto folder = test_temps.next_folder("mtp");
		const auto destination = folder.combine_file("a.jpg");
		const std::vector<df::portable_copy_t> copies = {{"3", destination, 0, 0}};

		assert_equal(true, df::portable_device_files(devices[0].id, camera_folders, {}).empty(), "it lists no files");

		const auto busy = df::copy_from_portable_device(devices[0].id, copies, {});
		assert_equal(true, busy.stopped.failed(), "and copies none");
		assert_equal(true,
		             says(busy.stopped.error_message, "in use by another program") &&
		                 says(busy.stopped.error_message, "file manager"),
		             "but says another program, such as the file manager, has it", busy.stopped.error_message);
		assert_equal(true, busy.copied.empty() && busy.unreadable.empty(), "nothing is said to be copied");
		assert_equal_strict("", names_in(folder), "and nothing is made", "for it");

		// A device the file manager takes between the listing and the copy says the same.
		fake->phones[0].will_not_open.reset();
		const auto listed = df::portable_devices();
		assert_equal(1, static_cast<int>(listed.size()), "a device that opens is listed");
		if (listed.size() != 1) return;

		assert_equal_strict(pixel_id, listed[0].id, "by its serial number", "now it is known");
		fake->phones[0].will_not_open = mtp_open_failure::busy;
		const auto taken_since = df::copy_from_portable_device(listed[0].id, copies, {});
		assert_equal(true, says(taken_since.stopped.error_message, "another program"), "taken since, it says so too");

		fake->phones[0].will_not_open = mtp_open_failure::denied;
		const auto denied = df::copy_from_portable_device(listed[0].id, copies, {});
		assert_equal(true, says(denied.stopped.error_message, "may not use it"),
		             "one this account may not use says that");

		fake->phones.clear();
		const auto gone = df::copy_from_portable_device(listed[0].id, copies, {});
		assert_equal(true, says(gone.stopped.error_message, "locked or disconnected"), "one that has gone says that");
	}

	void should_say_why_a_listed_device_cannot_be_read()
	{
		auto held = make_pixel();
		held.will_not_open = mtp_open_failure::busy;

		auto denied = make_pixel();
		denied.raw.location = {1, 5};
		denied.will_not_open = mtp_open_failure::denied;

		auto gone = make_pixel();
		gone.raw.location = {1, 6};
		gone.will_not_open = mtp_open_failure::gone;

		auto opens = make_pixel();
		opens.raw.location = {1, 7};
		opens.serial = "OPENS";

		const auto fake = backend_with({held, denied, gone, opens});
		const backend_guard guard(fake);

		const auto devices = df::portable_devices();
		assert_equal(4, static_cast<int>(devices.size()), "a device is listed whether it opened or not");
		if (devices.size() != 4) return;

		const auto& in_use = devices[0].unavailable;
		assert_equal(true,
		             says(in_use, "in use by another program, such as the file manager") &&
		                 says(in_use, "unmount it there, unlock the phone, and try again."),
		             "one another program holds says so, and what to do", in_use);
		assert_equal(true, says(devices[1].unavailable, "may not use it"), "one this account may not use says that",
		             devices[1].unavailable);
		assert_equal(true, says(devices[2].unavailable, "locked or disconnected"), "one that has gone says that",
		             devices[2].unavailable);
		assert_equal_strict("", devices[3].unavailable, "one that opened", "says nothing");

		// What a listing says of a device is what a copy from it says, so the application shows one sentence.
		const auto destination = test_temps.next_folder("mtp").combine_file("a.jpg");

		for (size_t i = 0; i < 3; ++i)
		{
			const auto copied = df::copy_from_portable_device(devices[i].id, {{"3", destination, 0, 0}}, {});
			assert_equal_strict(devices[i].unavailable, copied.stopped.error_message, "the sentence a listing gives",
			                    "is the one a copy gives");
		}

		assert_equal(false, platform::exists(destination), "and no file is made");
	}

	void should_answer_when_no_device_is_attached()
	{
		const auto fake = backend_with({});
		const backend_guard guard(fake);

		const auto none = df::portable_devices();
		assert_equal(true, none.empty(), "no device is listed");
		assert_equal(true, df::portable_device_files(pixel_id, camera_folders, {}).empty(), "none has files");

		const auto destination = test_temps.next_folder("mtp").combine_file("a.jpg");
		const auto copied = df::copy_from_portable_device(pixel_id, {{"3", destination, 0, 0}}, {});
		assert_equal(true, copied.stopped.failed() && says(copied.stopped.error_message, "locked or disconnected"),
		             "none is copied from, and the reason is said");
		assert_equal(false, platform::exists(destination), "and nothing is made");
		assert_equal(0, fake->opens, "no device is opened");
	}

	void should_serialise_access_to_one_device()
	{
		const auto fake = backend_with({make_pixel()});
		const backend_guard guard(fake);

		// Opening takes a while, so that a second call that did not wait would be opening as the first still is.
		fake->while_opening = []
		{
			std::this_thread::sleep_for(20ms);
		};

		const auto ask = []
		{
			for (auto i = 0; i < 4; ++i) (void)df::portable_device_files(pixel_id, camera_folders, {});
		};

		std::thread first(ask);
		std::thread second(ask);
		first.join();
		second.join();

		assert_equal(8, fake->opens, "every call opened the device");
		assert_equal(1, fake->most_open_at_once, "and never while another call had it open");
	}

	void should_list_a_device_a_copy_holds_without_waiting_for_it()
	{
		const auto fake = backend_with({make_pixel()});
		const backend_guard guard(fake);

		const auto destination = test_temps.next_folder("mtp").combine_file("held.jpg");
		held_copy copying(fake, destination);
		assert_equal(true, copying.has_the_device(), "a copy is part-way through its first file");

		const auto opens = fake->opens;
		auto listing = std::async(std::launch::async, [] { return df::portable_devices(); });
		const auto listed = listing.wait_for(10s) == std::future_status::ready;

		// Let the copy go before anything can fail, so that it is never left holding the device.
		copying.finish();
		assert_equal(true, listed, "a listing does not wait for a copy that holds a device");
		if (!listed) return;

		const auto devices = listing.get();
		assert_equal(1, static_cast<int>(devices.size()), "it lists the device");
		if (devices.size() == 1)
			assert_equal_strict("Pixel 7", devices[0].name, "by what the copy found", "of its name");
		if (devices.size() == 1) assert_equal_strict(pixel_id, devices[0].id, "and of its id", "which it keeps");
		if (devices.size() == 1)
			assert_equal_strict("", devices[0].unavailable, "a device a copy is reading", "is not unavailable");
		assert_equal(opens, fake->opens, "without opening it again");
		assert_equal(1, static_cast<int>(copying.result.copied.size()), "and the copy went on");
	}

	void should_stop_waiting_for_a_held_device_when_cancelled()
	{
		const auto fake = backend_with({make_pixel()});
		const backend_guard guard(fake);

		const auto destination = test_temps.next_folder("mtp").combine_file("held.jpg");
		held_copy copying(fake, destination);
		assert_equal(true, copying.has_the_device(), "a copy is part-way through its first file");

		std::atomic_bool cancel{false};
		const core::cancel_token token(cancel);
		auto waiting = std::async(std::launch::async,
		                          [&token] { return df::portable_device_files(pixel_id, camera_folders, token); });

		// Long enough for it to have reached the device, which it has to wait for.
		std::this_thread::sleep_for(150ms);
		const auto still_waiting = waiting.wait_for(0ms) == std::future_status::timeout;

		cancel = true;
		const auto stopped = waiting.wait_for(10s) == std::future_status::ready;

		copying.finish();
		assert_equal(true, still_waiting, "a second call waits for the device the first holds");
		assert_equal(true, stopped, "and stops waiting when cancelled");
		if (stopped) assert_equal(true, waiting.get().empty(), "and lists nothing");
		assert_equal(1, static_cast<int>(copying.result.copied.size()), "the copy that held the device went on");
	}

	void should_read_how_libmtp_reports_a_failed_transfer()
	{
		struct failure_case
		{
			std::string_view meaning;
			std::vector<mtp_stack_entry> stack;
			bool cancelled_by_caller;
			mtp_error expected;
		};

		// clang-format off
		const std::vector<failure_case> cases = {
			{"a transfer the caller cancelled",
			 {{LIBMTP_ERROR_CANCELLED, "LIBMTP_Get_File_From_File_Descriptor(): Cancelled transfer."}}, true,
			 mtp_error::cancelled},
			{"a transfer libmtp cancelled when the caller did not, which is a destination it could not write",
			 {{LIBMTP_ERROR_CANCELLED, "LIBMTP_Get_File_From_File_Descriptor(): Cancelled transfer."}}, false,
			 mtp_error::local},
			{"a file libmtp could not create",
			 {{LIBMTP_ERROR_GENERAL, "LIBMTP_Get_File_To_File(): Could not create file."}}, false, mtp_error::local},
			{"an input or output error of the transport",
			 {{LIBMTP_ERROR_PTP_LAYER, "PTP Layer error 02ff: Could not get file from device."},
			  {LIBMTP_ERROR_PTP_LAYER, "Error 02ff: PTP I/O error"}}, false, mtp_error::lost},
			{"a timeout of the transport",
			 {{LIBMTP_ERROR_PTP_LAYER, "PTP Layer error 02fa: Could not get file from device."}}, false,
			 mtp_error::lost},
			{"a device that is not there",
			 {{LIBMTP_ERROR_PTP_LAYER, "PTP Layer error 02f9: Could not get file from device."}}, false,
			 mtp_error::lost},
			{"a USB layer that failed", {{LIBMTP_ERROR_USB_LAYER, "usb"}}, false, mtp_error::lost},
			{"a refusal by the device, which would not give the file up",
			 {{LIBMTP_ERROR_PTP_LAYER, "PTP Layer error 200f: Could not get file from device."},
			  {LIBMTP_ERROR_PTP_LAYER, "Error 200f: Access Denied"}}, false, mtp_error::refused},
			{"an object libmtp has no information of",
			 {{LIBMTP_ERROR_GENERAL, "LIBMTP_Get_File_To_File_Descriptor(): Could not get object info."}}, false,
			 mtp_error::refused},
			{"a failure that left nothing to read", {}, false, mtp_error::refused},
		};
		// clang-format on

		for (const auto& failure : cases)
		{
			const auto result = classify_libmtp_failure(failure.stack, failure.cancelled_by_caller);
			assert_equal(static_cast<int>(failure.expected), static_cast<int>(result.error), failure.meaning,
			             "is read as");
			assert_equal_strict(failure.stack.empty() ? std::string() : failure.stack.back().text, result.detail,
			                    failure.meaning, "is described by what libmtp said last");
		}
	}

	// libmtp itself, started and asked to detect with no device attached: its answer is no devices and no error, and an
	// id of the right shape for a device that is not there reaches nothing.
	void should_answer_with_libmtp_when_no_device_is_attached()
	{
		test_set_mtp_backend(nullptr);

		const auto devices = df::portable_devices();
		std::set<std::string> ids;

		for (const auto& device : devices)
		{
			assert_equal(true, device.id.starts_with("mtp:"), "a device libmtp finds is named for its USB ids",
			             device.id);
			ids.insert(device.id);
		}

		assert_equal(devices.size(), ids.size(), "and each has an id of its own");

		const core::cancel_token token;
		constexpr auto absent = "mtp:ffff:ffff:no-such-device"sv;
		assert_equal(true, df::portable_device_files(absent, camera_folders, token).empty(),
		             "a device that is not there lists nothing");

		const auto destination = test_temps.next_folder("mtp").combine_file("never.jpg");
		const auto copied = df::copy_from_portable_device(absent, {{"3", destination, 0, 0}}, token);
		assert_equal(true, copied.stopped.failed(), "and copies nothing");
		assert_equal(true, copied.copied.empty() && copied.unreadable.empty(), "or says it did");
		assert_equal(false, platform::exists(destination), "and no file is made");
	}
}

void register_platform_linux_mtp_tests(view_state& /*state*/, test_registry& tests)
{
	tests.add("Should list devices by friendly name or maker and model",
	          should_list_devices_by_friendly_name_or_maker_and_model);
	tests.add("Should give a device one id whichever port it is in",
	          should_give_a_device_one_id_whichever_port_it_is_in);
	tests.add("Should tell devices with no serial number by where they are",
	          should_tell_devices_with_no_serial_number_by_where_they_are);
	tests.add("Should find only the device an id names", should_find_only_the_device_an_id_names);
	tests.add("Should walk the top folders of every storage", should_walk_the_top_folders_of_every_storage);
	tests.add("Should keep a name with a separator as one step of a path",
	          should_keep_a_name_with_a_separator_as_one_step_of_a_path);
	tests.add("Should stop a walk when cancelled", should_stop_a_walk_when_cancelled);
	tests.add("Should skip a folder the device will not list and stop at a device that is gone",
	          should_skip_a_folder_the_device_will_not_list_and_stop_at_a_device_that_is_gone);
	tests.add("Should copy through a staged name and rename it into place",
	          should_copy_through_a_staged_name_and_rename_it_into_place);
	tests.add("Should not replace a destination that exists", should_not_replace_a_destination_that_exists);
	tests.add("Should pass over a file the device will not give up",
	          should_pass_over_a_file_the_device_will_not_give_up);
	tests.add("Should stop a copy when the device is lost or a file cannot be written",
	          should_stop_a_copy_when_the_device_is_lost_or_a_file_cannot_be_written);
	tests.add("Should cancel a copy and leave nothing behind", should_cancel_a_copy_and_leave_nothing_behind);
	tests.add("Should say when another program holds a device", should_say_when_another_program_holds_a_device);
	tests.add("Should say why a listed device cannot be read", should_say_why_a_listed_device_cannot_be_read);
	tests.add("Should answer when no device is attached", should_answer_when_no_device_is_attached);
	tests.add("Should serialise access to one device", should_serialise_access_to_one_device);
	tests.add("Should list a device a copy holds without waiting for the copy",
	          should_list_a_device_a_copy_holds_without_waiting_for_it);
	tests.add("Should stop waiting for a held device when cancelled",
	          should_stop_waiting_for_a_held_device_when_cancelled);
	tests.add("Should read how libmtp reports a failed transfer", should_read_how_libmtp_reports_a_failed_transfer);
	tests.add("Should answer with libmtp when no device is attached",
	          should_answer_with_libmtp_when_no_device_is_attached);
}
