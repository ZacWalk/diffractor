// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for Linux platform integration, the counterpart of test_platform_win.cpp, built on Linux alone: what
// Diffractor says where Delete moves items to the freedesktop.org Trash, the commands it leaves out where their service
// is a stand-in, Eject among them, how it finds and lists a drive where a drive is named by its mount point, and that
// its executable exports none of its static libraries' symbols; the file operations and settings saves libdesktop makes
// on Linux, some failed on purpose through its Linux test seams; and what only Linux builds, since only it has FFmpeg's
// encoders - the movie writer, AV1 by libaom and AAC in an MP4, read back through the application's own media reader
// and FFmpeg's, and the screen recorder that polls a window's own pixels, run over frames made here and asked for by
// the test as the UI thread.

#include "pch.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "app_commands.h"
#include "app_text.h"
#include "app_util.h"
#include "ui_dialog.h"
#include "app.h"
#include "model_search.h"
#include "view_items.h"
#include "libdesktop/ui/test_support.h"
#include "libdesktop/platform/linux.h"
#include "app_record.h"
#include "av_format.h"
#include "av_movie_writer.h"
#include "model_movie.h"
#include "view_movie.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace
{
	// Where Delete moves items to the freedesktop.org Trash, every text that says where an item went names the Trash,
	// and none keeps the Recycle Bin or the Windows that recycles.
	void should_say_trash_where_delete_goes_to_the_trash()
	{
		assert_equal(true, wastebasket_is_trash(platform::environment().family),
		             "this desktop's wastebasket is a Trash");

		const std::pair<const text_t*, const text_t*> texts[] = {
			{&tt.import_replace_warning, &tt.import_replace_warning_trash},
			{&tt.options_confirm_del, &tt.options_confirm_del_trash},
			{&tt.sync_delete_warning, &tt.sync_delete_warning_trash},
			{&tt.delete_no_recycle_warning, &tt.delete_no_trash_warning},
		};

		for (const auto& [recycle_bin, trash] : texts)
		{
			const auto& chosen = wastebasket_text(*recycle_bin, *trash);
			assert_equal(true, &chosen == trash, "the Trash's words are the ones chosen");
			assert_equal(true, core::contains(chosen.sv(), "Trash"), "they name the Trash");
			assert_equal(false, core::contains(chosen.sv(), "recycle") || core::contains(chosen.sv(), "Windows"),
			             "and neither a Recycle Bin nor Windows");
		}

		// What the Trash cannot take - a network mount, a Windows drive under WSL, a memory file system - is not said to
		// be on a network path, which would be wrong for two of the three.
		assert_equal_strict("These items cannot be moved to the Trash. They will be permanently deleted and cannot be "
		                    "recovered.",
		                    wastebasket_text(tt.delete_no_recycle_warning, tt.delete_no_trash_warning).sv(),
		                    "the delete that cannot be undone");

		const auto& info = wastebasket_text(tt.delete_info_fmt, tt.delete_info_trash_fmt);
		assert_equal(true, &info == &tt.delete_info_trash_fmt, "so is the Trash's account of what Delete will do");
		assert_equal_strict("photo.jpg will be moved to the Trash.", format_plural_text(info, "photo.jpg", 1, {}),
		                    "one item");

		const auto many = format_plural_text(info, "photo.jpg", 3, core::file_size(uint64_t{3 * 1024}));
		assert_equal(true, core::starts(many, "3 items (") && core::ends(many, ") will be moved to the Trash."),
		             "and several, with their size");
	}

	// scan_drives lists removable drives on Linux as on Windows, so a command that ejected would offer them and fail:
	// it is absent instead.
	void should_offer_no_eject_where_the_platform_has_none()
	{
		assert_equal(false, platform::can_eject(), "Linux cannot eject a drive");

		const auto app = std::make_shared<app_frame>();
		app->initialise_commands();
		app->create_toolbars();
		app->_app_frame = std::make_shared<ui::null_frame>();
		app->_view = app->_view_items;
		app->update_button_state(false);

		const auto eject = app->find_command(commands::tool_eject);
		assert_equal(true, eject != nullptr, "Eject is a command of the application");
		if (!eject) return;

		assert_equal(false, eject->visible, "it is absent from the interface, not dimmed");
		assert_equal(false, eject->enable, "and nothing runs it");
	}

	// Printing, the desktop background, the properties sheet, scanning and mail are stand-ins on Linux, and Share
	// without a share sheet is a mail draft: each command is absent rather than a button that does nothing.
	void should_offer_no_command_whose_service_is_a_stand_in()
	{
		const auto app = std::make_shared<app_frame>();
		app->initialise_commands();
		app->create_toolbars();
		app->_app_frame = std::make_shared<ui::null_frame>();
		app->_view = app->_view_items;
		app->update_button_state(false);

		for (const auto id : {commands::print, commands::tool_desktop_background, commands::tool_file_properties,
		                      commands::tool_scan, commands::tool_share})
		{
			const auto command = app->find_command(id);
			assert_equal(true, command != nullptr, "the command exists");
			if (!command) continue;
			assert_equal(false, command->visible, "it is absent from the interface: " + command->text);
			assert_equal(false, command->enable, "and nothing runs it: " + command->text);
		}
	}

	// The names the running executable defines in its dynamic symbol table, read from its own ELF file.
	std::vector<std::string> exported_symbols_of_this_executable()
	{
		std::ifstream file("/proc/self/exe", std::ios::binary);
		const auto read_block = [&file](const uint64_t offset, const uint64_t size)
		{
			std::string block(size, '\0');
			file.seekg(static_cast<std::streamoff>(offset));
			file.read(block.data(), static_cast<std::streamsize>(size));
			return block;
		};
		// Every target Diffractor builds for is little-endian.
		const auto field = [](const std::string& block, const size_t offset, const size_t size)
		{
			uint64_t value = 0;
			std::memcpy(&value, block.data() + offset, size);
			return value;
		};

		const auto header = read_block(0, 64);
		assert_equal("ELF", header.substr(1, 3), "an ELF executable");

		const auto section_size = field(header, 58, 2);
		const auto section_count = field(header, 60, 2);
		const auto sections = read_block(field(header, 40, 8), section_size * section_count);
		std::vector<std::string> names;
		size_t tables = 0;

		for (uint64_t i = 0; i < section_count; ++i)
		{
			const auto section = sections.substr(i * section_size, section_size);
			if (field(section, 4, 4) != 11) continue; // SHT_DYNSYM

			const auto symbols = read_block(field(section, 24, 8), field(section, 32, 8));
			const auto strings_section = sections.substr(field(section, 40, 4) * section_size, section_size);
			const auto strings = read_block(field(strings_section, 24, 8), field(strings_section, 32, 8));
			tables++;

			// The first entry is the null symbol; a section index of zero marks a name the executable imports.
			for (size_t at = 24; at + 24 <= symbols.size(); at += 24)
			{
				if (field(symbols, at + 6, 2) != 0) names.emplace_back(strings.c_str() + field(symbols, at, 4));
			}
		}

		assert_equal(1, static_cast<int>(tables), "dynamic symbol tables in the executable");
		return names;
	}

	// libpng, zlib, bzip2 and Brotli are linked statically and also named by the FreeType, libcurl and GLib the
	// executable loads, which the linker exports a symbol for unless told not to. Each of those libraries then binds to
	// Diffractor's copy, and libdecor's GTK plugin is refused on a desktop that draws no window frames itself.
	void should_not_export_the_symbols_of_its_static_libraries()
	{
		std::string exported_by_libraries;
		for (const auto& name : exported_symbols_of_this_executable())
		{
			for (const auto library :
			     {"png_"sv, "jpeg_"sv, "inflate"sv, "deflate"sv, "BZ2_"sv, "Brotli"sv, "sqlite3_"sv, "lzma_"sv})
			{
				if (name.starts_with(library)) exported_by_libraries += name + " ";
			}
		}

		assert_equal(""s, exported_by_libraries, "static library symbols the executable exports");
	}

	// A Linux drive is named by its mount point and every one starts with '/', so the drive a folder is on is the one
	// whose path holds it: not the one its first character names, and not a neighbour whose name merely starts the same.
	void should_find_the_drive_of_a_folder_by_its_path()
	{
		const auto drive = [](const std::string_view name, const std::string_view label)
		{
			platform::drive_t d;
			d.name = name;
			d.vol_name = label;
			return d;
		};

		const auto labels = df::labelled_drives(
			{drive("/", {}), drive("/media/zac/Backup", "Backup"), drive("/media/zac/Backup 2", "Spare"),
		     drive("/media/zac/Photos", "Photos"), drive("/mnt/data", "Data"), drive("/mnt/data/archive", "Archive")});
		assert_equal(5_z, labels.size(), "each drive with a label has its own entry, and the root has none");

		const auto label_of = [&labels](const std::string_view folder)
		{
			for (const auto label : {"Backup", "Spare", "Photos", "Data", "Archive"})
			{
				const auto search = df::search_t::parse(std::format("volume:{}", label));
				if (df::match_volume_label(folder, labels, search.terms().front())) return std::string(label);
			}

			return std::string{};
		};

		assert_equal_strict("Backup", label_of("/media/zac/Backup/photos/2024"), "a folder on a drive");
		assert_equal_strict("Backup", label_of("/media/zac/Backup"), "and the drive itself");
		assert_equal_strict("Photos", label_of("/media/zac/Photos/2024"), "a folder on another");
		assert_equal_strict("Spare", label_of("/media/zac/Backup 2/photos"),
		                    "a drive whose name starts with another's");
		assert_equal_strict("", label_of("/media/zac/Backup-old/photos"), "a folder beside a drive is not on it");
		assert_equal_strict("", label_of("/media/zac/backup/photos"), "a path read as the file system reads it");
		assert_equal_strict("", label_of("/home/zac/Pictures"), "a folder on a drive that has no label");
		assert_equal_strict("Data", label_of("/mnt/data/raw"), "a folder on a drive that holds another");
		assert_equal_strict("Archive", label_of("/mnt/data/archive/2020"), "and one on the drive inside it");
	}

	// Import lists a card by its name, its label and what it holds. The desktop mounts a medium in a folder named for its
	// label, so a name that is a path already says the label, and Import does not say it twice.
	void should_name_a_medium_once_where_import_lists_it()
	{
		platform::drive_t card;
		card.name = "/media/zac/EOS_DIGITAL";
		card.vol_name = "EOS_DIGITAL";
		card.used = core::file_size(uint64_t{3} * 1024 * 1024 * 1024);

		const auto text = describe_import_drive(card);
		assert_equal(true, core::starts(text, card.name + " "), "the card is listed by its mount point");
		assert_equal(false, core::contains(std::string_view(text).substr(card.name.size()), card.vol_name),
		             "and its label is not said again");

		card.name = "/mnt/camera";
		assert_equal(true, core::contains(describe_import_drive(card), card.vol_name),
		             "a label the name does not carry is still said");
	}
}

namespace
{
	constexpr auto test_rate = 48000;

	// Four saturated quadrants - red, green, blue and white - with a dark square that moves along the foot, so no two
	// frames are alike, and a colour has room to be read in the middle of each quadrant. Pixels are stored blue first.
	core::surface_ptr make_test_frame(const sizei extent, const int step, const uint8_t background = 0)
	{
		const auto frame = std::make_shared<core::surface>();
		frame->alloc(extent, core::pixel_format::bgrx8);

		for (auto y = 0; y < extent.cy; ++y)
		{
			auto* const line = frame->pixels_line(y);

			for (auto x = 0; x < extent.cx; ++x)
			{
				const auto right = x >= extent.cx / 2;
				const auto lower = y >= extent.cy / 2;
				uint8_t b = 0;
				uint8_t g = 0;
				uint8_t r = 0;

				if (background > 0) b = g = r = background;
				else if (!right && !lower) r = 255;
				else if (right && !lower) g = 255;
				else if (!right && lower) b = 255;
				else b = g = r = 255;

				auto* const pixel = line + static_cast<size_t>(x) * 4;
				pixel[0] = b;
				pixel[1] = g;
				pixel[2] = r;
				pixel[3] = 0xff;
			}
		}

		const auto side = std::max(4, extent.cy / 10);
		const auto left = (step * 3) % std::max(1, extent.cx - side);

		for (auto y = extent.cy - side - 2; y < extent.cy - 2; ++y)
		{
			for (auto x = left; x < left + side; ++x)
			{
				auto* const pixel = frame->pixels_line(y) + static_cast<size_t>(x) * 4;
				pixel[0] = pixel[1] = pixel[2] = 0x30;
			}
		}

		return frame;
	}

	// `frames` stereo sample frames of a 440 Hz tone, loud enough that nothing would call it quiet, from `first`.
	std::vector<int16_t> make_tone(const int64_t first, const int64_t frames)
	{
		std::vector<int16_t> samples(static_cast<size_t>(frames) * 2);

		for (int64_t i = 0; i < frames; ++i)
		{
			const auto value = static_cast<int16_t>(
				std::lround(10000.0 * std::sin(2.0 * M_PI * 440.0 * static_cast<double>(first + i) / test_rate)));
			samples[static_cast<size_t>(i) * 2] = samples[static_cast<size_t>(i) * 2 + 1] = value;
		}

		return samples;
	}

	struct movie_spec
	{
		sizei extent{320, 180};
		int frame_rate = 30;
		int frames = 90;
		int bitrate = 1500000;
		bool with_audio = true;
	};

	platform::movie_writer_request request_for(const movie_spec& spec, const core::file_path& path)
	{
		platform::movie_writer_request request;
		request.path = path;
		request.extent = spec.extent;
		request.frame_rate = spec.frame_rate;
		request.video_bitrate = spec.bitrate;
		request.with_audio = spec.with_audio;
		request.sample_rate = test_rate;
		request.channels = 2;
		request.audio_bitrate = 192000;
		return request;
	}

	// The frames and sound of a render: each frame at its time, then the sound up to the next, counted from the sample
	// the last chunk ended on.
	bool write_movie(const platform::movie_writer_ptr& writer, const movie_spec& spec)
	{
		int64_t samples = 0;

		for (auto i = 0; i < spec.frames; ++i)
		{
			if (!writer->write_frame(make_test_frame(spec.extent, i), static_cast<double>(i) / spec.frame_rate))
			{
				return false;
			}

			if (!spec.with_audio) continue;

			const auto next = static_cast<int64_t>(
				std::llround(static_cast<double>(i + 1) / spec.frame_rate * test_rate));
			const auto chunk = make_tone(samples, next - samples);

			if (!writer->write_audio(chunk.data(), chunk.size(), static_cast<double>(samples) / test_rate))
			{
				return false;
			}

			samples = next;
		}

		return true;
	}

	// What an MP4 holds, as FFmpeg's own demuxer reads it, packet by packet.
	struct movie_facts
	{
		bool opened = false;
		std::string video_codec;
		std::string audio_codec;
		sizei extent;
		int pixel_format = AV_PIX_FMT_NONE;
		int color_primaries = 0;
		int color_transfer = 0;
		int color_space = 0;
		int color_range = 0;
		int video_packets = 0;
		int audio_packets = 0;
		int key_frames = 0;
		// The most frames there are between one key frame and the next.
		int longest_key_run = 0;
		double video_seconds = 0.0;
		double audio_seconds = 0.0;
		int audio_rate = 0;
		int audio_channels = 0;
	};

	movie_facts read_movie_facts(const core::file_path& path)
	{
		movie_facts facts;
		AVFormatContext* format = nullptr;

		if (avformat_open_input(&format, path.str().c_str(), nullptr, nullptr) != 0) return facts;

		if (avformat_find_stream_info(format, nullptr) < 0)
		{
			avformat_close_input(&format);
			return facts;
		}

		facts.opened = true;
		auto video_index = -1;
		auto audio_index = -1;

		for (unsigned i = 0; i < format->nb_streams; ++i)
		{
			const auto* const parameters = format->streams[i]->codecpar;

			if (parameters->codec_type == AVMEDIA_TYPE_VIDEO)
			{
				video_index = static_cast<int>(i);
				facts.video_codec = avcodec_get_name(parameters->codec_id);
				facts.extent = {parameters->width, parameters->height};
				facts.pixel_format = parameters->format;
				facts.color_primaries = parameters->color_primaries;
				facts.color_transfer = parameters->color_trc;
				facts.color_space = parameters->color_space;
				facts.color_range = parameters->color_range;
			}
			else if (parameters->codec_type == AVMEDIA_TYPE_AUDIO)
			{
				audio_index = static_cast<int>(i);
				facts.audio_codec = avcodec_get_name(parameters->codec_id);
				facts.audio_rate = parameters->sample_rate;
				facts.audio_channels = parameters->ch_layout.nb_channels;
			}
		}

		auto* packet = av_packet_alloc();
		auto since_key = 0;

		while (av_read_frame(format, packet) >= 0)
		{
			const auto index = packet->stream_index;
			const auto base = av_q2d(format->streams[index]->time_base);
			const auto end = (static_cast<double>(packet->pts) + static_cast<double>(packet->duration)) * base;

			if (index == video_index)
			{
				++facts.video_packets;
				facts.video_seconds = std::max(facts.video_seconds, end);

				if (packet->flags & AV_PKT_FLAG_KEY)
				{
					++facts.key_frames;
					since_key = 0;
				}

				facts.longest_key_run = std::max(facts.longest_key_run, ++since_key);
			}
			else if (index == audio_index)
			{
				++facts.audio_packets;
				facts.audio_seconds = std::max(facts.audio_seconds, end);
			}

			av_packet_unref(packet);
		}

		av_packet_free(&packet);
		avformat_close_input(&format);
		return facts;
	}

	// One channel of a pixel of a decoded picture, blue first.
	int channel(const core::surface& picture, const int x, const int y, const int which)
	{
		return picture.pixels_line(y)[static_cast<size_t>(x) * 4 + static_cast<size_t>(which)];
	}

	// Whether a pixel is the colour that was drawn, within what an encoder and a 4:2:0 conversion leave of it.
	bool is_colour(const core::surface& picture, const int x, const int y, const int red, const int green,
	               const int blue)
	{
		constexpr auto tolerance = 24;
		return std::abs(channel(picture, x, y, 2) - red) <= tolerance &&
		       std::abs(channel(picture, x, y, 1) - green) <= tolerance &&
		       std::abs(channel(picture, x, y, 0) - blue) <= tolerance;
	}

	// The UI thread, for a recording that asks it for frames: what is queued is run until `done`, or for `seconds`.
	template <typename Done> void pump_ui(const double seconds, const Done& done)
	{
		const auto deadline = core::now() + seconds;
		while (!done() && core::now() < deadline) platform::pump_ui_tasks(std::chrono::milliseconds{5});
	}

	// The mean of one channel over a block, to read a small thing drawn small through an encoder.
	double mean_channel(const core::surface& picture, const recti block, const int which)
	{
		auto total = 0.0;

		for (auto y = block.top; y < block.bottom; ++y)
		{
			for (auto x = block.left; x < block.right; ++x) total += channel(picture, x, y, which);
		}

		return total / static_cast<double>(block.width() * block.height());
	}
}

// Linux has a writer where the system has none to ask, and a request that names no bitrate is written at the size
// Movie mixer would have asked for, which is what the Windows writer is given for the same movie.
static void should_offer_movie_writing_on_linux()
{
	assert_equal(true, df::can_write_movies(), "Render is offered");
	assert_equal(true, av_can_write_movies(), "by FFmpeg's own encoders");
	assert_equal(df::can_write_movies(), df::can_write_movies(), "and the answer is the same twice");

	assert_equal(6220800, av_default_movie_bitrate({1920, 1080}, 30),
	             "HD at 30 is the 6.2 Mbit/s Movie mixer gives it");
	assert_equal(1000000, av_default_movie_bitrate({64, 64}, 30), "a tiny movie has Movie mixer's floor");
	assert_equal(60000000, av_default_movie_bitrate({7680, 4320}, 60), "a huge one its ceiling");
}

// What the Windows writer is held to: a movie with no size or no rate is refused, and what is refused leaves no file
// where the movie should be, which a render would otherwise report as written.
static void should_refuse_an_impossible_movie_on_linux()
{
	movie_spec spec;
	spec.extent = {0, 0};
	const auto path = test_temps.next_path(".mp4");
	assert_equal(true, df::create_movie_writer(request_for(spec, path)) == nullptr, "a zero-sized movie is refused");
	assert_equal(false, platform::exists(path), "and no partial file is left behind");

	spec.extent = {320, 180};
	spec.frame_rate = 0;
	assert_equal(true, df::create_movie_writer(request_for(spec, path)) == nullptr, "a movie with no frame rate is");
	assert_equal(false, platform::exists(path), "and still leaves nothing behind");

	const auto nowhere = test_temps.next_folder("no-such-folder").combine("missing").combine_file("movie.mp4");
	spec.frame_rate = 30;
	assert_equal(true, df::create_movie_writer(request_for(spec, nowhere)) == nullptr,
	             "so is a folder that is not there");
}

// A movie written with picture and sound is AV1 and AAC in an MP4 that opens, plays and means what was drawn: its
// size, its length, its colours, its sound, and an index at the front.
static void should_write_a_movie_of_av1_and_aac()
{
	const movie_spec spec;
	const auto path = test_temps.next_path(".mp4");
	const auto writer = df::create_movie_writer(request_for(spec, path));
	assert_equal(true, writer != nullptr, "a writer is made");
	if (!writer) return;

	assert_equal(true, write_movie(writer, spec), "frames and sound are accepted");
	assert_equal(true, writer->close(), "the movie is finished");
	assert_equal(true, platform::exists(path), "and is where it was asked to be");
	assert_equal(true, writer->last_error().empty(), "with no error to report");

	const auto facts = read_movie_facts(path);
	assert_equal(true, facts.opened, "the file opens");
	assert_equal("av1"s, facts.video_codec, "the picture is AV1");
	assert_equal("aac"s, facts.audio_codec, "the sound is AAC");
	assert_equal(true, facts.extent == spec.extent, "at the size drawn");
	assert_equal(static_cast<int>(AV_PIX_FMT_YUV420P), facts.pixel_format, "in 8-bit 4:2:0");
	assert_equal(static_cast<int>(AVCOL_PRI_BT709), facts.color_primaries, "tagged BT.709");
	assert_equal(static_cast<int>(AVCOL_TRC_BT709), facts.color_transfer, "with its transfer");
	assert_equal(static_cast<int>(AVCOL_SPC_BT709), facts.color_space, "and its matrix");
	assert_equal(static_cast<int>(AVCOL_RANGE_MPEG), facts.color_range, "in limited range");
	assert_equal(spec.frames, facts.video_packets, "every frame is one packet of picture");
	assert_near(3.0, facts.video_seconds, 0.05, "the picture lasts as long as its frames");
	assert_near(3.0, facts.audio_seconds, 0.1, "and the sound as long as its samples");
	assert_equal(test_rate, facts.audio_rate, "the sound is at the rate asked");
	assert_equal(2, facts.audio_channels, "in stereo");
	assert_equal(true, facts.key_frames >= 2, "a key frame comes round again");
	assert_equal(true, facts.longest_key_run <= 2 * spec.frame_rate, "within two seconds");
	assert_equal(true, av_index_first(path), "and the index is before the media, so it plays as it downloads");

	// What the application reads it as.
	av_format_decoder decoder;
	assert_equal(true, decoder.open(path, media_intent::playback), "the application opens the movie");
	decoder.init_streams(-1, -1, false, false, false);
	const auto info = decoder.info();
	assert_equal(true, info.has_video && info.has_audio, "it has picture and sound");
	assert_equal("av1"s, std::string(info.video_codec.sv()), "AV1 to the application");
	assert_equal("aac"s, std::string(info.audio_codec.sv()), "and AAC");
	assert_equal(true, info.display_dimensions == spec.extent, "the size it was made at");
	assert_near(3.0, info.end - info.start, 0.1, "and the length");
	assert_near(30.0, info.video_frame_rate, 0.5, "at the rate");

	// The first frame is the one drawn: the colours came through the conversion and the tag.
	core::surface_ptr first;
	assert_equal(true, decoder.extract_frame_at(first, spec.extent, 0.0), "the first frame is decoded");
	if (!first) return;

	const auto w = spec.extent.cx;
	const auto h = spec.extent.cy;
	assert_equal(true, is_colour(*first, w / 4, h / 4, 255, 0, 0), "red where it was red");
	assert_equal(true, is_colour(*first, w * 3 / 4, h / 4, 0, 255, 0), "green where it was green");
	assert_equal(true, is_colour(*first, w / 4, h * 3 / 4 - 8, 0, 0, 255), "blue where it was blue");
	assert_equal(true, is_colour(*first, w * 3 / 4, h * 3 / 4 - 8, 255, 255, 255), "and white where it was white");

	// The sound is the tone: 440 Hz at 10000, not silence.
	const auto pcm = decoder.extract_audio_pcm_range(test_rate, 1.0, 1.0);
	auto peak = 0;
	for (const auto sample : pcm) peak = std::max(peak, std::abs(static_cast<int>(sample)));
	assert_equal(true, peak > 8000 && peak < 12000, "the tone is heard at the level it was written");
}

// A writer that is let go without being finished, or asked to give up, leaves nothing at the path: not a partial
// movie, and not a movie that looks finished. One that was finished keeps its file whatever is done to it after.
static void should_leave_no_file_of_an_abandoned_movie()
{
	const movie_spec spec;
	auto path = test_temps.next_path(".mp4");

	{
		const auto writer = df::create_movie_writer(request_for(spec, path));
		assert_equal(true, writer != nullptr && write_movie(writer, {{320, 180}, 30, 10}), "a few frames are written");
		assert_equal(true, platform::exists(path), "and a partial file is the writer's");
		writer->abandon();
		assert_equal(false, platform::exists(path), "abandoned, it is removed");
		writer->abandon();
		assert_equal(false, writer->write_frame(make_test_frame(spec.extent, 0), 0.0), "and nothing more is written");
		assert_equal(false, writer->close(), "nor finished");
	}

	assert_equal(false, platform::exists(path), "nothing is left once it is gone");

	path = test_temps.next_path(".mp4");

	{
		const auto writer = df::create_movie_writer(request_for(spec, path));
		assert_equal(true, writer != nullptr && write_movie(writer, {{320, 180}, 30, 10}), "frames are written again");
		assert_equal(true, platform::exists(path), "to a partial file");
	}

	assert_equal(false, platform::exists(path), "which the writer removes when it is let go unfinished");

	path = test_temps.next_path(".mp4");

	{
		const auto writer = df::create_movie_writer(request_for(spec, path));
		assert_equal(true, writer != nullptr && write_movie(writer, {{320, 180}, 30, 10}), "a movie is written");
		assert_equal(true, writer->close(), "and finished");
		writer->abandon();
	}

	assert_equal(true, platform::exists(path), "a finished movie is the caller's, whatever the writer does after");
	assert_equal(true, read_movie_facts(path).opened, "and plays");
}

// The times a caller gives are kept. A frame later than the next shows what came before it until then, as the
// Windows writer's sink does, so the movie is as long as its times and its sound stays in step; a frame that is not
// after the last is refused, and says why.
static void should_hold_a_picture_through_a_hole_in_the_times()
{
	movie_spec spec;
	spec.with_audio = true;
	const auto path = test_temps.next_path(".mp4");
	const auto writer = df::create_movie_writer(request_for(spec, path));
	assert_equal(true, writer != nullptr, "a writer is made");
	if (!writer) return;

	assert_equal(true, writer->write_frame(make_test_frame(spec.extent, 0), 0.0), "the first frame");
	assert_equal(true, writer->write_frame(make_test_frame(spec.extent, 1), 1.0 / 30), "the next");
	assert_equal(true, writer->write_frame(make_test_frame(spec.extent, 2), 5.0 / 30), "one three frames after it");
	assert_equal(false, writer->write_frame(make_test_frame(spec.extent, 3), 5.0 / 30),
	             "one at the same time is refused");
	assert_equal(false, writer->last_error().empty(), "and the writer says why");
	assert_equal(false, writer->write_frame(make_test_frame(spec.extent, 3), 2.0 / 30), "so is one before it");

	// Sound for the first tenth of a second, then a pause, then sound again from half a second in.
	const auto first = make_tone(0, test_rate / 10);
	assert_equal(true, writer->write_audio(first.data(), first.size(), 0.0), "sound is accepted");
	const auto later = make_tone(test_rate / 2, test_rate / 10);
	assert_equal(true, writer->write_audio(later.data(), later.size(), 0.5), "and sound after a pause");
	assert_equal(true, writer->close(), "the movie is finished");

	const auto facts = read_movie_facts(path);
	assert_equal(6, facts.video_packets, "the hole is six frames, not three");
	assert_near(6.0 / 30, facts.video_seconds, 0.01, "so the picture lasts to the last frame");
	assert_near(0.6, facts.audio_seconds, 0.05, "and the sound to the end of what it was given, the pause kept");
}

// Cancel abandons the writer: a render stopped part way leaves neither the movie nor the file it was staged in.
static void should_leave_no_file_of_a_cancelled_render()
{
	const auto folder = test_temps.next_folder("cancelled-render");

	movie_render_request request;
	request.clips = {make_movie_text("Cancelled", 2)};
	request.output = derive_movie_output(request.clips);
	request.path = folder.combine_file("movie.mp4");

	std::atomic_bool stop = false;
	const auto control = std::make_shared<movie_render_control>();
	const auto result = render_movie_to_file(request, [&stop](const double) { stop = true; }, core::cancel_token(stop),
	                                         control);

	assert_equal(true, result.cancelled && !result.ok, "the render says it was cancelled");
	assert_equal(false, platform::exists(request.path), "no movie is left");
	assert_equal(0_z, platform::iterate_file_items(folder, true).files.size(), "nor the file it was staged in");
}

// What a platform that films a window's own pixels is asked: a frame at a steady rate, from the UI thread. Here the
// test is the UI thread, running what the recorder queues for it, and the window is made of frames drawn here, 321 by
// 201 so that the movie has to be even.
static void should_record_a_window_at_a_steady_rate()
{
	const auto path = test_temps.next_path(".mp4");

	screen_recording_request request;
	request.path = path;
	request.seconds = 1.0;
	request.draw_pointer = false;
	// The window's client area starts at (10, 20) on the screen, so a script's point there is (100, 100) in it.
	request.client_origin = []
	{
		return pointi{10, 20};
	};

	auto captures = 0;
	const auto recording = start_window_recording(request, [&captures]
	{ return make_test_frame({321, 201}, captures++, 0x30); });
	assert_equal(true, recording != nullptr, "a recording starts");
	if (!recording) return;

	recording->pointer(pointi{110, 120}, 0.0);
	recording->mark("first");

	pump_ui(30.0, [&recording] { return recording->is_finished(); });

	assert_equal(true, recording->is_finished(), "it finishes by itself once its length is written");
	recording->stop();
	platform::pump_ui_tasks();

	const auto summary = recording->summary();
	assert_equal(true, summary.starts_with("Recorded"), "and says it recorded: " + summary);
	assert_equal(true, captures >= 5, "the window was asked for as the clock went");

	const auto facts = read_movie_facts(path);
	assert_equal(true, facts.opened, "the movie opens");
	assert_equal("av1"s, facts.video_codec, "AV1");
	assert_equal(true, facts.extent == sizei{320, 200}, "of the window's even size");
	assert_equal(30, facts.video_packets, "a second at 30 frames a second is 30 frames");
	assert_near(1.0, facts.video_seconds, 0.05, "which last a second");
	assert_equal(0, facts.audio_packets, "with no sound");

	// The markers are the moments named, and the movie's end.
	const auto markers = read_test_file(screen_recording_markers_path(path));
	assert_equal(true, markers.find("\tfirst\n") != std::string::npos, "the markers name the moment marked");
	assert_equal(true, markers.ends_with("1.000\tend\n"), "and the end of the movie");

	// The pointer the script showed is in the frames: a white arrow at its point, over the window's grey.
	av_format_decoder decoder;
	assert_equal(true, decoder.open(path, media_intent::playback), "the application opens the recording");
	decoder.init_streams(-1, -1, false, false, false);
	core::surface_ptr middle;
	assert_equal(true, decoder.extract_frame_at(middle, {320, 200}, 0.5), "a frame from the middle decodes");
	if (!middle) return;

	const auto arrow = mean_channel(*middle, {101, 103, 103, 107}, 1);
	const auto beyond = mean_channel(*middle, {200, 103, 202, 107}, 1);
	assert_equal(true, arrow > beyond + 40, "the arrow is white where the script pointed");
}

// A recording ends when it is told to, from the thread the window's own work is done on: the recorder is waiting on that
// thread for a frame when it is told, so stopping must not wait for the frame the thread is no longer there to give.
static void should_stop_a_recording_that_waits_for_the_ui_thread()
{
	const auto path = test_temps.next_path(".mp4");

	screen_recording_request request;
	request.path = path;
	request.draw_pointer = false;

	const auto recording = start_window_recording(request, [] { return make_test_frame({160, 120}, 0, 0x30); });
	assert_equal(true, recording != nullptr, "a recording with no length starts");
	if (!recording) return;

	pump_ui(0.6, [&recording] { return recording->elapsed() > 0.5; });
	assert_equal(false, recording->is_finished(), "it goes on until it is stopped");
	assert_equal(true, recording->elapsed() > 0.2, "and its clock runs");

	// The next frame the recorder asks for is never given: this thread is in stop.
	const auto stopped_at = core::now();
	recording->stop();
	assert_equal(true, core::now() - stopped_at < 5.0, "stopping does not wait on the thread that stops it");
	recording->stop();
	assert_equal(true, recording->is_finished(), "it has finished");
	assert_equal(true, recording->summary().starts_with("Recorded"), "with what it recorded: " + recording->summary());

	const auto facts = read_movie_facts(path);
	assert_equal(true, facts.video_packets >= 10, "the second half of a second was written");
	assert_equal(true, platform::exists(screen_recording_markers_path(path)), "and its markers are beside it");
	platform::pump_ui_tasks();
}

// A window that gives no pixels is no window to record: the recording says so, and writes no movie.
static void should_report_a_recording_of_a_window_with_no_pixels()
{
	const auto path = test_temps.next_path(".mp4");

	screen_recording_request request;
	request.path = path;
	const auto recording = start_window_recording(request, [] { return core::surface_ptr{}; });
	assert_equal(true, recording != nullptr, "a recording starts");
	if (!recording) return;

	pump_ui(30.0, [&recording] { return recording->is_finished(); });

	recording->stop();
	assert_equal(true, recording->summary().starts_with("Recording failed"),
	             "it says it failed: " + recording->summary());
	assert_equal(false, platform::exists(path), "and no movie is written");
}

// The INI settings store's own saves, through libdesktop's Linux test seams.

static void should_commit_linux_ini_file_settings_after_durable_save()
{
	const auto settings_folder = test_temps.folder().combine("linux-ini-settings");
	platform::create_folder(settings_folder);
	const auto settings_path = settings_folder.combine_file("diffractor.ini");

	auto settings = platform::create_ini_file_settings(settings_folder);
	assert_equal(true, settings->write("test_section", "string_value", "original"), "initial write");

	for (const auto failure :
	     {platform::linux_settings_test_failure::after_open, platform::linux_settings_test_failure::after_write,
	      platform::linux_settings_test_failure::before_replace})
	{
		platform::test_linux_settings_failure(failure);
		assert_equal(false, settings->write("test_section", "string_value", "updated"), "failed write reports false");
		platform::test_linux_settings_failure(platform::linux_settings_test_failure::none);

		std::string same_instance;
		assert_equal(true, settings->read("test_section", "string_value", same_instance),
		             "same instance still has committed value");
		assert_equal("original", same_instance, "failed write does not publish uncommitted value");
		assert_equal(false, platform::exists(settings_folder.combine_file(".diffractor.ini.tmp")),
		             "failed write removes stage");

		const auto reopened = platform::create_ini_file_settings(settings_folder);
		std::string reopened_value;
		assert_equal(true, reopened->read("test_section", "string_value", reopened_value),
		             "reopened settings read committed value");
		assert_equal("original", reopened_value, "failed write preserves on-disk value");
		assert_equal(true, platform::exists(settings_path), "settings file remains present");
	}

	assert_equal(true, settings->write("test_section", "string_value", "updated"), "write succeeds after failures");
	const auto reopened = platform::create_ini_file_settings(settings_folder);
	std::string reopened_value;
	assert_equal(true, reopened->read("test_section", "string_value", reopened_value), "reopened updated value");
	assert_equal("updated", reopened_value, "successful write reaches disk");
}

static void should_skip_unchanged_linux_ini_file_settings()
{
	const auto settings_folder = test_temps.folder().combine("linux-ini-unchanged");
	platform::create_folder(settings_folder);
	auto settings = platform::create_ini_file_settings(settings_folder);

	platform::test_linux_reset_settings_save_count();
	assert_equal(true, settings->write("test_section", "string_value", "same"), "initial write");
	const auto saves_after_first = platform::test_linux_settings_save_count();
	assert_equal(true, saves_after_first > 0, "initial write saves");

	assert_equal(true, settings->write("test_section", "string_value", "same"), "unchanged write succeeds");
	assert_equal(saves_after_first, platform::test_linux_settings_save_count(), "unchanged write does not save");
}

static void should_commit_linux_ini_file_settings_from_owned_stage()
{
	const auto settings_folder = test_temps.folder().combine("linux-ini-owned-stage");
	platform::create_folder(settings_folder);
	auto first = platform::create_ini_file_settings(settings_folder);
	auto second = platform::create_ini_file_settings(settings_folder);

	assert_equal(true, first->write("test_section", "string_value", "original"), "initial write");

	bool nested = false;
	platform::test_linux_before_settings_replace = [&]
	{
		if (nested) return;
		nested = true;
		platform::test_linux_before_settings_replace = {};
		assert_equal(true, second->write("test_section", "string_value", "second"), "nested write");
	};

	const auto first_write = first->write("test_section", "string_value", "first");
	platform::test_linux_before_settings_replace = {};

	assert_equal(true, first_write, "outer write succeeds with its own stage");
	const auto reopened = platform::create_ini_file_settings(settings_folder);
	std::string value;
	assert_equal(true, reopened->read("test_section", "string_value", value), "reopened setting");
	assert_equal("first", value, "outer complete write wins with complete bytes");
}

// File operations as Linux makes them, some through libdesktop's Linux test seams.

static void should_report_linux_file_operation_errors()
{
	const platform::file_op_result collision{platform::file_op_result_code::already_exists};
	const platform::file_op_result failure{platform::file_op_result_code::failed};
	assert_equal(true, collision.failed(), "an existing destination is a failure");
	assert_equal(false, collision.format_error().empty(), "a collision cannot look like an empty success message");
	assert_equal(false, failure.format_error().empty(), "an unspecified failure still has a diagnostic");
}

static void should_reject_linux_folder_file_collisions()
{
	const auto root = test_temps.next_folder("linux-folder-collision");
	const auto file = root.combine_file("occupied");
	write_test_file(file, "not a directory");

	assert_equal(true, platform::create_folder(root.combine("occupied")).failed(),
	             "an existing file is not a successful mkdir");
	assert_equal("not a directory", read_test_file(file), "the colliding file is unchanged");

	const auto link = root.combine("dangling");
	std::filesystem::create_directory_symlink(platform::to_stream_path(root.combine("missing")),
	                                          platform::to_stream_path(link));
	assert_equal(true, platform::create_folder(link).failed(), "a dangling symlink is not a directory");
	assert_equal(true, platform::create_folder(root.combine("directory")).success(), "a new directory is created");
	assert_equal(true, platform::create_folder(root.combine("directory")).success(),
	             "an existing directory is accepted");
}

static void should_preserve_linux_directory_move_on_unsupported_no_replace()
{
	const auto root = test_temps.next_folder("linux-directory-move");
	const auto source = root.combine("source");
	const auto destination = root.combine("destination");
	assert_equal(true, platform::create_folder(source).success(), "source directory exists");
	write_test_file(source.combine_file("original.txt"), "original");

	platform::test_linux_move_file_failures({true, false});
	const core::scope_exit restore([] { platform::test_linux_clear_move_file_failures(); });
	const auto result = platform::move_file(source, destination);
	assert_equal(true, result.failed(), "unsupported atomic directory rename is a reported failure");
	assert_equal("original", read_test_file(source.combine_file("original.txt")), "source is retained");
	assert_equal(false, platform::exists(destination), "an unsafe fallback did not publish a destination");
}

static void should_refuse_linux_copy_identity_overwrites()
{
	const auto root = test_temps.next_folder("linux-copy-identity");
	const auto source = root.combine_file("source.bin");
	const auto alias = root.combine_file("alias.bin");
	const core::blob bytes = {1, 2, 3, 4};
	platform::blob_save_to_file(bytes, source);
	std::filesystem::create_hard_link(platform::to_stream_path(source), platform::to_stream_path(alias));

	const auto same_path = platform::copy_file(source, source, false, false);
	assert_equal(true, same_path.failed(), "copy to self fails");
	assert_equal(true, platform::blob_from_file(source) == bytes, "copy to self preserves source");

	const auto hard_link = platform::copy_file(source, alias, false, false);
	assert_equal(true, hard_link.failed(), "copy to hard-link alias fails");
	assert_equal(true, platform::blob_from_file(source) == bytes, "hard-link source bytes survive");
	assert_equal(true, platform::blob_from_file(alias) == bytes, "hard-link destination bytes survive");
}

static void should_report_linux_copy_flush_failures()
{
	const auto root = test_temps.next_folder("linux-copy-flush");
	const auto source = root.combine_file("source.bin");
	const auto destination = root.combine_file("destination.bin");
	const core::blob source_bytes = {9, 8, 7, 6, 5, 4};
	const core::blob original_destination = {1, 2, 3};
	platform::blob_save_to_file(source_bytes, source);
	platform::blob_save_to_file(original_destination, destination);

	platform::linux_copy_file_test_failures partial;
	partial.max_write_bytes = 2;
	partial.interrupt_first_write = true;
	platform::test_linux_copy_file_failures(partial);
	const auto partial_result = platform::copy_file(source, root.combine_file("partial.bin"), true, false);
	platform::test_linux_clear_copy_file_failures();
	assert_equal(true, partial_result.success(), "partial and interrupted writes complete");
	assert_equal(true, platform::blob_from_file(root.combine_file("partial.bin")) == source_bytes,
	             "partial write copy has every byte");

	platform::linux_copy_file_test_failures write_failure;
	write_failure.fail_write_after_calls = 0;
	platform::test_linux_copy_file_failures(write_failure);
	const auto write_result = platform::copy_file(source, destination, false, false);
	platform::test_linux_clear_copy_file_failures();
	assert_equal(true, write_result.failed(), "write failure is reported");
	assert_equal(true, platform::blob_from_file(destination) == original_destination,
	             "write failure preserves prior destination");

	platform::linux_copy_file_test_failures close_failure;
	close_failure.fail_destination_close = true;
	platform::test_linux_copy_file_failures(close_failure);
	const auto close_result = platform::copy_file(source, destination, false, false);
	platform::test_linux_clear_copy_file_failures();
	assert_equal(true, close_result.failed(), "late close failure is reported");
	assert_equal(true, platform::blob_from_file(destination) == original_destination,
	             "late close failure preserves prior destination");
}

static void should_claim_linux_auto_rename_destinations_atomically()
{
	const auto root = test_temps.next_folder("linux-auto-rename");
	const auto source_folder = root.combine("source");
	const auto target = root.combine("target");
	platform::create_folder(source_folder);
	platform::create_folder(target);

	const auto source = source_folder.combine_file("photo.txt");
	const core::blob source_bytes = {7};
	const core::blob competing_bytes = {3};
	platform::blob_save_to_file(source_bytes, source);

	bool competed = false;
	platform::test_linux_before_claim_file_path = [&](const core::file_path candidate)
	{
		if (!competed)
		{
			competed = true;
			platform::blob_save_to_file(competing_bytes, candidate);
		}
	};

	const auto result = platform::move_or_copy({source}, {}, target, false);
	platform::test_linux_before_claim_file_path = {};

	assert_equal(true, result.success(), "copy retries after a raced file candidate");
	assert_equal(1_z, result.created_files.files.size(), "one copied file is reported");
	assert_equal(true, result.created_files.files.front() != target.combine_file("photo.txt"),
	             "the raced name was not reported as copied");
	assert_equal(true, platform::blob_from_file(target.combine_file("photo.txt")) == competing_bytes,
	             "competing file bytes survive");
	assert_equal(true, platform::blob_from_file(result.created_files.files.front()) == source_bytes,
	             "reported file has source bytes");

	const auto replace_source = source_folder.combine_file("replace.txt");
	const auto replace_target = target.combine_file("replace.txt");
	platform::blob_save_to_file(source_bytes, replace_source);
	platform::blob_save_to_file(competing_bytes, replace_target);
	const auto replace = platform::move_or_copy({replace_source}, {}, target, false, true);
	assert_equal(true, replace.success(), "explicit replace still succeeds");
	assert_equal(true, platform::blob_from_file(replace_target) == source_bytes, "replace writes source bytes");
}

static void should_reject_linux_recursive_copy_into_descendant()
{
	const auto root = test_temps.next_folder("linux-descendant-copy");
	const auto source = root.combine("source");
	const auto child = source.combine("child");
	platform::create_folder(child);
	platform::blob_save_to_file(core::blob{1}, source.combine_file("photo.txt"));

	const auto result = platform::move_or_copy({}, {source}, child, false);
	assert_equal(true, result.failed(), "copy into descendant fails");
	assert_equal(false, platform::exists(child.combine("source")), "descendant target is not created");
	assert_equal(true, platform::exists(source.combine_file("photo.txt")), "source remains available");
}

static void should_delete_linux_directory_symlinks()
{
	const auto root = test_temps.next_folder("linux-delete-symlink");
	const auto source = root.combine("source");
	const auto target = root.combine("target");
	const auto link = source.combine("linked");
	platform::create_folder(source);
	platform::create_folder(target);
	platform::blob_save_to_file(core::blob{1}, source.combine_file("file.txt"));
	platform::blob_save_to_file(core::blob{2}, target.combine_file("target.txt"));
	std::filesystem::create_directory_symlink(platform::to_stream_path(target), platform::to_stream_path(link));

	const auto result = platform::delete_items({}, {source}, false);
	assert_equal(true, result.success(), std::format("delete succeeds ({})", result.format_error()));
	assert_equal(false, platform::exists(source), "source folder is removed");
	assert_equal(true, platform::exists(target.combine_file("target.txt")), "symlink target survives");
}

static void should_move_or_copy_linux_directory_symlinks()
{
	const auto root = test_temps.next_folder("linux-copy-symlink");
	const auto source = root.combine("source");
	const auto target = root.combine("target");
	const auto link_target = root.combine("linked-target");
	platform::create_folder(source);
	platform::create_folder(target);
	platform::create_folder(link_target);
	std::filesystem::create_directory_symlink(platform::to_stream_path(link_target),
	                                          platform::to_stream_path(source.combine("linked")));

	const auto result = platform::move_or_copy({}, {source}, target, false);
	assert_equal(true, result.success(), std::format("copy succeeds ({})", result.format_error()));
	assert_equal(1_z, result.created_files.folders.size(), "one folder reported");
	const auto copied_link = result.created_files.folders.front().combine("linked");
	assert_equal(true, std::filesystem::is_symlink(platform::to_stream_path(copied_link)),
	             "directory symlink is recreated");
	assert_equal(platform::to_stream_path(link_target).string(),
	             std::filesystem::read_symlink(platform::to_stream_path(copied_link)).string(),
	             "link target spelling is preserved");
}

static void should_move_or_copy_into_its_own_folder_with_auto_rename()
{
	const auto root = test_temps.next_folder("linux-copy-self-parent");
	const auto file = root.combine_file("photo.txt");
	const auto folder = root.combine("album");
	platform::blob_save_to_file(core::blob{7}, file);
	platform::create_folder(folder);
	platform::blob_save_to_file(core::blob{8}, folder.combine_file("inside.txt"));

	const auto file_result = platform::move_or_copy({file}, {}, root, false);
	assert_equal(true, file_result.success(), std::format("file copy succeeds ({})", file_result.format_error()));
	assert_equal(1_z, file_result.created_files.files.size(), "one copied file reported");
	assert_equal(true, file_result.created_files.files.front() != file, "copy uses a new file name");
	assert_equal(true, platform::blob_from_file(file_result.created_files.files.front()) == core::blob{7},
	             "copied file has the source bytes");

	const auto folder_result = platform::move_or_copy({}, {folder}, root, false);
	assert_equal(true, folder_result.success(), std::format("folder copy succeeds ({})", folder_result.format_error()));
	assert_equal(1_z, folder_result.created_files.folders.size(), "one copied folder reported");
	assert_equal(true, folder_result.created_files.folders.front() != folder, "copy uses a new folder name");
	assert_equal(true, platform::exists(folder_result.created_files.folders.front().combine_file("inside.txt")),
	             "copied folder has the source contents");
}

static void should_move_or_copy_stop_on_inner_linux_folder_collision()
{
	const auto root = test_temps.next_folder("linux-inner-collision");
	const auto source = root.combine("album");
	const auto target = root.combine("target");
	platform::create_folder(source);
	platform::create_folder(target);
	platform::blob_save_to_file(core::blob{5}, source.combine_file("inside.txt"));

	bool competed = false;
	platform::test_linux_before_copy_folder_file_path = [&](const core::file_path candidate)
	{
		if (!competed)
		{
			competed = true;
			platform::blob_save_to_file(core::blob{6}, candidate);
		}
	};

	const auto result = platform::move_or_copy({}, {source}, target, false);
	platform::test_linux_before_copy_folder_file_path = {};

	assert_equal(true, result.failed(), "inner collision fails the claimed tree");
	assert_equal(false, platform::exists(target.combine("album (2)")), "inner collision does not retry the top folder");
	assert_equal(true, platform::blob_from_file(target.combine("album").combine_file("inside.txt")) == core::blob{6},
	             "competing inner file survives");
}

static void should_move_linux_no_replace_without_renameat_or_links()
{
	const auto root = test_temps.next_folder("linux-move-fallback");
	const auto source = root.combine_file("source.txt");
	const auto destination = root.combine_file("destination.txt");
	const core::blob bytes = {4, 3, 2};
	platform::blob_save_to_file(bytes, source);

	platform::test_linux_move_file_failures({true, true});
	const auto result = platform::move_file(source, destination, true);
	platform::test_linux_clear_move_file_failures();

	assert_equal(true, result.success(), std::format("fallback move succeeds ({})", result.format_error()));
	assert_equal(false, platform::exists(source), "source is removed after the exclusive copy");
	assert_equal(true, platform::blob_from_file(destination) == bytes, "destination has source bytes");
}

static void should_refuse_or_preserve_linux_replace_permissions()
{
	const auto root = test_temps.next_folder("linux-copy-permissions");
	const auto source = root.combine_file("source.txt");
	const auto read_only = root.combine_file("read-only.txt");
	const auto private_file = root.combine_file("private.txt");
	const core::blob source_bytes = {9};
	const core::blob original_bytes = {1};
	platform::blob_save_to_file(source_bytes, source);
	platform::blob_save_to_file(original_bytes, read_only);
	platform::blob_save_to_file(original_bytes, private_file);

	namespace fs = std::filesystem;
	fs::permissions(platform::to_stream_path(read_only),
	                fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read, fs::perm_options::replace);
	const auto refused = platform::copy_file(source, read_only, false, false);
	assert_equal(true, refused.failed(), "read-only destination refuses replace");
	assert_equal(true, platform::blob_from_file(read_only) == original_bytes, "read-only destination bytes survive");

	fs::permissions(platform::to_stream_path(private_file), fs::perms::owner_read | fs::perms::owner_write,
	                fs::perm_options::replace);
	const auto replaced = platform::copy_file(source, private_file, false, false);
	assert_equal(true, replaced.success(), std::format("replace succeeds ({})", replaced.format_error()));
	const auto mode = fs::status(platform::to_stream_path(private_file)).permissions() & fs::perms::all;
	assert_equal(true, mode == (fs::perms::owner_read | fs::perms::owner_write),
	             "replace preserves destination permissions");
}

static void should_move_or_copy_reject_linux_destination_alias_inside_source()
{
	const auto root = test_temps.next_folder("linux-copy-alias-descendant");
	const auto source = root.combine("source");
	const auto nested = source.combine("a").combine("b");
	const auto target = root.combine("target-link");
	platform::create_folder(nested);
	platform::blob_save_to_file(core::blob{1}, source.combine_file("top.txt"));
	platform::blob_save_to_file(core::blob{2}, source.combine("a").combine_file("mid.txt"));
	std::filesystem::create_directory_symlink(platform::to_stream_path(nested), platform::to_stream_path(target));

	const auto result = platform::move_or_copy({}, {source}, target, false);
	assert_equal(true, result.failed(), "alias into source is rejected");
	assert_equal(false, platform::exists(nested.combine("source")), "copy does not create output inside source");
	assert_equal(true, platform::exists(source.combine_file("top.txt")), "source remains available");
}

void register_platform_linux_tests(view_state& /*state*/, test_registry& tests)
{
	tests.add("Should say Trash where Delete goes to the Trash"s, should_say_trash_where_delete_goes_to_the_trash);
	tests.add("Should offer no eject where the platform has none"s, should_offer_no_eject_where_the_platform_has_none);
	tests.add("Should offer no command whose service is a stand-in"s,
	          should_offer_no_command_whose_service_is_a_stand_in);
	tests.add("Should not export the symbols of its static libraries"s,
	          should_not_export_the_symbols_of_its_static_libraries);
	tests.add("Should find the drive of a folder by its path"s, should_find_the_drive_of_a_folder_by_its_path);
	tests.add("Should name a medium once where Import lists it"s, should_name_a_medium_once_where_import_lists_it);
	tests.add("Should offer movie writing on Linux"s, should_offer_movie_writing_on_linux);
	tests.add("Should refuse an impossible movie on Linux"s, should_refuse_an_impossible_movie_on_linux);
	tests.add("Should write a movie of AV1 and AAC"s, should_write_a_movie_of_av1_and_aac);
	tests.add("Should leave no file of an abandoned movie"s, should_leave_no_file_of_an_abandoned_movie);
	tests.add("Should hold a picture through a hole in the times"s, should_hold_a_picture_through_a_hole_in_the_times);
	tests.add("Should leave no file of a cancelled render"s, should_leave_no_file_of_a_cancelled_render);
	tests.add("Should record a window at a steady rate"s, should_record_a_window_at_a_steady_rate);
	tests.add("Should stop a recording that waits for the UI thread"s,
	          should_stop_a_recording_that_waits_for_the_ui_thread);
	tests.add("Should report a recording of a window with no pixels"s,
	          should_report_a_recording_of_a_window_with_no_pixels);
	// PLAT-010 - Linux INI writes published values before the file was durably replaced.
	tests.add("Should commit Linux INI file settings after durable save"s,
	          should_commit_linux_ini_file_settings_after_durable_save);
	// G21 review - unchanged settings values should not restage and fsync the whole file.
	tests.add("Should skip unchanged Linux INI file settings"s, should_skip_unchanged_linux_ini_file_settings);
	// G21 review - each settings save needs its own stage path.
	tests.add("Should commit Linux INI file settings from owned stage"s,
	          should_commit_linux_ini_file_settings_from_owned_stage);
	// PLAT-007 - Linux replacement copy truncated source/destination aliases before reading.
	tests.add("Should reject Linux folder file collisions"s, should_reject_linux_folder_file_collisions);
	tests.add("Should report Linux file operation errors"s, should_report_linux_file_operation_errors);
	tests.add("Should preserve Linux directory move on unsupported no replace"s,
	          should_preserve_linux_directory_move_on_unsupported_no_replace);
	tests.add("Should refuse Linux copy identity overwrites"s, should_refuse_linux_copy_identity_overwrites);
	// PLAT-007 - Linux copy ignored short writes and delayed close failures.
	tests.add("Should report Linux copy flush failures"s, should_report_linux_copy_flush_failures);
	// PLAT-008 - Linux auto-rename used a pre-check then an overwrite-capable copy.
	tests.add("Should move or copy by claiming Linux auto rename destinations atomically"s,
	          should_claim_linux_auto_rename_destinations_atomically);
	// PLAT-009 - Linux recursive folder copy could copy into its own destination.
	tests.add("Should move or copy reject Linux recursive copy into descendant"s,
	          should_reject_linux_recursive_copy_into_descendant);
	// G21 review - directory symlinks must be listed so delete can unlink them.
	tests.add("Should delete Linux directory symlinks"s, should_delete_linux_directory_symlinks);
	// G21 review - folder copy must not silently drop directory symlinks.
	tests.add("Should move or copy Linux directory symlinks"s, should_move_or_copy_linux_directory_symlinks);
	// G21 review - copying into the source's own parent should auto-rename, not fail on identity.
	tests.add("Should move or copy into its own folder with auto rename"s,
	          should_move_or_copy_into_its_own_folder_with_auto_rename);
	// G21 review - an inner collision belongs to the claimed tree, not the outer name picker.
	tests.add("Should move or copy stop on inner Linux folder collision"s,
	          should_move_or_copy_stop_on_inner_linux_folder_collision);
	// G21 review - filesystems without renameat2/link support still need a safe no-replace move.
	tests.add("Should move Linux no replace without renameat or links"s,
	          should_move_linux_no_replace_without_renameat_or_links);
	// G21 review - replacement copy must respect destination writeability and mode.
	tests.add("Should refuse or preserve Linux replace permissions"s,
	          should_refuse_or_preserve_linux_replace_permissions);
	// G21 review - containment checks must follow aliases into the source subtree.
	tests.add("Should move or copy reject Linux destination alias inside source"s,
	          should_move_or_copy_reject_linux_destination_alias_inside_source);
}
