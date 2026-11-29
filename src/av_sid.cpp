// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SID tunes as audio the player plays like any other file: lib64's render read as PCM through the WAV
// stream, and described as the index describes the file.

#include "pch.h"
#include "av_sid.h"
#include "av_format.h"
#include "files.h"

namespace
{
	// A .sid file holds at most 64K of C64 memory and a 124-byte header, as the render reads it.
	constexpr size_t max_sid_file_bytes = 128 * 1024;

	// A tune's render as the player reads it: lib64's samples, and the file as the index describes it, read when the
	// render loads.
	class sid_pcm_render final : public pcm_audio_render<int16_t>
	{
	public:
		explicit sid_pcm_render(std::shared_ptr<lib64::host::sid_tune_render> render) : _render(std::move(render)) {}

		bool load() override
		{
			if (!_render->load()) return false;

			const auto bytes = platform::blob_head_from_file(_render->path(), max_sid_file_bytes);
			auto description = std::make_shared<const av_media_info>(files::scan_sid(bytes).to_info());
			core::exclusive_lock lock(_mutex);
			_description = std::move(description);
			return true;
		}

		rendered_audio_format format() const override { return {lib64::host::sid_sample_rate, 1}; }
		uint64_t sample_count() const override { return _render->sample_count(); }

		size_t read(const uint64_t first, int16_t* out, const size_t count) override
		{
			return _render->read(first, out, count);
		}

		core::file_path path() const override { return _render->path(); }

		void describe(av_media_info& info) const override
		{
			std::shared_ptr<const av_media_info> description;
			{
				core::shared_lock lock(_mutex);
				description = _description;
			}

			if (!description) return;

			const auto chip = lib64::host::sid_chip_name(_render->details().chip_8580);
			info.audio_codec = core::cache(chip);
			info.bitrate = 0;
			info.metadata = description->metadata;

			for (auto& st : info.streams)
			{
				if (st.type == av_stream_type::audio) st.codec = chip;
			}
		}

	private:
		const std::shared_ptr<lib64::host::sid_tune_render> _render;
		mutable core::mutex _mutex;
		_Guarded_by_(_mutex) std::shared_ptr<const av_media_info> _description;
	};
}

platform::file_ptr open_rendered_audio_stream(std::shared_ptr<lib64::host::sid_tune_render> render)
{
	return open_rendered_audio_stream(
		std::shared_ptr<pcm_audio_render<int16_t>>(std::make_shared<sid_pcm_render>(std::move(render))));
}
