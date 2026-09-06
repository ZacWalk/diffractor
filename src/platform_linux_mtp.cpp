// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Phones and cameras a cable connects as MTP or PTP devices rather than as drives, listed, walked under their
// camera folders and copied from as the Windows backend's portable devices are. The logic is here, over the mtp_backend
// of platform_linux_mtp_internal.h that libmtp implements. A device is named by its USB ids and serial number; each
// call opens what it needs and lets it go, and this process lets one call hold a device at a time, since libmtp shares
// neither a device between threads nor its USB interface between handles.

#include "pch.h"
#include "platform_media_shell.h"
#include "platform_linux_mtp_internal.h"

#include <cerrno>
#include <condition_variable>

namespace
{
	using namespace df::mtp;

	struct listed_device
	{
		std::string id;
		std::string name;
		// The device's own serial number, where it has a real one.
		std::string serial;
	};

	// What this process holds of the devices. A call for a device that another call has open waits for it, and a
	// listing, which must not wait on a copy that may last minutes, asks the registry what it last saw of the device.
	class device_registry
	{
		std::mutex _mutex;
		std::condition_variable _released;
		std::set<mtp_location> _held;
		std::map<mtp_location, df::portable_device_t> _known;

		void release(const mtp_location where)
		{
			{
				const std::scoped_lock lock(_mutex);
				_held.erase(where);
			}

			_released.notify_all();
		}

	public:
		// A device held for one call, let go when this is.
		class claim
		{
			device_registry* _registry = nullptr;
			mtp_location _where;

			void let_go()
			{
				if (_registry) _registry->release(_where);
				_registry = nullptr;
			}

		public:
			claim() = default;
			claim(device_registry& registry, const mtp_location where) : _registry(&registry), _where(where) {}
			claim(const claim&) = delete;
			claim& operator=(const claim&) = delete;

			claim(claim&& other) noexcept : _registry(std::exchange(other._registry, nullptr)), _where(other._where) {}

			claim& operator=(claim&& other) noexcept
			{
				if (this != &other)
				{
					let_go();
					_registry = std::exchange(other._registry, nullptr);
					_where = other._where;
				}

				return *this;
			}

			~claim() { let_go(); }
		};

		// Waits while another call holds the device, and gives up when the token cancels.
		std::optional<claim> acquire(const mtp_location where, const core::cancel_token& token)
		{
			std::unique_lock lock(_mutex);

			while (_held.contains(where))
			{
				if (token.is_cancelled()) return {};
				_released.wait_for(lock, std::chrono::milliseconds(50));
			}

			_held.insert(where);
			return claim(*this, where);
		}

		std::optional<claim> try_acquire(const mtp_location where)
		{
			const std::scoped_lock lock(_mutex);
			if (!_held.insert(where).second) return {};
			return claim(*this, where);
		}

		void remember(const mtp_location where, df::portable_device_t device)
		{
			const std::scoped_lock lock(_mutex);
			_known.insert_or_assign(where, std::move(device));
		}

		std::optional<df::portable_device_t> recall(const mtp_location where)
		{
			const std::scoped_lock lock(_mutex);
			const auto found = _known.find(where);
			if (found == _known.end()) return {};
			return found->second;
		}
	};

	device_registry& registry()
	{
		// Never destroyed: a worker still holding a device when the process ends must find it standing.
		static auto* const instance = new device_registry;
		return *instance;
	}

	constexpr std::string_view id_prefix = "mtp:";

	// What an id names: the model by its USB ids and the one device by its serial number or, where it has none, the
	// place it is plugged in.
	struct device_key
	{
		uint16_t vendor_id = 0;
		uint16_t product_id = 0;
		std::string serial;
		mtp_location location;

		bool matches(const mtp_raw_device& raw) const
		{
			return raw.vendor_id == vendor_id && raw.product_id == product_id &&
			       (!serial.empty() || raw.location == location);
		}
	};

	std::string make_id(const mtp_raw_device& raw, const std::string_view serial)
	{
		if (!serial.empty()) return std::format("mtp:{:04x}:{:04x}:{}", raw.vendor_id, raw.product_id, serial);

		return std::format("mtp:{:04x}:{:04x}@{}.{}", raw.vendor_id, raw.product_id, raw.location.bus,
		                   raw.location.device);
	}

	bool take_number(const std::string_view text, uint32_t& value)
	{
		const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
		return !text.empty() && error == std::errc{} && end == text.data() + text.size();
	}

	// Four hexadecimal digits, which a USB id always is.
	bool take_usb_id(std::string_view& text, uint16_t& value)
	{
		if (text.size() < 4) return false;

		const auto [end, error] = std::from_chars(text.data(), text.data() + 4, value, 16);
		if (error != std::errc{} || end != text.data() + 4) return false;

		text.remove_prefix(4);
		return true;
	}

	std::optional<device_key> parse_id(std::string_view id)
	{
		if (!id.starts_with(id_prefix)) return {};
		id.remove_prefix(id_prefix.size());

		device_key key;
		if (!take_usb_id(id, key.vendor_id) || id.empty() || id.front() != ':') return {};
		id.remove_prefix(1);
		if (!take_usb_id(id, key.product_id) || id.empty()) return {};

		if (id.front() == ':')
		{
			key.serial = std::string(id.substr(1));
			if (key.serial.empty()) return {};
			return key;
		}

		const auto dot = id.find('.');
		if (id.front() != '@' || dot == std::string_view::npos) return {};

		if (!take_number(id.substr(1, dot - 1), key.location.bus) ||
		    !take_number(id.substr(dot + 1), key.location.device))
			return {};

		return key;
	}

	// Devices that have no serial number report an empty one or a run of zeros, which would name every such device
	// alike.
	std::string meaningful_serial(const std::string_view serial)
	{
		const auto text = core::trim(serial);
		return std::ranges::all_of(text, [](const char c) { return c == '0'; }) ? std::string() : std::string(text);
	}

	// What a device is called: its friendly name, else its maker and model, which are named for the maker once.
	std::string make_name(std::string_view friendly, std::string_view maker, std::string_view model)
	{
		friendly = core::trim(friendly);
		maker = core::trim(maker);
		model = core::trim(model);

		if (!friendly.empty()) return std::string(friendly);
		if (maker.empty() ||
		    (!model.empty() && model.size() >= maker.size() && core::icmp(model.substr(0, maker.size()), maker) == 0))
			return std::string(model);
		if (model.empty()) return std::string(maker);

		return std::format("{} {}", maker, model);
	}

	// What is known of a device without opening it: its place, and the names libmtp's table gives its model.
	listed_device describe_unopened(const mtp_raw_device& raw)
	{
		return {make_id(raw, {}), make_name({}, raw.vendor, raw.product), {}};
	}

	listed_device describe(const mtp_raw_device& raw, mtp_device& device)
	{
		listed_device result;
		result.serial = meaningful_serial(device.serial());
		result.id = make_id(raw, result.serial);
		result.name = make_name(device.friendly_name(), device.manufacturer(), device.model());
		if (result.name.empty()) result.name = describe_unopened(raw).name;
		return result;
	}

	std::string_view open_failure_text(const mtp_open_failure failure)
	{
		switch (failure)
		{
		case mtp_open_failure::busy:
			return "The device is in use by another program, such as the file manager, or is locked. Close or unmount "
				   "it there, unlock the phone, and try again.";
		case mtp_open_failure::denied: return "The device could not be opened because this account may not use it.";
		case mtp_open_failure::gone: break;
		}

		return "The device could not be opened. It may be locked or disconnected.";
	}

	// What the log says of a device that would not open: the user's text is for the user.
	void log_open_failure(const mtp_open_failure failure)
	{
		const auto why = failure == mtp_open_failure::busy     ? "in use by another program, or locked"
		                 : failure == mtp_open_failure::denied ? "no permission"
		                                                       : "not there";
		core::log(__FUNCTION__, std::format("Could not open a portable device ({})", why));
	}

	platform::file_op_result failure(std::string message)
	{
		return {platform::file_op_result_code::failed, std::move(message)};
	}

	df::portable_device_t list_one(mtp_backend& backend, const mtp_raw_device& raw)
	{
		const auto claim = registry().try_acquire(raw.location);

		// Another call has it open, which a second open would only fail or wait on: say what that call found.
		if (!claim)
		{
			if (auto known = registry().recall(raw.location)) return std::move(*known);
			const auto unopened = describe_unopened(raw);
			return {unopened.id, unopened.name};
		}

		auto opened = backend.open(raw);

		// One that will not open - a phone still locked, or held by the file manager - is still offered, with why,
		// since that is the moment to say what to do about it.
		if (!opened.device)
		{
			log_open_failure(opened.failure);
			const auto unopened = describe_unopened(raw);
			return {unopened.id, unopened.name, std::string(open_failure_text(opened.failure))};
		}

		const auto listed = describe(raw, *opened.device);
		df::portable_device_t result{listed.id, listed.name};
		registry().remember(raw.location, result);
		return result;
	}

	df::portable_devices_t list_devices(mtp_backend& backend)
	{
		df::portable_devices_t result;

		for (const auto& raw : backend.detect())
		{
			auto listed = list_one(backend, raw);

			// Two devices of one model that report one serial number are told apart by where they are.
			if (std::ranges::any_of(result, [&listed](const df::portable_device_t& d) { return d.id == listed.id; }))
				listed.id = make_id(raw, {});

			result.push_back(std::move(listed));
		}

		return result;
	}

	// A device opened for one call, with this process holding it.
	struct held_device
	{
		// First, so it is let go last: the device closes while this process still holds it.
		device_registry::claim claim;
		std::unique_ptr<mtp_device> device;
	};

	struct opening
	{
		std::optional<held_device> held;
		// Why there is none: the most telling reason of those the candidates gave.
		mtp_open_failure why = mtp_open_failure::gone;
		bool cancelled = false;
	};

	// Opens the device an id names, waiting for any other call of this process that has it.
	opening open_session(mtp_backend& backend, const std::string_view id, const core::cancel_token& token)
	{
		opening result;
		const auto key = parse_id(id);
		if (!key) return result;

		for (const auto& raw : backend.detect())
		{
			if (!key->matches(raw)) continue;

			auto claim = registry().acquire(raw.location, token);

			if (!claim)
			{
				result.cancelled = true;
				return result;
			}

			auto opened = backend.open(raw);

			if (!opened.device)
			{
				log_open_failure(opened.failure);
				result.why = std::max(result.why, opened.failure);
				continue;
			}

			const auto listed = describe(raw, *opened.device);
			registry().remember(raw.location, {listed.id, listed.name});

			// An id made of a serial number names the device that reports it, and one made of a place, what is there.
			if (!key->serial.empty() && listed.serial != key->serial) continue;

			result.held = held_device{std::move(*claim), std::move(opened.device)};
			return result;
		}

		return result;
	}

	// A name as one step of a path: the device's own separators would make it several.
	std::string path_part(const std::string_view name)
	{
		std::string result(name);
		std::ranges::replace_if(result, core::is_path_sep, '_');
		return result;
	}

	// A date as file_attributes_t carries it, 100 ns ticks since 1601 UTC, from seconds since 1970; 0 for none.
	uint64_t ticks_from(const int64_t seconds)
	{
		if (seconds <= 0) return 0;
		return static_cast<uint64_t>(seconds) * core::date_t::intervals_per_second + core::date_t::offset_1970;
	}

	// The children of a folder; a folder the device would not list gives none, and says so to the log. `lost` is set
	// when the device is no longer there to ask.
	std::vector<mtp_object> read_folder(mtp_device& device, const uint32_t storage, const uint32_t folder, bool& lost)
	{
		auto listing = device.children(storage, folder);

		if (!listing.result.ok())
		{
			core::log(__FUNCTION__,
			          std::format("Could not list a folder of a portable device ({})", listing.result.detail));
			lost = lost || listing.result.error == mtp_error::lost;
		}

		return std::move(listing.objects);
	}

	struct folder_to_walk
	{
		uint32_t storage = 0;
		uint32_t id = 0;
		std::string path;
	};

	std::vector<df::portable_file_t> list_files(mtp_device& device, const std::vector<std::string_view>& top_folders,
	                                            const core::cancel_token& token)
	{
		std::vector<df::portable_file_t> result;
		std::vector<folder_to_walk> folders;
		auto lost = false;

		const auto named = [&top_folders](const std::string_view name)
		{
			return std::ranges::any_of(top_folders,
			                           [name](const std::string_view f) { return core::icmp(name, f) == 0; });
		};

		for (const auto& storage : device.storages())
		{
			if (lost || token.is_cancelled()) break;

			const auto storage_name = storage.name.empty() ? std::string("Storage") : path_part(storage.name);

			for (const auto& top : read_folder(device, storage.id, mtp_root_folder, lost))
			{
				if (token.is_cancelled()) break;

				if (top.is_folder && named(top.name))
					folders.push_back(
						{storage.id, top.id,
					     std::format("{}{}{}", storage_name, core::preferred_path_sep, path_part(top.name))});
			}
		}

		while (!folders.empty() && !lost && !token.is_cancelled())
		{
			const auto folder = std::move(folders.back());
			folders.pop_back();

			for (auto& child : read_folder(device, folder.storage, folder.id, lost))
			{
				if (token.is_cancelled()) break;

				if (child.is_folder)
				{
					folders.push_back(
						{folder.storage, child.id,
					     std::format("{}{}{}", folder.path, core::preferred_path_sep, path_part(child.name))});
				}
				else if (!child.name.empty())
				{
					result.emplace_back(core::to_string(child.id), folder.path, std::move(child.name),
					                    core::file_size(child.size), ticks_from(child.modified), uint64_t{0});
				}
			}
		}

		return result;
	}

	// A name beside the destination, taken now so that no other file is, and the file libmtp then finds there to write
	// has the mode a file made here has, which libmtp's own would not give it. Empty where none can be made.
	core::file_path reserve_stage(const core::folder_path folder)
	{
		for (auto attempt = 0; attempt < 64; ++attempt)
		{
			uint32_t random = 0;
			core::generate_random_bytes(std::bit_cast<uint8_t*>(&random), sizeof(random));

			const auto stage = folder.combine_file(
				std::format(".diffractor-stage-{:08x}-{:08x}.tmp", platform::process_id(), random));
			if (platform::open_file(stage, platform::file_open_mode::create_new)) return stage;
			if (errno != EEXIST) break;
		}

		return {};
	}

	void discard(const core::file_path stage)
	{
		// libmtp removes what it could not finish writing itself.
		if (platform::exists(stage)) (void)platform::delete_file(stage);
	}

	bool flush_to_volume(const core::file_path path)
	{
		const auto file = platform::open_file(path, platform::file_open_mode::read_write);
		return file && file->flush();
	}

	// Puts a copied stage under its name: its bytes on the volume first, the device's time on it before it has its
	// name, and the name only if nothing has taken it, since the destination must not exist.
	platform::file_op_result commit_stage(const core::file_path stage, const df::portable_copy_t& file)
	{
		if (!flush_to_volume(stage)) return failure(std::format("Could not write {}", file.destination.str()));

		// A creation time cannot be set here, and either time stands in for the other where the device gave one alone.
		if (const auto when = file.modified != 0 ? file.modified : file.created; when != 0)
		{
			if (platform::set_file_attributes(stage, when).failed())
				core::log(__FUNCTION__, std::format("Could not stamp the device's time on {}", file.destination.str()));
		}

		auto moved = platform::move_file(stage, file.destination, true);
		if (moved.success()) return moved;

		return {moved.code == platform::file_op_result_code::already_exists
		            ? platform::file_op_result_code::already_exists
		            : platform::file_op_result_code::failed,
		        std::format("Could not create {}", file.destination.str())};
	}

	// What copying one object came to: copied; unread, which leaves the rest still to copy; or a failure that ends the
	// copy - cancelled, a device that has gone, or a copy that could not be written here.
	struct object_copy
	{
		bool unread = false;
		platform::file_op_result result{platform::file_op_result_code::ok};
	};

	object_copy copy_object(mtp_device& device, const df::portable_copy_t& file, const core::cancel_token& token)
	{
		const auto destination = file.destination;
		if (const auto made = platform::create_folder(destination.folder()); made.failed()) return {false, made};

		uint32_t object = 0;
		if (!take_number(file.id, object))
			return {true, failure(std::format("Could not read {} from the device (it holds no such file)",
			                                  destination.name()))};

		if (platform::exists(destination))
			return {false,
			        {platform::file_op_result_code::already_exists,
			         std::format("Could not create {}", destination.str())}};

		const auto stage = reserve_stage(destination.folder());
		if (stage.is_empty()) return {false, failure(std::format("Could not create {}", destination.str()))};

		const auto copied = device.get_file(object, stage.str(), [&token] { return token.is_cancelled(); });
		object_copy result;

		switch (copied.error)
		{
		case mtp_error::none: result.result = commit_stage(stage, file); break;
		case mtp_error::cancelled: result.result = {platform::file_op_result_code::cancelled}; break;
		case mtp_error::refused:
			result = {true, failure(std::format("Could not read {} from the device ({})", destination.name(),
			                                    copied.detail.empty() ? "it would not give it up" : copied.detail))};
			break;
		case mtp_error::lost: result.result = failure("The device was disconnected or stopped answering."); break;
		case mtp_error::local: result.result = failure(std::format("Could not write {}", destination.str())); break;
		}

		if (!copied.ok() && copied.error != mtp_error::cancelled)
			core::log(__FUNCTION__, std::format("{}: {}", destination.str(), copied.detail));

		if (result.result.failed()) discard(stage);
		return result;
	}

	std::mutex backend_mutex;
	std::shared_ptr<mtp_backend> installed_backend;

	std::shared_ptr<mtp_backend> current_backend()
	{
		{
			const std::scoped_lock lock(backend_mutex);
			if (installed_backend) return installed_backend;
		}

		static const auto libmtp = make_libmtp_backend();
		return libmtp;
	}
}

void df::mtp::test_set_mtp_backend(std::shared_ptr<mtp_backend> backend)
{
	const std::scoped_lock lock(backend_mutex);
	installed_backend = std::move(backend);
}

df::portable_devices_t df::portable_devices()
{
	return list_devices(*current_backend());
}

std::vector<df::portable_file_t> df::portable_device_files(const std::string_view device_id,
                                                           const std::vector<std::string_view>& top_folders,
                                                           const core::cancel_token& token)
{
	const auto backend = current_backend();
	const auto opened = open_session(*backend, device_id, token);
	if (!opened.held) return {};

	return list_files(*opened.held->device, top_folders, token);
}

df::portable_copy_result df::copy_from_portable_device(const std::string_view device_id,
                                                       const std::vector<portable_copy_t>& files,
                                                       const core::cancel_token& token,
                                                       const std::function<void(size_t tried)>& progress)
{
	portable_copy_result result;
	const auto backend = current_backend();
	const auto opened = open_session(*backend, device_id, token);

	if (!opened.held)
	{
		result.stopped = opened.cancelled ? platform::file_op_result{platform::file_op_result_code::cancelled}
		                                  : failure(std::string(open_failure_text(opened.why)));
		return result;
	}

	for (size_t i = 0; i < files.size(); ++i)
	{
		if (token.is_cancelled())
		{
			result.stopped = {platform::file_op_result_code::cancelled};
			break;
		}

		auto copied = copy_object(*opened.held->device, files[i], token);

		if (copied.unread)
		{
			result.unreadable.emplace_back(i, std::move(copied.result.error_message));
		}
		else if (copied.result.failed())
		{
			result.stopped = std::move(copied.result);
			break;
		}
		else
		{
			result.copied.emplace_back(files[i].destination);
		}

		// The device is held while this runs: a callback that asks for its files waits for itself.
		if (progress) progress(i + 1);
	}

	return result;
}
