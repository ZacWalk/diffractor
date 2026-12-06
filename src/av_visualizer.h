// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Adapts libdesktop's ui::audio_spectrum to Diffractor's audio_buffer stream.

#pragma once

#include "libdesktop/ui/audio_spectrum.h"

constexpr uint32_t FFT_BUFFER_SIZE_LOG = ui::audio_spectrum::fft_size_log;
constexpr uint32_t FFT_BUFFER_SIZE = ui::audio_spectrum::fft_size;

class av_visualizer
{
	ui::audio_spectrum _spectrum;

public:
	static constexpr int bar_count = ui::audio_spectrum::bar_count;
	using frame = ui::audio_spectrum::frame;

	av_visualizer() = default;

	void update(audio_buffer& buffer_in)
	{
		const auto* const data = std::bit_cast<const int16_t*>(buffer_in.data + buffer_in.start_pos);
		const auto used = _spectrum.update(data, buffer_in.used_bytes() / 4,
		                                   static_cast<int>(buffer_in.format.sample_rate), buffer_in.time);
		buffer_in.remove(static_cast<uint32_t>(used * 4));
	}

	size_t update(const int16_t* stereo, const size_t frames, const int sample_rate, const double time)
	{
		return _spectrum.update(stereo, frames, sample_rate, time);
	}

	static constexpr uint32_t min_sample_bytes() { return ui::audio_spectrum::min_sample_bytes; }

	bool step(const double time) { return _spectrum.step(time); }
	void clear() { _spectrum.clear(); }

	void render(const render::vertices_ptr& verts, const recti rect, const pointi offset, const float alpha,
	            const double /*time*/) const
	{
		_spectrum.render(verts, rect, offset, alpha);
	}

	static const std::array<int, bar_count + 1>& frequency_scale() { return ui::audio_spectrum::frequency_scale(); }
	static std::atomic<int>& frequency_scale_init_count() { return ui::audio_spectrum::frequency_scale_init_count(); }

	void test_push_frame(const frame& f) { _spectrum.test_push_frame(f); }
	frame test_current_frame() const { return _spectrum.test_current_frame(); }
};
