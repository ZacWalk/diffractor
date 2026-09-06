// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Implements the Movie task view -- the timeline strip, the composed preview and its
// transport, the panel that edits the selected item, source frames and text screens, the measure of
// each clip's sound where a crossfade brings it in, and the project I/O and render workers shared with
// the command line. The document's rules live in model_movie.

#include "pch.h"
#include "view_movie.h"

#include "app_commands.h"
#include "app_text.h"
#include "app_util.h"
#include "av_format.h"
#include "av_movie_writer.h"
#include "av_sid.h"
#include "files.h"
#include "model_index.h"
#include "ui_elements.h"
#include "view_movie_audio.h"
#include "libdesktop/ui/list_selection.h"

namespace
{
	constexpr int timeline_tile_cx = 96;
	constexpr int timeline_tile_cy = 72;
	// One frame, larger than the two ends it replaced, because judging a cut from a thumbnail is the
	// thing this control exists to stop.
	constexpr int trim_frame_cy = 120;
	constexpr double frame_step_seconds = movie_frame_step_seconds;
	// Bounded by bytes, not by count: one preview frame at 4K is 33 MB and sixty thumbnails are less
	// than one of them, so a count would either thrash the strip or hold half a gigabyte.
	constexpr size_t max_cached_bytes = 64 * 1024 * 1024;
	// Deep enough to hold every visible thumbnail plus the two the preview mixes.
	constexpr size_t max_queued_requests = 64;

	// Slots that keep a decoder open. Two for the frame the movie composes, because a crossfade
	// mixes exactly two clips; two more for the ends of a trim, which are two distant positions in
	// one file and would otherwise seek over each other on a single decoder.
	constexpr size_t slot_frame_a = 0;
	constexpr size_t slot_frame_b = 1;
	constexpr size_t slot_trim_in = 2;
	constexpr size_t slot_trim_out = 3;
	constexpr size_t slot_count = 4;

	// Peak audio levels measured across a source. One bar per 20 ms of a ten-minute clip is finer
	// than any track can draw; this is enough that a spoken word is still a visible bump.
	constexpr int audio_peak_buckets = 1024;

	// The size of the frame a Short's backdrop is made from while a video plays in the preview: the backdrop is
	// a sixteenth of the frame's size, so more would be decoded for nothing.
	constexpr int movie_backdrop_source_dim = 256;

	// How far a preview session may sit from the position the movie wants before it is seeked. A
	// session already walking towards that position arrives sooner than a seek would, and one that
	// re-seeks every frame is exactly the slideshow the read-ahead exists to stop.
	constexpr double preview_seek_tolerance = 0.5;

	// How far ahead the clip a transition is about to bring in is opened. Long enough to cover an
	// open, a seek and the first decode, so the crossfade begins with two pictures.
	constexpr double preview_preopen_seconds = 1.5;

	// Seconds of mixed sound kept ahead of the playhead: long enough that a paint or a layout
	// cannot starve the endpoint, short enough that a setting changed during playback is heard soon.
	// A seek restarts the sound, so this is never heard as the position the user has just left.
	constexpr double preview_audio_lead = 0.5;
	constexpr double preview_audio_chunk = 0.05;
	// The endpoint's ring. The mixer refills it from the UI tick rather than from a thread waiting on
	// the device, so it must outlast the gap between two ticks with room for the whole lead: the
	// engine's own minimum is a device period or two, and the preview stuttered on every tick.
	constexpr double preview_audio_ring_seconds = 1.0;
	// How long the picture waits for its sound when playback starts or jumps. Longer than a window
	// takes to read, so a start is not silent; short enough that a busy reader cannot freeze it.
	constexpr double preview_audio_max_priming = 1.5;
	// Each window is read in one task; shorter ones start sooner. The overlap lets a chunk that
	// straddles the boundary read from one buffer.
	constexpr double preview_audio_window_seconds = 10.0;
	constexpr double preview_audio_window_overlap = 1.0;
	// Where the playhead's next sound is asked for, ahead of where it is mixed. Two points, so a run
	// of clips shorter than the reach is still read before each is heard.
	constexpr double preview_audio_prefetch_near = 1.5;
	constexpr double preview_audio_prefetch_far = 3.0;
	constexpr double movie_audio_cache_seconds = 30.0;
	constexpr double movie_audio_overlap_seconds = 2.0;
	// The mixer works in stereo 16-bit, because that is what a clip buffer is. The endpoint may want
	// float, or more channels; this is the only place that difference is expressed. Channels past
	// the second are silent rather than a copy of the front pair, which would place a stereo mix in
	// the middle of a surround field.
	void write_device_samples(uint8_t* const dest, const std::vector<int32_t>& mixed, const uint32_t channels,
	                          const prop::audio_sample_t format)
	{
		const auto frames = mixed.size() / 2;

		for (size_t f = 0; f < frames; ++f)
		{
			for (uint32_t ch = 0; ch < channels; ++ch)
			{
				const auto index = f * channels + ch;
				const auto value = ch < 2 ? std::clamp(mixed[f * 2 + ch], -32768, 32767) : 0;

				switch (format)
				{
				case prop::audio_sample_t::signed_float:
					std::bit_cast<float*>(dest)[index] = static_cast<float>(value) / 32768.0f;
					break;
				case prop::audio_sample_t::signed_16bit:
					std::bit_cast<int16_t*>(dest)[index] = static_cast<int16_t>(value);
					break;
				case prop::audio_sample_t::signed_32bit: std::bit_cast<int32_t*>(dest)[index] = value << 16; break;
				default: break;
				}
			}
		}
	}

	double quantize(const double time)
	{
		return std::round(time / frame_step_seconds) * frame_step_seconds;
	}

	std::string format_clock(const double seconds)
	{
		// std::max answers 0 for a NaN, and the upper bound keeps the conversion defined for a
		// duration no clock can show.
		const auto total = static_cast<int>(
			std::min(std::max(0.0, seconds), static_cast<double>(std::numeric_limits<int>::max())));
		return std::format("{}:{:02}", total / 60, total % 60);
	}

	// Movie takes photos, videos and audio files and nothing else, wherever they come from.
	std::vector<core::file_path> media_paths(const df::item_set& items)
	{
		std::vector<core::file_path> result;

		for (const auto& i : items.items())
		{
			if (!is_movie_source(i->file_type())) continue;
			result.emplace_back(i->path());
		}

		return result;
	}

	// The same rule as the Add dialog's filter: every extension of every type Movie takes.
	std::string movie_source_patterns()
	{
		std::string result;

		for (const auto* const type : all_file_types())
		{
			if (!is_movie_source(type)) continue;

			for (const auto part : core::split(type->extension, false, [](const char c) { return c == ','; }))
			{
				const auto extension = core::trim(part);
				if (extension.empty()) continue;

				if (!result.empty()) result += ';';
				result += "*.";
				result += extension;
			}
		}

		return result;
	}

	struct audio_window
	{
		double start = 0;
		double end = 0;
	};

	// The stretch of an item's sound the preview reads to hear `sound_time`. Windows start on whole multiples
	// of the window length from where the sound begins, so every caller asking about one moment names the same
	// window and finds it already read.
	audio_window preview_audio_window(const movie_sound& sound, const double sound_time)
	{
		const auto offset = std::max(0.0, sound_time - sound.start);
		const auto start = sound.start +
		                   std::floor(offset / preview_audio_window_seconds) * preview_audio_window_seconds;
		return {start, std::min(sound.end, start + preview_audio_window_seconds + preview_audio_window_overlap)};
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The source frames.
//
// Two kinds of answer, because they are two different jobs. A strip thumbnail is one frame of one
// clip, wanted once and then kept, so it opens the file, takes its frame and closes it. A preview
// frame is the next frame of a clip that is playing, so it comes off a decoder that stays open and
// walks forward; reopening and seeking the file for every 40 ms step is what makes a preview a
// slideshow with nothing on it.
//
// One decode at a time, off the UI thread, latest wins. Everything published comes back through
// queue_ui and is checked against the generation it was asked under, so a frame decoded for a
// superseded scrub is dropped rather than drawn over the settled one.
///////////////////////////////////////////////////////////////////////////////////////////////////

struct movie_frame_key
{
	core::file_path path;
	int time_ms = 0;
	int max_dim = 0;
	// The tune of a SID file, which is a source of its own.
	int song = 0;
	// An audio clip's picture drawn upright, as a Short shows it, rather than landscape.
	bool upright = false;

	bool operator==(const movie_frame_key& other) const
	{
		return time_ms == other.time_ms && max_dim == other.max_dim && song == other.song && upright == other.upright &&
		       path == other.path;
	}
};

// Every input the decoded frame depends on is in the key: a key that omitted the size would serve
// the timeline's thumbnail to the preview.
struct movie_frame_key_hash
{
	size_t operator()(const movie_frame_key& k) const noexcept
	{
		return core::ihash{}(k.path) ^ (static_cast<size_t>(k.time_ms) * 2654435761u) ^ (k.max_dim * 40503u) ^
		       (static_cast<size_t>(k.song) * 97u) ^ (k.upright ? 0x5bd1e995u : 0u);
	}
};

// The decoders the preview slots keep open, and for an audio clip the pictures drawn in its place. Reached
// through a shared_ptr, but only ever touched from inside a task on the render queue, which one thread serves:
// tasks there run one after another, so this is single-context state and needs no lock of its own.
class movie_slot_decoders
{
public:
	core::const_surface_ptr frame(const size_t slot, const core::file_path path, const int song, const double time,
	                              const int max_dim, const double tolerance, const bool upright)
	{
		if (slot >= _decoders.size()) return {};

		// An audio clip has no frames to decode. Its pictures are drawn, carrying on from the slot's last.
		if (is_movie_audio(path))
		{
			_decoders[slot].reset();

			auto& frames = _audio[slot];
			if (!frames || frames->path() != path || frames->song() != song)
				frames = std::make_unique<movie_audio_frames>(path, song);
			return frames->frame(time, {max_dim, max_dim}, {}, upright ? movie_short_extent : movie_audio_extent);
		}

		_audio[slot].reset();
		auto& decoder = _decoders[slot];

		if (!decoder || decoder->path() != path)
		{
			decoder.reset();

			auto opened = std::make_unique<av_format_decoder>();
			if (!opened->open(path, media_intent::thumbnail)) return {};

			// Threaded, and video only: this walks whole groups of pictures forward and never wants
			// the audio, which the level indicator measures on its own decoder.
			opened->init_streams(-1, -1, false, true, true);
			if (!opened->has_video()) return {};

			decoder = std::move(opened);
		}

		core::surface_ptr surface;

		// The slack is half a frame of the clip's own, so the frame decoded is the nearest one: a fixed
		// step wider than a frame let a high-rate clip answer with its neighbour.
		if (!decoder->extract_frame_at(surface, {max_dim, max_dim}, time, tolerance)) return {};

		return upright_movie_frame(surface);
	}

	void close()
	{
		for (auto& decoder : _decoders) decoder.reset();
		for (auto& frames : _audio) frames.reset();
	}

private:
	std::array<std::unique_ptr<av_format_decoder>, slot_count> _decoders;
	std::array<std::unique_ptr<movie_audio_frames>, slot_count> _audio;
};

// The frames and sound levels the strip, the trim control and the preview draw, decoded on workers. The view owns it.
class movie_source_cache final
{
public:
	explicit movie_source_cache(view_state& s) : _state(s), _decoders(std::make_shared<movie_slot_decoders>()) {}

	~movie_source_cache()
	{
		if (_peaks_cancel) _peaks_cancel->store(true);
	}

	// The controls panel is a separate window with its own frame, so invalidating the view does not
	// repaint it. Set by the owning view, and called on the UI thread as each answer lands.
	std::function<void()> on_answered;

	// Answers from the cache when it can, and asks for the frame when it cannot. A miss returns
	// null and the caller draws nothing there until the answer arrives and invalidates the view.
	// `urgent` marks the frame the user is looking at, which jumps the queue of thumbnails behind it.
	core::const_surface_ptr fetch(const core::file_path path, const int song, const bool is_photo, const double time,
	                              const int max_dim, const bool urgent = false)
	{
		if (path.is_empty() || max_dim <= 0) return {};

		const movie_frame_key key{path, is_photo ? 0 : static_cast<int>(std::lround(quantize(time) * 1000)), max_dim,
		                          song};

		if (const auto found = _cache.find(key); found != _cache.end())
		{
			touch(key);
			return found->second;
		}

		// A frame that could not be decoded is not asked for again. Without this a source that has
		// moved, or one frame a codec refuses, starts a fresh decode on every paint forever.
		if (_failed.contains(key)) return {};

		request({key, is_photo, no_slot}, urgent);
		return {};
	}

	// The frame one slot should draw. The slot keeps the last frame it was given and answers with
	// that until the one asked for arrives, so a preview waiting on a decode holds its picture
	// instead of blinking to black between frames. `period` is one frame of the clip's source: a slot
	// shows the frame at the time asked, so it is keyed to the millisecond and decoded to the nearest.
	// `upright` draws an audio clip as a Short shows it.
	core::const_surface_ptr slot_frame(const size_t slot, const core::file_path path, const int song,
	                                   const bool is_photo, const double time, const int max_dim, const double period,
	                                   const bool upright = false)
	{
		if (slot >= _slots.size() || path.is_empty() || max_dim <= 0) return {};

		auto& state = _slots[slot];

		// A slot that has moved to another clip must not go on showing the last one: at a cut that
		// draws the wrong source for as long as the decode takes.
		if (state.path != path || state.song != song)
		{
			state.path = path;
			state.song = song;
			state.shown = {};
			state.surface.reset();
		}

		if (is_photo)
		{
			// A photo is one frame however long it is held, and the strip wants the same one, so it
			// comes from the shared cache -- but the slot holds on to it once it has it. Two preview
			// photos in a crossfade on a large display outweigh the cache's whole budget, and each one
			// arriving evicted the other, which the next paint decoded again, for ever.
			const movie_frame_key key{path, 0, max_dim};
			if (state.shown == key && is_valid(state.surface)) return state.surface;

			if (auto surface = fetch(path, 0, true, 0, max_dim, true); is_valid(surface))
			{
				state.shown = key;
				state.surface = std::move(surface);
			}

			return state.surface;
		}

		const movie_frame_key key{path, static_cast<int>(std::lround(time * 1000)), max_dim, song,
		                          upright && is_movie_audio(path)};

		if (state.shown == key && is_valid(state.surface)) return state.surface;

		// The same refusal the strip's frames get, and for the same reason: a paused preview on a
		// frame that cannot be decoded would otherwise start a decode on every refresh.
		if (_failed.contains(key)) return state.surface;

		request({key, false, slot, period / 2}, true);
		return state.surface;
	}

	// Peak audio levels across the whole of `path` - a SID file's tune - empty while they are being measured, and
	// empty for a file that carries no audio. Measured once per source and kept, because the control that draws
	// them repaints on every pointer move.
	const std::vector<uint8_t>& audio_peaks(const core::file_path path, const int song)
	{
		static const std::vector<uint8_t> none;

		if (path.is_empty()) return none;

		const movie_frame_key source{path, 0, 0, song};
		if (const auto found = _peaks.find(source); found != _peaks.end()) return found->second;

		if (!(_peaks_source == source)) request_peaks(source);
		return none;
	}

	void clear()
	{
		++_generation;
		_cache.clear();
		_order.clear();
		_bytes = 0;
		_queue.clear();
		_in_flight = false;
		_failed.clear();
		_peaks.clear();
		cancel_peaks();

		for (auto& slot : _slots) slot = {};

		// The decoders belong to the worker, so they are closed there. One thread serves that queue,
		// so this lands after any decode already running and before any that follows.
		_state.queue_async(async_queue::render, [decoders = _decoders] { decoders->close(); });
	}

private:
	static constexpr size_t no_slot = std::numeric_limits<size_t>::max();

	struct request_state
	{
		movie_frame_key key;
		bool is_photo = false;
		// Which slot asked, or no_slot for a strip thumbnail. A slot request decodes on the decoder
		// that slot keeps open, and supersedes any earlier request from the same slot: a preview
		// wants the newest frame, never a backlog of the ones it has already gone past.
		size_t slot = no_slot;
		// How far from the time asked a slot's frame may be: half a frame of the clip's own.
		double tolerance = 0;
		// Asked for by what the user is looking at, so it jumps the queue and is the last dropped.
		bool urgent = false;
	};

	struct slot_state
	{
		core::file_path path;
		int song = 0;
		movie_frame_key shown;
		core::const_surface_ptr surface;
	};

	void touch(const movie_frame_key& key)
	{
		std::erase(_order, key);
		_order.emplace_back(key);
	}

	void publish(const request_state& req, core::const_surface_ptr surface, const uint64_t generation)
	{
		// The key carries every input the frame depends on, so a decoded frame is never wrong and is
		// always worth keeping -- only a cache that has since been cleared refuses it.
		const auto decision = decide_movie_frame_cache_completion(_generation, generation, !_queue.empty());
		if (!decision.accept) return;

		if (decision.clear_in_flight) _in_flight = false;

		if (is_valid(surface))
		{
			if (req.slot < _slots.size())
			{
				auto& state = _slots[req.slot];

				// The slot may have moved to another clip while this was decoding, and a frame of
				// the clip it left is not an answer to what it is asking now.
				if (state.path == req.key.path && state.song == req.key.song)
				{
					state.shown = req.key;
					state.surface = std::move(surface);
				}
			}
			else
			{
				const auto existing = _cache.find(req.key);
				const auto replaced = existing != _cache.end() && existing->second ? existing->second->size() : 0_z;
				_bytes = movie_cache_bytes_after_store(_bytes, replaced, surface->size());
				_cache.insert_or_assign(req.key, std::move(surface));
				touch(req.key);

				while (_bytes > max_cached_bytes && _order.size() > 1)
				{
					const auto oldest = _order.front();

					if (const auto found = _cache.find(oldest); found != _cache.end())
					{
						_bytes -= std::min(_bytes, found->second->size());
						_cache.erase(found);
					}

					_order.erase(_order.begin());
				}
			}

			_state.invalidate_view(view_invalid::view_redraw);
			if (on_answered) on_answered();
		}
		else
		{
			_failed.emplace(req.key);
		}

		if (decision.dispatch_next && !_queue.empty())
		{
			const auto next = _queue.front();
			_queue.erase(_queue.begin());
			start(next);
		}
	}

	void request(request_state req, const bool urgent)
	{
		req.urgent = urgent;

		// Latest wins, per slot. A playing movie asks for twenty-five frames a second; queueing them
		// would build a backlog the preview then plays out long after the playhead has left.
		if (req.slot != no_slot)
		{
			std::erase_if(_queue, [&req](const request_state& q) { return q.slot == req.slot; });
		}

		if (!_in_flight)
		{
			start(req);
			return;
		}

		if (req.slot == no_slot && std::find_if(_queue.begin(), _queue.end(), [&req](const request_state& q)
		{ return q.key == req.key; }) != _queue.end())
		{
			return;
		}

		// A single pending slot meant a strip of twenty clips asked for twenty frames per paint and
		// kept only the last, so the thumbnails filled in one erratic tile at a time.
		if (urgent) _queue.insert(_queue.begin(), req);
		else _queue.emplace_back(req);

		// Full, the oldest thumbnail makes room. It was asked for by a paint the strip has since scrolled
		// away from; dropping the newest instead kept every tile now on screen blank until the
		// backlog of ones that were not had decoded.
		if (_queue.size() > max_queued_requests)
		{
			const auto oldest = std::ranges::find_if(_queue, [](const request_state& q) { return !q.urgent; });
			_queue.erase(oldest != _queue.end() ? oldest : std::prev(_queue.end()));
		}
	}

	void start(const request_state& req)
	{
		_in_flight = true;

		const auto generation = _generation;
		const auto decoders = _decoders;
		auto decoded = _scope.guard([this, req, generation](core::const_surface_ptr surface)
		{ publish(req, std::move(surface), generation); });

		_state.queue_async(async_queue::render, [decoded = std::move(decoded), req, decoders, &s = _state]
		{
			auto surface = req.slot == no_slot
			                   ? decode(req.key, req.is_photo)
			                   : decoders->frame(req.slot, req.key.path, req.key.song, req.key.time_ms / 1000.0,
			                                     req.key.max_dim, req.tolerance, req.key.upright);

			s.queue_ui([decoded, surface = std::move(surface)]() mutable { decoded(std::move(surface)); });
		});
	}

	// The work queue, not the render or the load queue: measuring reads a whole file, which takes
	// seconds, and the preview's frames must not wait behind it on the first, nor Save, the probe and
	// the preview's sound -- and the Items view's media, once Movie is left -- on the second.
	//
	// The level track is drawn for one clip at a time, so asking for another clip's levels cancels the
	// scan for the last where it stands, rather than letting it read a file nobody is looking at. A source is a
	// file, and for a SID file one of its tunes.
	void request_peaks(const movie_frame_key& source)
	{
		cancel_peaks();

		const auto generation = _generation;
		const auto cancelled = std::make_shared<std::atomic_bool>(false);
		auto measured = _scope.guard(
			[this, source, generation, cancelled](std::vector<uint8_t> peaks, const bool completed)
		{ publish_peaks(source, std::move(peaks), generation, cancelled, completed); });

		_peaks_source = source;
		_peaks_cancel = cancelled;

		_state.queue_async(async_queue::work, [measured = std::move(measured), source, cancelled, &s = _state]
		{
			std::vector<uint8_t> peaks;
			const core::cancel_token token(*cancelled);
			av_format_decoder decoder;

			if (!token.is_cancelled() && open_movie_audio(decoder, source.path, media_intent::playback, source.song))
			{
				decoder.init_streams(-1, -1, false, false, false);
				peaks = decoder.extract_audio_peaks(audio_peak_buckets, token);
			}

			const auto completed = !token.is_cancelled();

			s.queue_ui([measured, completed, peaks = std::move(peaks)]() mutable
			{ measured(std::move(peaks), completed); });
		});
	}

	void cancel_peaks()
	{
		if (_peaks_cancel) _peaks_cancel->store(true);
		_peaks_cancel.reset();
		_peaks_source = {};
	}

	void publish_peaks(const movie_frame_key& source, std::vector<uint8_t> peaks, const uint64_t generation,
	                   const std::shared_ptr<std::atomic_bool>& request, const bool completed)
	{
		// A file with no audio answers with an empty result, and that answer is kept: without it the
		// next paint would ask again, and every paint after that.
		const auto decision = decide_movie_peak_completion(_generation, generation, request == _peaks_cancel,
		                                                   completed);
		if (!decision.accept) return;

		if (decision.clear_pending)
		{
			_peaks_cancel.reset();
			_peaks_source = {};
		}

		if (!decision.store) return;

		_peaks.insert_or_assign(source, std::move(peaks));
		_state.invalidate_view(view_invalid::view_redraw);
		if (on_answered) on_answered();
	}

	static core::const_surface_ptr decode(const movie_frame_key& key, const bool is_photo)
	{
		const sizei max_dim{key.max_dim, key.max_dim};

		if (is_photo)
		{
			const auto loaded = files{}.load(key.path, true);
			return loaded.success ? upright_movie_frame(loaded.to_surface(max_dim)) : nullptr;
		}

		if (is_movie_audio(key.path))
		{
			return movie_audio_frames(key.path, key.song).frame(key.time_ms / 1000.0, max_dim);
		}

		av_format_decoder decoder;
		if (!decoder.open(key.path, media_intent::thumbnail)) return {};

		// open() only reads the container. Without this there is no video context, and every decode
		// below answers false with no error -- which is exactly a blank strip and a blank preview.
		decoder.init_streams(-1, -1, false, true, false);

		const auto duration = decoder.end_time() - decoder.start_time();
		if (duration <= 0) return {};

		core::surface_ptr surface;
		const auto wanted = std::clamp(key.time_ms / 1000.0, 0.0, duration);

		return decoder.extract_thumbnail(surface, max_dim, wanted, duration, true, 0.0) ? upright_movie_frame(surface)
		                                                                                : nullptr;
	}

	view_state& _state;
	std::shared_ptr<movie_slot_decoders> _decoders;
	core::hash_map<movie_frame_key, core::const_surface_ptr, movie_frame_key_hash> _cache;
	core::hash_set<movie_frame_key, movie_frame_key_hash> _failed;
	// By source: a file, or a tune of a SID file, keyed with no time or size.
	core::hash_map<movie_frame_key, std::vector<uint8_t>, movie_frame_key_hash> _peaks;
	// The one source whose levels are being measured, and the flag that cancels that scan. The flag is
	// shared with the scan, which outlives this object's interest in it.
	movie_frame_key _peaks_source;
	std::shared_ptr<std::atomic_bool> _peaks_cancel;
	std::array<slot_state, slot_count> _slots;
	std::vector<movie_frame_key> _order;
	std::vector<request_state> _queue;
	size_t _bytes = 0;
	uint64_t _generation = 0;
	bool _in_flight = false;
	// What the workers decode reaches the cache only while it lives.
	platform::ui_scope _scope;
};

///////////////////////////////////////////////////////////////////////////////////////////////////
// The timeline.
//
// This is the document, not a view of the selection: the order is meaningful, a source may appear
// twice, and removing a tile removes it from the movie. That is why it is not the selector strip.
///////////////////////////////////////////////////////////////////////////////////////////////////

class movie_timeline_element final : public view_element
{
public:
	movie_timeline_element(view_state& s, movie_view& view) :
		view_element(view_element_style::can_invoke), _state(s), _view(view)
	{
		padding = {4, 4};
	}

	sizei measure(render::measure_context& mc, const int cx) const override
	{
		// The scrollbar's row is always reserved, so a timeline that grows past the width does not
		// push the strip, and the preview above it, upwards.
		return {cx, core::round(timeline_tile_cy * mc.scale_factor) + mc.padding2 * 3 +
		                mc.text_line_height(render::font_face::dialog) + scrollbar_row_cy(mc)};
	}

	void layout(render::measure_context& mc, const recti bounds_in) override
	{
		bounds = bounds_in;

		// Hit testing has to use the device metrics the tiles were laid out with. Recomputing them
		// from a nominal scale of 1 put every hit one tile out on any display above 100%.
		const auto chrome_cy = mc.padding2 * 3 + mc.text_line_height(render::font_face::dialog) + scrollbar_row_cy(mc);
		const auto min_tile_cy = core::round(40 * mc.scale_factor);
		_tile_cy = std::max(min_tile_cy, bounds_in.height() - chrome_cy);
		_tile_cx = core::mul_div(_tile_cy, timeline_tile_cx, timeline_tile_cy);
		_pad = mc.padding2;
		_scale = mc.scale_factor;
		_scrollbar_cy = scrollbar_row_cy(mc);

		if (_pending_reveal)
		{
			const auto index = *_pending_reveal;
			_pending_reveal.reset();
			reveal(index);
		}

		clamp_scroll();
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto& project = _view.project();
		const auto r = bounds.offset(element_offset);

		dc.draw_rect(r, core::color(ui::style::colors.group_background, dc.colors.alpha));

		const auto text_cy = dc.text_line_height(render::font_face::dialog);
		const auto playing_index = clip_at_playhead();
		const auto dragging = _drag_from >= 0 && _drag_to >= 0;

		_drawn.clear();

		{
			// A tile scrolled part way out of the strip is cut at the strip's edge rather than drawn
			// over the margin beside it.
			const render::scoped_clip strip_clip(dc, r);

			for (size_t i = 0; i < project.size(); ++i)
			{
				const auto tile = tile_bounds(i, r);
				if (tile.right < r.left || tile.left > r.right) continue;

				const auto& clip = project.clips()[i];
				const auto is_focus = i == project.current();
				const auto is_selected = project.is_selected(i);

				// Selection is the set a command acts on; focus is the one the panel describes. They
				// are drawn differently because they are different facts: the selection as every list's is,
				// muted while the keyboard is elsewhere, and dimmed while it is dragged.
				const auto tile_alpha = dc.colors.alpha * (dragging && is_selected ? 0.5f : 1.0f);
				dc.draw_rect(tile, is_selected ? ui::selection_fill(dc.frame_has_focus).aa(tile_alpha)
				                               : core::color(ui::style::colors.dialog_background, tile_alpha));

				draw_thumbnail(dc, clip, i, tile.inflate(-dc.padding1));

				// A caption is shown under its clip's picture, as a storyboard shows one: its first line,
				// on a band dark enough to read over any thumbnail.
				if (!clip.is_text && !clip.text.empty())
				{
					const auto inner = tile.inflate(-dc.padding1);
					const recti band{inner.left, std::max(inner.top, inner.bottom - text_cy), inner.right,
					                 inner.bottom};
					const auto line = std::string_view(clip.text).substr(0, clip.text.find('\n'));

					dc.draw_rect(band, core::color(0, dc.colors.alpha * 0.6f));
					dc.draw_text(line, band.inflate(-dc.padding1, 0), render::font_face::dialog,
					             render::text_style::single_line_center, core::color(1.0f, 1.0f, 1.0f, dc.colors.alpha),
					             {});
				}

				if (is_focus)
				{
					// Focus is one clip and the selection is a set, so focus is the keyboard's ring round the
					// selected fill rather than another fill: the ring that marks where the keyboard is everywhere.
					draw_keyboard_ring(dc, tile);
				}

				if (static_cast<int>(i) == playing_index)
				{
					const auto play_clr = core::color(ui::style::colors.important_background, dc.colors.alpha);
					const recti bar{tile.left, tile.bottom - dc.padding1, tile.right, tile.bottom};
					dc.draw_rect(bar, play_clr);
				}

				const recti label{tile.left, tile.bottom, tile.right, tile.bottom + text_cy};
				const auto text = clip.is_trimmed() ? std::format("{} *", format_clock(clip.duration()))
				                                    : format_clock(clip.duration());

				dc.draw_text(text, label, render::font_face::dialog, render::text_style::single_line_center,
				             core::color(dc.colors.foreground, dc.colors.alpha), {});
			}

			const auto marker = dragging ? std::optional<int>(_drag_to) : _external_drop_to;

			if (marker)
			{
				const auto x = r.left + _pad + *marker * (_tile_cx + _pad) - _pad / 2 - _scroll;
				dc.draw_rect({x - 1, r.top + _pad, x + 2, r.top + _pad + _tile_cy},
				             core::color(dc.colors.foreground, dc.colors.alpha));
			}
		}

		// The same track, thumb and marks the selector strip draws, so a strip that runs off the side reads the same
		// way in every view: each selected clip is marked where the thumb's centre is while it is in the middle.
		if (can_scroll())
		{
			const auto track = scrollbar_bounds().offset(element_offset);
			const auto thumb = scrollbar_thumb_bounds().offset(element_offset);
			dc.draw_rounded_rect(track, core::color(dc.colors.foreground, dc.colors.alpha * 0.15f), track.height() / 2);
			dc.draw_rounded_rect(thumb, core::color(dc.colors.foreground, dc.colors.alpha * 0.55f), thumb.height() / 2);

			std::vector<int> centres;
			for (size_t i = 0; i < project.size(); ++i)
			{
				if (project.is_selected(i))
					centres.push_back(_pad + static_cast<int>(i) * (_tile_cx + _pad) + _tile_cx / 2);
			}

			const auto row = scrollbar_row().offset(element_offset);
			const auto mark_clr = core::color(ui::style::colors.view_selected_background, dc.colors.alpha);
			for (const auto& mark :
			     ui::scroll_mark_bounds({track.left, row.top, track.right, row.bottom}, thumb.width(), bounds.width(),
			                            content_width(), centres, std::max(2, _scrollbar_cy / 5), true))
			{
				dc.draw_rect(mark, mark_clr);
			}
		}

		prune_textures();
	}

	// Which tile the point is over, or -1 when it is past the last one or on the scrollbar.
	int hit(const pointi loc) const
	{
		if (!bounds.contains(loc) || (can_scroll() && loc.y >= tiles_bottom())) return -1;

		const auto offset = loc.x - (bounds.left + _pad) + _scroll;
		if (offset < 0) return -1;

		const auto index = offset / std::max(1, _tile_cx + _pad);
		return index < static_cast<int>(_view.project().size()) ? index : -1;
	}

	// The current clip's tile as much of it as the strip shows; empty when none of it is.
	recti current_tile_bounds() const
	{
		const auto& project = _view.project();
		if (project.size() == 0) return {};

		const auto tile = tile_bounds(project.current(), bounds);
		return tile.intersects(bounds) ? tile.intersection(bounds) : recti{};
	}

	// How many clips the strip shows at once: what Page Up and Page Down step by.
	int clips_in_view() const { return std::max(1, bounds.width() / std::max(1, _tile_cx + _pad)); }

	// The region a controller made for `loc` should claim. It has to be the tile, not the strip: the
	// framework only rebuilds a controller once the pointer leaves its bounds, so a controller that
	// claimed the whole strip went on answering for whichever tile the pointer first entered over,
	// and every click after that selected the wrong clip. It stops above the scrollbar's row, which
	// is the scrollbar's own region.
	recti hit_bounds(const pointi loc) const
	{
		const auto step = std::max(1, _tile_cx + _pad);
		const auto offset = loc.x - (bounds.left + _pad) + _scroll;
		const auto count = static_cast<int>(_view.project().size());
		const auto bottom = tiles_bottom();

		if (offset < 0) return {bounds.left, bounds.top, bounds.left + _pad, bottom};

		const auto slot = offset / step;

		if (slot >= count)
		{
			const auto x = bounds.left + _pad + count * step - _scroll;
			return {std::max(bounds.left, x), bounds.top, bounds.right, bottom};
		}

		const auto x = bounds.left + _pad + slot * step - _scroll;
		return {x, bounds.top, x + step, bottom};
	}

	// Where a dropped block would land: between tiles, never on one, because dropping onto a clip
	// has no meaning in a single-track timeline.
	int drop_index(const pointi loc) const
	{
		const auto step = std::max(1, _tile_cx + _pad);
		const auto offset = loc.x - (bounds.left + _pad) + _scroll;
		return std::clamp((offset + step / 2) / step, 0, static_cast<int>(_view.project().size()));
	}

	void scroll_by(const int dx) { set_scroll(_scroll + dx); }

	// Brings a tile fully into view. Asked before the first layout there are no bounds to fit it
	// into, so the request waits for them rather than scrolling against a width of nothing.
	void reveal(const size_t index)
	{
		if (bounds.width() <= 0)
		{
			_pending_reveal = index;
			return;
		}

		const auto left = _pad + static_cast<int>(index) * (_tile_cx + _pad);
		const auto right = left + _tile_cx;

		if (left - _pad < _scroll) set_scroll(left - _pad);
		else if (right + _pad > _scroll + bounds.width()) set_scroll(right + _pad - bounds.width());
	}

	bool can_scroll() const { return bounds.width() > 0 && content_width() > bounds.width(); }

	// The row reserved for the scrollbar beneath the clip lengths. The whole row answers for the
	// scrollbar, not only the track painted inside it, so no sliver between the track and the tiles
	// belongs to neither.
	recti scrollbar_row() const { return {bounds.left, bounds.bottom - _scrollbar_cy, bounds.right, bounds.bottom}; }

	// The painted track, inset within its row.
	recti scrollbar_bounds() const
	{
		const auto row = scrollbar_row();
		const auto inset = std::max(2, _scrollbar_cy / 4);
		return {row.left + _pad, row.top + inset, row.right - _pad, row.bottom - inset};
	}

	// Sized to the share of the timeline in view, and never too small to grab.
	recti scrollbar_thumb_bounds() const
	{
		const auto track = scrollbar_bounds();
		const auto content = std::max(1, content_width());
		const auto thumb_cx = std::min(track.width(), std::max(_scrollbar_cy * 3,
		                                                       core::mul_div(track.width(), bounds.width(), content)));
		const auto travel = std::max(0, track.width() - thumb_cx);
		const auto left = track.left + core::mul_div(_scroll, travel, std::max(1, max_scroll()));
		return {left, track.top, left + thumb_cx, track.bottom};
	}

	// Puts the thumb's left edge at `x`, so a drag keeps the point it was grabbed by.
	void scrollbar_to(const int x)
	{
		const auto track = scrollbar_bounds();
		const auto travel = std::max(1, track.width() - scrollbar_thumb_bounds().width());
		set_scroll(core::mul_div(std::clamp(x - track.left, 0, travel), max_scroll(), travel));
	}

	// A wheel or touchpad delta, in the units the frame accumulates them in, scaled with the tiles so
	// one detent moves the strip the same distance on screen at any display scale.
	void scroll_by_wheel(const int delta) { scroll_by(core::mul_div(delta, _tile_cx, timeline_tile_cx)); }

	bool is_dragging() const { return _drag_from >= 0 && _drag_to >= 0; }

	// Files dragged in from outside are shown where they would land, as a block dragged within the
	// strip is: the drop inserts at the boundary under the pointer, and nothing said which one that was.
	// Empty once the drag leaves the strip, ends, or drops.
	void external_drag_over(const std::optional<pointi> loc)
	{
		const auto to = loc ? std::optional<int>(drop_index(*loc)) : std::nullopt;
		if (to == _external_drop_to) return;

		_external_drop_to = to;
		_state.invalidate_view(view_invalid::view_redraw);
	}

	// Moves the drop marker to the pointer, carrying the strip along when the pointer is held near
	// either end, so a block can be dropped at a position that was out of view when the drag began.
	void drag_over(const pointi loc)
	{
		_drag_loc = loc;
		edge_scroll();
		_drag_to = drop_index(loc);
	}

	// One step of the carry, at the pace a drag held at either end carries every list: faster the nearer the end,
	// timed rather than counted. Called on every pointer move and on the idle tick, so a pointer resting at an edge
	// keeps the strip moving. Answers whether the strip moved.
	bool edge_scroll()
	{
		if (!is_dragging())
		{
			_edge_scroll.reset();
			return false;
		}

		const auto step = _edge_scroll.step(_drag_loc.x, bounds.left, bounds.right, _scale);
		if (step == 0) return false;

		const auto before = _scroll;
		set_scroll(_scroll + step);

		if (_scroll == before) return false;

		_drag_to = drop_index(_drag_loc);
		return true;
	}

	void end_drag()
	{
		_drag_from = _drag_to = -1;
		_edge_scroll.reset();
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::free_graphics_resources) _textures.clear();
	}

	int _drag_from = -1;
	int _drag_to = -1;
	// Where files dragged in from outside would be inserted, while they are over the strip.
	std::optional<int> _external_drop_to;

private:
	recti tile_bounds(const size_t index, const recti r) const
	{
		const auto x = r.left + _pad + static_cast<int>(index) * (_tile_cx + _pad) - _scroll;
		return {x, r.top + _pad, x + _tile_cx, r.top + _pad + _tile_cy};
	}

	static int scrollbar_row_cy(const render::measure_context& mc)
	{
		return std::max(core::round(10 * mc.scale_factor), mc.padding1);
	}

	// Every tile and the gap after it, plus the gap before the first.
	int content_width() const { return static_cast<int>(_view.project().size()) * (_tile_cx + _pad) + _pad; }

	int max_scroll() const { return std::max(0, content_width() - bounds.width()); }

	// Where the tile columns end: above the scrollbar's row while there is a scrollbar, and at the
	// strip's foot when there is not, where that row is only margin.
	int tiles_bottom() const { return can_scroll() ? bounds.bottom - _scrollbar_cy : bounds.bottom; }

	// Every change of scroll goes through here. The tile under a resting pointer is a different clip
	// afterwards, so the controller made for the old one is retired rather than left to act on the
	// new one at the next click. One made while a button is held is retired on its release.
	void set_scroll(const int scroll)
	{
		const auto clamped = std::clamp(scroll, 0, max_scroll());
		if (clamped == _scroll) return;

		_scroll = clamped;
		_state.invalidate_view(view_invalid::view_redraw | view_invalid::controller);
	}

	void clamp_scroll() { set_scroll(_scroll); }

	int clip_at_playhead() const
	{
		const auto& project = _view.project();
		if (project.is_empty()) return -1;

		// The clip playing from its own start. During a crossfade that is the incoming one: the clip
		// Previous and Next count from, and the one a click on its tile parks the playhead at the start
		// of. The outgoing clip marked it before, so a click on a tile put the bar under its neighbour.
		return static_cast<int>(movie_step_origin(project.timing().starts, 0, true, _view.movie_state().playhead));
	}

	void draw_thumbnail(render::draw_context& dc, const movie_clip& clip, const size_t /*index*/,
	                    const recti target) const
	{
		// A text screen is its words on near black, as the movie shows it, small enough for the tile. One with no
		// words yet is black, as the movie shows it too, and says what it is, dimmed, so it is not mistaken for a gap.
		if (clip.is_text)
		{
			const auto empty = clip.text.empty();
			dc.draw_rect(target, core::color(empty ? 0u : movie_screen_background & 0xFFFFFFu, dc.colors.alpha));
			dc.draw_text(empty ? tt.movie_screen_title.sv() : std::string_view(clip.text), target.inflate(-dc.padding1),
			             render::font_face::dialog, render::text_style::multiline_center,
			             core::color(1.0f, 1.0f, 1.0f, dc.colors.alpha * (empty ? 0.45f : 1.0f)), {});
			return;
		}

		// A clip whose source was not found has nothing to draw and nothing to ask for. The probe
		// owns that answer, so the strip states it rather than decoding to rediscover it -- and it
		// states it only once the probe has answered, since a clip nobody has looked for yet is not
		// a clip that is gone.
		if (clip.is_lost())
		{
			const auto clr = core::color(ui::style::colors.warning_background, dc.colors.alpha);
			const auto text_cy = dc.text_line_height(render::font_face::dialog);
			const recti icon{target.left, target.top, target.right, target.bottom - text_cy};

			xdraw_icon(dc, icon_index::error, icon, clr, {});
			dc.draw_text(clip.path.name().sv(), {target.left, icon.bottom, target.right, target.bottom},
			             render::font_face::dialog, render::text_style::single_line_center, clr, {});
			return;
		}

		// Bucket the decode size so dragging the timeline splitter does not churn the frame cache
		// on every intermediate pixel while still sharpening tiles when dragged taller.
		const auto raw_dim = std::max(target.width(), target.height());
		const auto max_dim = std::clamp(((raw_dim + 63) / 64) * 64, 128, 320);
		const auto surface = _view.sources().fetch(clip.path, clip.song, clip.is_photo, clip.start, max_dim);

		if (!is_valid(surface))
		{
			dc.draw_text(clip.path.name().sv(), target, render::font_face::dialog, render::text_style::multiline_center,
			             core::color(dc.colors.foreground, dc.colors.alpha * 0.5f), {});
			return;
		}

		// Keyed on what the surface is of, not on where it happens to live: an address freed by the
		// source cache and handed back for a different frame would otherwise draw a stale texture.
		const movie_frame_key key{clip.path, clip.is_photo ? 0 : static_cast<int>(std::lround(clip.start * 1000)),
		                          max_dim, clip.song};
		_drawn.emplace_back(key);

		auto& entry = _textures[key];

		if (!entry.second || entry.first != surface)
		{
			auto t = dc.create_texture();
			if (!t || t->update(surface) == render::texture_update_result::failed) return;
			entry = {surface, t};
		}

		// Fitted, never stretched: the movie letterboxes mixed aspect ratios and so does the strip
		// that stands for it.
		const auto fitted = core::scale_dimensions(surface->dimensions(), target.extent(), false);
		dc.draw_texture(entry.second, recti(fitted).offset(target.center() - recti(fitted).center()), dc.colors.alpha);
	}

	// The texture map holds its surfaces alive, so it has to shrink to what is actually on screen.
	void prune_textures() const
	{
		if (_textures.size() <= _drawn.size()) return;

		std::erase_if(_textures, [this](const auto& entry)
		{ return std::find(_drawn.begin(), _drawn.end(), entry.first) == _drawn.end(); });
	}

	view_state& _state;
	// The view that owns the strip.
	movie_view& _view;
	int _scroll = 0;
	int _tile_cx = timeline_tile_cx;
	int _tile_cy = timeline_tile_cy;
	int _pad = 6;
	int _scrollbar_cy = 10;
	double _scale = 1.0;
	std::optional<size_t> _pending_reveal;
	pointi _drag_loc;
	ui::edge_scroll _edge_scroll;
	mutable std::vector<movie_frame_key> _drawn;
	mutable core::hash_map<movie_frame_key, std::pair<core::const_surface_ptr, render::texture_ptr>,
	                       movie_frame_key_hash>
		_textures;
};

///////////////////////////////////////////////////////////////////////////////////////////////////
// The trim control: one track, two handles, the frame at each end, and where the sound is.
//
// A trim is set by looking at it. The numbers say where the handles are; the two end frames say
// what is being kept, and the level track says where the talking is -- which is what most trims are
// actually aimed at.
///////////////////////////////////////////////////////////////////////////////////////////////////

class movie_trim_control final : public view_element
{
public:
	explicit movie_trim_control(movie_view& view) : view_element(view_element_style::can_invoke), _view(view)
	{
		padding = {2, 6};
	}

	double _start = 0;
	double _end = 0;
	double _limit = 0;
	// Which handle is captured, so the preview can be scrubbed to that handle's frame while it
	// moves and returned to the playhead when it is released.
	int _tracking = -1;
	// Which handle the frame shows once nothing is captured, so releasing a handle leaves the frame
	// it was set by on screen rather than snapping back to the other end.
	int _last_handle = 0;

	sizei measure(render::measure_context& mc, const int cx) const override
	{
		const auto frame_cy = core::round(trim_frame_cy * mc.scale_factor);

		// A photo has no trim, no sound and no player, so the control is only its frame.
		if (is_photo()) return {cx, frame_cy};

		return {cx,
		        frame_cy + mc.padding1 + level_track_cy(mc.padding1) + mc.text_line_height(render::font_face::dialog)};
	}

	void layout(render::measure_context& mc, const recti bounds_in) override
	{
		bounds = bounds_in;
		_pad = mc.padding1;
		_frame_cy = core::round(trim_frame_cy * mc.scale_factor);
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto r = bounds.offset(element_offset);
		const auto clr = core::color(dc.colors.foreground, dc.colors.alpha);

		draw_handle_frame(dc, {r.left, r.top, r.right, r.top + _frame_cy});

		// Both pictures always show something, and a photo's frame is the whole of what this control
		// has to say about it: there is nothing to trim, hear or play.
		if (is_photo()) return;

		const auto track = track_bounds(r);
		dc.draw_rect(track, core::color(ui::style::colors.dialog_background, dc.colors.alpha));

		if (_limit <= 0) return;

		const recti selected{to_x(track, _start), track.top, to_x(track, _end), track.bottom};
		dc.draw_rect(selected, core::color(ui::style::colors.dialog_selected_background, dc.colors.alpha));

		draw_levels(dc, track);

		// Where the clip player has reached, on the same track the trim is set on.
		if (_view.clip_position())
		{
			const auto x = to_x(track, *_view.clip_position());
			dc.draw_rect({x, track.top, x + 2, track.bottom},
			             core::color(ui::style::colors.important_background, dc.colors.alpha));
		}

		draw_handle(dc, track, _start, clr);
		draw_handle(dc, track, _end, clr);

		const recti label{r.left, track.bottom, r.right, r.bottom};
		dc.draw_text(std::format("{} - {}", format_clock(_start), format_clock(_end)), label, render::font_face::dialog,
		             render::text_style::single_line_center, clr, {});

		if (can_play())
		{
			xdraw_icon(dc, _view.clip_position() ? icon_index::pause : icon_index::play, play_bounds(r), clr, {});
		}

		if (can_reset()) xdraw_icon(dc, icon_index::undo, reset_bounds(r), clr, {});
	}

	view_controller_ptr controller_from_location(ui::element_host& host, pointi loc, pointi element_offset,
	                                             hit_test_context& ctx) override;

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::free_graphics_resources)
		{
			_in = {};
			_out = {};
		}
	}

	// The trim is only worth resetting once it has been moved off the whole source.
	bool can_reset() const
	{
		const auto* const clip = _view.project().current_clip();
		return clip && !clip->is_photo && !clip->is_text && !clip->is_missing && clip->is_trimmed();
	}

	bool can_play() const
	{
		const auto* const clip = _view.project().current_clip();
		return clip && !clip->is_photo && !clip->is_text && !clip->is_missing && clip->duration() > 0;
	}

	// A photo has nothing to trim, and neither has a text screen, whose panel hides this control.
	bool is_photo() const
	{
		const auto* const clip = _view.project().current_clip();
		return clip && (clip->is_photo || clip->is_text);
	}

	recti reset_bounds(const recti r) const
	{
		const auto track = track_bounds(r);
		const auto cy = r.bottom - track.bottom;
		return {r.right - cy, track.bottom, r.right, r.bottom};
	}

	recti play_bounds(const recti r) const
	{
		const auto track = track_bounds(r);
		const auto cy = r.bottom - track.bottom;
		return {r.left, track.bottom, r.left + cy, r.bottom};
	}

	// Which handle the point is nearest, when it is near enough to grab one.
	int hit_handle(const pointi loc) const
	{
		if (_limit <= 0 || !bounds.contains(loc)) return -1;

		const auto track = track_bounds(bounds);
		const auto grab = std::max(6, _pad * 4);
		const auto dx_start = std::abs(loc.x - to_x(track, _start));
		const auto dx_end = std::abs(loc.x - to_x(track, _end));

		// Only the band around the track grabs a handle. The frame above it is what the trim is being
		// judged against and the row below it carries the buttons, and a click on either used to drag
		// the handle out from under the user.
		if (loc.y < track.top - grab || loc.y > track.bottom + grab) return -1;
		if (std::min(dx_start, dx_end) > grab) return -1;
		return pick_movie_trim_handle(dx_start, dx_end, loc.x < to_x(track, _start), _start, _end, _limit);
	}

	// The box a handle answers for, for the same reason the strip's tiles have their own: a
	// controller claiming the whole control never notices the pointer moving to the other handle.
	recti handle_bounds(const int handle) const
	{
		const auto track = track_bounds(bounds);
		const auto grab = std::max(6, _pad * 4);
		const auto x = to_x(track, handle == 0 ? _start : _end);
		return {x - grab, track.top - grab, x + grab, track.bottom + grab};
	}

	// A time moved by a pointer's sideways travel, at the track's scale. Relative rather than read off
	// the pointer's position, so a handle that has not been moved sideways keeps its exact time
	// instead of the time of the pixel it is drawn on.
	double time_moved(const double time, const int dx) const
	{
		const auto track = track_bounds(bounds);
		if (track.width() <= 0 || _limit <= 0) return time;
		return std::clamp(time + static_cast<double>(dx) / track.width() * _limit, 0.0, _limit);
	}

private:
	// A texture and the surface it was made from, so a frame that has not changed is not uploaded
	// again and a surface the cache has replaced never draws from a stale texture.
	struct held_frame
	{
		core::const_surface_ptr surface;
		render::texture_ptr texture;
	};

	// Tall enough that a spoken word is a visible bump rather than a flicker on a hairline.
	static int level_track_cy(const int padding1) { return std::max(12, padding1 * 6); }

	recti track_bounds(const recti r) const
	{
		const auto top = r.top + _frame_cy + _pad;
		return {r.left + _pad * 2, top, r.right - _pad * 2, top + level_track_cy(_pad)};
	}

	int to_x(const recti track, const double time) const
	{
		if (_limit <= 0) return track.left;
		return track.left + core::round(track.width() * std::clamp(time / _limit, 0.0, 1.0));
	}

	void draw_handle(render::draw_context& dc, const recti track, const double time, const core::color clr) const
	{
		const auto x = to_x(track, time);
		const auto half = std::max(3, dc.padding1);
		dc.draw_rounded_rect({x - half, track.top - half, x + half, track.bottom + half}, clr, half);
	}

	// One frame, showing what the handle in hand is selecting -- or, while the clip player runs, what
	// the clip is doing. Two frames at once halved the size of each and still answered a question
	// nobody was asking: while a handle moves, the only frame that matters is that handle's.
	void draw_handle_frame(render::draw_context& dc, const recti target) const
	{
		const auto* const clip = _view.project().current_clip();

		dc.draw_rect(target, core::color(ui::style::colors.group_background, dc.colors.alpha));

		if (!clip || clip->is_missing || clip->is_text) return;

		const auto max_dim = std::max(target.width(), target.height());

		// A photo is one frame however long it is held, so it comes from the shared cache the strip
		// uses rather than from a slot decoder, and it needs no handle to choose it.
		if (clip->is_photo)
		{
			const auto surface = _view.sources().fetch(clip->path, 0, true, 0, max_dim, true);
			if (is_valid(surface)) draw_fitted(dc, target, surface, _in);
			return;
		}

		if (_limit <= 0) return;

		const auto playing = _view.clip_position();

		// While the clip player runs the picture comes from its session, which reads ahead and is
		// timed by the audio device. The decoded frame below is for a handle being dragged - and for an
		// audio file, whose session has no picture to give but its cover, at the player's position.
		if (playing && !clip->is_audio && clip->extent.cx > 0 && clip->extent.cy > 0)
		{
			if (const auto tex = _view.clip_texture(dc))
			{
				const auto fitted = core::scale_dimensions(clip->extent, target.extent(), false);
				const auto destination = recti(fitted).offset(target.center() - recti(fitted).center());
				dc.draw_texture(tex, upright_movie_destination(destination, tex->orientation()),
				                recti({}, tex->dimensions()), dc.colors.alpha, render::texture_sampler::bilinear);
				return;
			}
		}

		const auto at_end = !playing && (_tracking < 0 ? _last_handle : _tracking) == 1;

		// The out point is the first instant *not* kept, so the frame shown for it is the last one
		// before it: asking for the boundary itself shows a frame the movie will not contain.
		const auto time = playing ? *playing : (at_end ? movie_last_kept_frame_time(*clip, _start, _end) : _start);
		const auto slot = at_end ? slot_trim_out : slot_trim_in;
		auto& held = at_end ? _out : _in;

		const auto surface = _view.sources().slot_frame(slot, clip->path, clip->song, false, time, max_dim,
		                                                movie_frame_period(*clip));
		if (is_valid(surface)) draw_fitted(dc, target, surface, held);
	}

	// Fitted, never stretched, as everything else that stands for a movie frame is. The surface it
	// was made from is held beside the texture so an unchanged frame is not uploaded again and a
	// surface the cache has replaced never draws from a stale texture.
	static void draw_fitted(render::draw_context& dc, const recti target, const core::const_surface_ptr& surface,
	                        held_frame& held)
	{
		if (held.surface != surface)
		{
			if (!held.texture) held.texture = dc.create_texture();
			if (!held.texture || held.texture->update(surface) == render::texture_update_result::failed) return;
			held.surface = surface;
		}

		const auto fitted = core::scale_dimensions(surface->dimensions(), target.extent(), false);
		dc.draw_texture(held.texture, recti(fitted).offset(target.center() - recti(fitted).center()), dc.colors.alpha);
	}

	// Where the sound is, drawn on the track being dragged. A trim is usually aimed at the start or
	// end of someone talking, and that is invisible in a picture.
	void draw_levels(render::draw_context& dc, const recti track) const
	{
		const auto* const clip = _view.project().current_clip();
		if (!clip || clip->is_photo || clip->is_text || clip->is_missing) return;

		const auto& peaks = _view.sources().audio_peaks(clip->path, clip->song);
		const auto cx = track.width();
		if (peaks.empty() || cx <= 0) return;

		const auto bar_cx = std::max(1, dc.padding1 / 2);
		const auto step = bar_cx + 1;
		const auto middle = (track.top + track.bottom) / 2;
		const auto half_cy = std::max(1, (track.height() - 2) / 2);

		const auto inside = core::color(dc.colors.foreground, dc.colors.alpha);
		// Outside the trim is dimmed rather than hidden: the point of showing the whole source is
		// seeing what a handle would have to move to include.
		const auto outside = core::color(dc.colors.foreground, dc.colors.alpha * 0.35f);
		const auto start_x = to_x(track, _start);
		const auto end_x = to_x(track, _end);

		for (auto x = track.left; x < track.right; x += step)
		{
			const auto bucket = static_cast<size_t>(static_cast<int64_t>(x - track.left) *
			                                        static_cast<int64_t>(peaks.size()) / cx);
			const auto level = peaks[std::min(bucket, peaks.size() - 1)] / 255.0;
			const auto cy = core::round(half_cy * level);
			if (cy <= 0) continue;

			dc.draw_rect({x, middle - cy, std::min(x + bar_cx, track.right), middle + cy},
			             x >= start_x && x < end_x ? inside : outside);
		}
	}

	// The view that owns the panel the control is in.
	movie_view& _view;
	int _pad = 3;
	int _frame_cy = trim_frame_cy;
	mutable held_frame _in;
	mutable held_frame _out;
};

///////////////////////////////////////////////////////////////////////////////////////////////////
// Controllers
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	// A press that runs one action on release, for the transport steps, the trim reset and the tunes. Running on
	// release is what lets a press the user changes their mind about and drags away from be abandoned; and a release
	// with no press of its own - the one after a press that closed a menu - does nothing.
	class movie_click_controller final : public view_controller
	{
	public:
		movie_click_controller(ui::element_host& host, const recti bounds, std::function<void()> invoke) :
			view_controller(host, bounds), _invoke(std::move(invoke))
		{
		}

		platform::cursor cursor() const override { return platform::cursor::link; }

		bool on_event(const ui::controller_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_pressed = true;
			}, [this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				if (std::exchange(_pressed, false) && _bounds.contains(e.loc)) _invoke();
			});
		}

	private:
		std::function<void()> _invoke;
		bool _pressed = false;
	};

	// A press, a click or a drag on the strip's tiles: the strip is its target, so it goes before the strip does.
	class timeline_controller final : public view_controller
	{
	public:
		timeline_controller(ui::element_host& host, const recti bounds, movie_view& view, movie_timeline_element& strip,
		                    const int index) :
			view_controller(host, strip, bounds), _view(view), _strip(strip), _index(index)
		{
		}

	private:
		void released() noexcept override { _strip.end_drag(); }

	public:
		platform::cursor cursor() const override { return platform::cursor::link; }

		bool on_event(const ui::controller_event& event) override
		{
			return ui::dispatch(
				event,
				[this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_held = true;
				if (_index < 0) return;

				// Picking a clip is moving on to it, so whatever was playing stops rather than running on
				// underneath the panel that now describes something else.
				_view.stop_playback();

				const auto index = static_cast<size_t>(_index);

				// A press inside an existing multi-selection must not collapse it, or dragging a block
				// would be impossible: the press that starts the drag would have unselected the rest.
				// The collapse happens on release instead, if no drag followed.
				if (!e.keys.primary() && !e.keys.shift && _view.project().is_selected(index) &&
				    _view.project().selected().size() > 1)
				{
					_collapse_on_release = true;
					_view.set_focus(index);
				}
				else
				{
					_view.select_clip(index, e.keys.shift, e.keys.primary());
				}
			},
				[this](const ui::pointer_move_event& e)
			{
				// A controller is made on hover, so without this the strip reorders itself under a pointer
				// that is only passing over it. A render works from the timeline as it stood when it began, so
				// nothing moves under it.
				if (!_held || _index < 0 || _view.progress().active) return;

				// The distance every press goes before it is a drag, measured along the strip, the only way a block moves.
				if (_strip._drag_from < 0 && !ui::is_drag(_start_loc, {e.loc.x, _start_loc.y})) return;

				_collapse_on_release = false;
				_strip._drag_from = _index;
				_strip.drag_over(e.loc);
				_host.frame().invalidate();
			},
				[this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				if (_strip.is_dragging())
				{
					_view.move_selection(static_cast<size_t>(_strip._drag_to));
				}
				else if (_collapse_on_release && _index >= 0)
				{
					_view.select_clip(static_cast<size_t>(_index), false, false);
				}

				_strip.end_drag();
				_collapse_on_release = false;
				_held = false;
			},
				// Escape drops the block where it was, and lets go of the press too: still held, the next twitch
				// of the pointer passed the drag threshold again, restarted the drag, and the release moved the
				// block after all.
				[this](const ui::escape_event&) -> bool
			{
				if (_strip._drag_from < 0) return false;
				_strip.end_drag();
				_held = false;
				_collapse_on_release = false;
				_host.frame().invalidate();
				return true;
			});
		}

	private:
		movie_view& _view;
		movie_timeline_element& _strip;
		int _index;
		bool _collapse_on_release = false;
		bool _held = false;
	};

	// The strip's scrollbar. A press on the thumb drags it by the point it was grabbed at; a press on
	// the track centres the thumb there -- the selector strip's behaviour, so both strips answer the
	// same way.
	class timeline_scroll_controller final : public view_controller
	{
	public:
		timeline_scroll_controller(ui::element_host& host, const recti bounds, view_state& state,
		                           movie_timeline_element& strip) :
			view_controller(host, strip, bounds), _state(state), _strip(strip)
		{
		}

		platform::cursor cursor() const override { return platform::cursor::left_right; }

		bool on_event(const ui::controller_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_tracking = true;

				// The whole row is the control, so a press over the thumb grabs it at any height in the
				// row; testing the painted thumb's height read a press in the row's margin as a press
				// on the track, and the thumb jumped to centre on it.
				const auto thumb = _strip.scrollbar_thumb_bounds();
				_grab_offset = e.loc.x >= thumb.left && e.loc.x <= thumb.right ? e.loc.x - thumb.left
				                                                               : thumb.width() / 2;
				scroll_to(e.loc);
			},
			                    [this](const ui::pointer_move_event& e)
			{
				if (_tracking) scroll_to(e.loc);
			},
			                    [this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				if (_tracking) scroll_to(e.loc);
				_tracking = false;
			}, [this](const ui::escape_event&) -> bool
			{
				if (!_tracking) return false;
				_tracking = false;
				return true;
			});
		}

	private:
		void scroll_to(const pointi loc) const
		{
			_strip.scrollbar_to(loc.x - _grab_offset);
			_state.invalidate_view(view_invalid::view_redraw);
		}

		view_state& _state;
		movie_timeline_element& _strip;
		int _grab_offset = 0;
		bool _tracking = false;
	};

	// The gestures below act on the view, which outlives them: the app that owns it lets go of the gestures of the
	// frame drawing it first.
	class movie_strip_splitter_controller final : public view_controller
	{
	public:
		movie_strip_splitter_controller(ui::element_host& host, const recti bounds, movie_view& view) :
			view_controller(host, bounds), _view(view)
		{
		}

	private:
		void released() noexcept override
		{
			_view.strip_splitter_tracking(false);
			_host.frame().invalidate(_view.strip_splitter_bounds());
		}

	public:
		platform::cursor cursor() const override { return platform::cursor::up_down; }

		void draw(render::draw_context& dc) override
		{
			draw_splitter_handle(dc, _view.strip_splitter_bounds(), _view.strip_splitter_height(), true,
			                     _view.strip_splitter_tracking(), true);
		}

		bool on_event(const ui::controller_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_view.strip_splitter_tracking(true);
				_view.drag_strip_splitter(e.loc);
			},
			                    [this](const ui::pointer_move_event& e)
			{
				if (_view.strip_splitter_tracking()) _view.drag_strip_splitter(e.loc);
			}, [this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left || !_view.strip_splitter_tracking()) return;
				_view.drag_strip_splitter(e.loc);
				_view.strip_splitter_tracking(false);
				_host.frame().invalidate(_view.strip_splitter_bounds());
				_view.save_strip_splitter();
			});
		}

	private:
		movie_view& _view;
	};

	class scrubber_controller final : public view_controller
	{
	public:
		scrubber_controller(ui::element_host& host, const recti bounds, movie_view& view) :
			view_controller(host, bounds), _view(view)
		{
		}

		platform::cursor cursor() const override { return platform::cursor::left_right; }

		bool on_event(const ui::controller_event& event) override
		{
			return ui::dispatch(
				event,
				[this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_held = true;
				_press_playhead = _view.movie_state().playhead;
				seek(e.loc);
			},
				// A controller is made on hover, so a scrubber that acted on every move would seek the movie
				// under a pointer that was only crossing it on its way somewhere else.
				[this](const ui::pointer_move_event& e)
			{
				if (_held) seek(e.loc);
			},
				[this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_held = false;
			},
				// Escape puts the playhead back where the press found it. Unanswered here, it went on to leave
				// Movie with the button still down.
				[this](const ui::escape_event&) -> bool
			{
				if (!_held) return false;

				_held = false;
				_view.seek(_press_playhead);
				return true;
			});
		}

	private:
		void seek(const pointi loc) const
		{
			if (_bounds.width() <= 0) return;
			const auto fraction = std::clamp(static_cast<double>(loc.x - _bounds.left) / _bounds.width(), 0.0, 1.0);
			_view.seek(fraction * _view.duration());
		}

		movie_view& _view;
		double _press_playhead = 0;
		bool _held = false;
	};

	// A trim handle held and dragged: the trim control is its target, so it goes before the control does.
	class trim_controller final : public view_controller
	{
	public:
		trim_controller(ui::element_host& host, const recti bounds, movie_view& view, movie_trim_control& trim,
		                const int handle) :
			view_controller(host, trim, bounds), _view(view), _trim(trim), _handle(handle)
		{
		}

	private:
		void released() noexcept override
		{
			_trim._tracking = -1;
			_view.end_preview_override();
		}

	public:
		platform::cursor cursor() const override { return platform::cursor::left_right; }

		bool on_event(const ui::controller_event& event) override
		{
			return ui::dispatch(
				event,
				[this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;

				const auto* const clip = _view.project().current_clip();
				if (!clip) return;

				// The press decides which clip is trimmed. Keys still reach the view while the button is
				// down, and a release that trimmed whichever clip focus had moved to by then changed a clip
				// the user never touched.
				_clip_index = _view.project().current();
				_clip_path = clip->path;

				// A handle shows the frame it is on, and a movie playing on beneath would move the picture
				// away from it, so pressing one stops playback as picking a clip does.
				_view.stop_playback();

				// Capture begins on the press, not on the hover that made this controller: until then the
				// preview belongs to the playhead and the handle belongs to the document.
				_trim._tracking = _handle;
				_held = true;

				// The handle travels as far as the pointer does from the press, and nowhere until then.
				// Placed at the pointer instead, a press moved it by up to half a grab box, and any wobble
				// rounded a trim stored to the millisecond onto the time of a pixel.
				_press_x = e.loc.x;
				_press_time = _handle == 0 ? _trim._start : _trim._end;
				show_handle_frame();
			},
				[this](const ui::pointer_move_event& e)
			{
				if (_held) move(e.loc);
			},
				[this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				if (!_held) return;

				_held = false;
				_trim._tracking = -1;

				if (is_pressed_clip_current()) _view.trim_current(_trim._start, _trim._end);
				else let_go();
			},
				// Escape lets go of the handle, and the trim stays as the document has it. Unanswered here, it
				// went on to leave Movie with the handle still held, and the release then trimmed a timeline
				// leaving had already settled.
				[this](const ui::escape_event&) -> bool
			{
				if (!_held) return false;

				_held = false;
				_trim._tracking = -1;
				let_go();
				return true;
			});
		}

	private:
		bool is_pressed_clip_current() const
		{
			const auto* const clip = _view.project().current_clip();
			return clip && _view.project().current() == _clip_index && clip->path == _clip_path;
		}

		// Back to what the document holds: the handles re-read it once nothing is tracked.
		void let_go() const
		{
			_view.end_preview_override();
			_view.changed(false);
		}

		void move(const pointi loc) const
		{
			const auto time = _trim.time_moved(_press_time, loc.x - _press_x);

			// The handles cannot cross, and a clip cannot be trimmed to nothing.
			if (_handle == 0) _trim._start = std::min(time, _trim._end - 0.1);
			else _trim._end = std::max(time, _trim._start + 0.1);

			show_handle_frame();
		}

		void show_handle_frame() const
		{
			const auto* const clip = _view.project().current_clip();
			if (!clip) return;

			const auto preview_time = _handle == 0 ? _trim._start
			                                       : movie_last_kept_frame_time(*clip, _trim._start, _trim._end);
			_view.seek_preview_only(preview_time);
			_host.frame().invalidate();
		}

		movie_view& _view;
		movie_trim_control& _trim;
		int _handle;
		size_t _clip_index = 0;
		core::file_path _clip_path;
		int _press_x = 0;
		double _press_time = 0;
		bool _held = false;
	};
}

view_controller_ptr movie_trim_control::controller_from_location(ui::element_host& host, const pointi loc,
                                                                 const pointi element_offset, hit_test_context& /*ctx*/)
{
	const auto local = loc - element_offset;

	if (can_play() && play_bounds(bounds).contains(local))
	{
		return std::make_unique<movie_click_controller>(host, play_bounds(bounds).offset(element_offset),
		                                                [&view = _view] { view.toggle_play_clip(); });
	}

	if (can_reset() && reset_bounds(bounds).contains(local))
	{
		return std::make_unique<movie_click_controller>(host, reset_bounds(bounds).offset(element_offset),
		                                                [&view = _view] { view.reset_trim(); });
	}

	const auto handle = hit_handle(local);
	if (handle < 0) return nullptr;

	_last_handle = handle;

	return std::make_unique<trim_controller>(host, handle_bounds(handle).offset(element_offset), _view, *this, handle);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The tune a SID clip plays
//
// A SID file holds tunes - a game's title music, its levels', its high-score table's - and a clip plays one.
// For a file with more than one, the panel offers them under the trim as the monitor does while the file
// plays: numbered chips, the clip's lit, or a step back and forth through them when there are too many to show.
///////////////////////////////////////////////////////////////////////////////////////////////////

class movie_song_control final : public view_element
{
public:
	explicit movie_song_control(movie_view& view) : _view(view) { padding = {2, 6}; }

	sizei measure(render::measure_context& mc, const int cx) const override
	{
		return {cx, arrange(mc, recti(0, 0, cx, 0)).height};
	}

	void layout(render::measure_context& mc, const recti bounds_in) override
	{
		bounds = bounds_in;
		_parts = arrange(mc, bounds);
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto* const clip = _view.project().current_clip();
		if (!clip) return;

		const auto text = core::color(dc.colors.foreground, dc.colors.alpha);
		const auto radius = std::max(1, core::round(3 * dc.scale_factor));
		const auto chip = [&](const recti r, const std::string_view label, const bool lit)
		{
			dc.draw_rounded_rect(r.offset(element_offset),
			                     core::color(lit ? ui::style::colors.dialog_selected_background
			                                     : ui::style::colors.button_background,
			                                 dc.colors.alpha),
			                     radius);
			dc.draw_text(label, r.offset(element_offset), render::font_face::dialog,
			             render::text_style::single_line_center,
			             lit ? core::color(ui::style::colors.dialog_selected_text, dc.colors.alpha) : text, {});
		};

		dc.draw_text(tt.prop_name_track, _parts.label.offset(element_offset), render::font_face::dialog,
		             render::text_style::single_line, text, {});

		for (auto i = 0_z; i < _parts.chips.size(); ++i)
		{
			chip(_parts.chips[i], std::to_string(i + 1), static_cast<int>(i) + 1 == clip->song);
		}

		if (!_parts.counter.is_empty())
		{
			chip(_parts.previous, "<", false);
			chip(_parts.next, ">", false);
			dc.draw_text(std::format("{} / {}", clip->song, clip->songs), _parts.counter.offset(element_offset),
			             render::font_face::dialog, render::text_style::single_line_center, text, {});
		}
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& /*ctx*/) override
	{
		const auto* const clip = _view.project().current_clip();
		if (!clip) return nullptr;

		const auto local = loc - element_offset;
		const auto choose = [&](const recti r, const int song)
		{
			return std::make_unique<movie_click_controller>(host, r.offset(element_offset),
			                                                [&view = _view, song] { view.choose_song(song); });
		};

		for (auto i = 0_z; i < _parts.chips.size(); ++i)
		{
			if (_parts.chips[i].contains(local)) return choose(_parts.chips[i], static_cast<int>(i) + 1);
		}

		if (_parts.previous.contains(local)) return choose(_parts.previous, std::max(1, clip->song - 1));
		if (_parts.next.contains(local)) return choose(_parts.next, std::min(clip->songs, clip->song + 1));
		return nullptr;
	}

private:
	struct parts
	{
		recti label;
		std::vector<recti> chips; // the first tune's first; empty when there are too many to show
		recti previous;           // used instead of chips when there are too many
		recti counter;
		recti next;
		int height = 0;
	};

	// The label, then the chips in rows across what is left, up to three of them.
	parts arrange(render::measure_context& mc, const recti r) const
	{
		parts p;
		const auto* const clip = _view.project().current_clip();
		const auto songs = clip ? clip->songs : 1;
		const auto px = [&mc](const int v)
		{
			return core::round(v * mc.scale_factor);
		};
		const auto line = mc.text_line_height(render::font_face::dialog);
		const auto chip_h = line + px(6);
		const auto chip_w = std::max(px(30), line * 2);
		const auto gap = px(4);
		const auto pitch = std::max(1, chip_w + gap);
		const auto label_w = mc.measure_text(tt.prop_name_track, render::font_face::dialog,
		                                     render::text_style::single_line, r.width())
		                         .cx +
		                     mc.padding2;

		p.label = recti(r.left, r.top, r.left + label_w, r.top + chip_h);
		const auto left = p.label.right + gap;
		const auto per_row = std::max(1, (r.right - left + gap) / pitch);
		const auto rows = (songs + per_row - 1) / per_row;

		if (rows <= 3)
		{
			for (auto i = 0; i < songs; ++i)
			{
				const auto x = left + (i % per_row) * pitch;
				const auto y = r.top + (i / per_row) * (chip_h + gap);
				p.chips.emplace_back(x, y, x + chip_w, y + chip_h);
			}

			p.height = rows * chip_h + (rows - 1) * gap;
		}
		else
		{
			p.previous = recti(left, r.top, left + chip_w, r.top + chip_h);
			p.counter = recti(p.previous.right + gap, r.top, p.previous.right + gap + chip_w * 3, r.top + chip_h);
			p.next = recti(p.counter.right + gap, r.top, p.counter.right + gap + chip_w, r.top + chip_h);
			p.height = chip_h;
		}

		return p;
	}

	// The view that owns the panel the control is in.
	movie_view& _view;
	parts _parts;
};

///////////////////////////////////////////////////////////////////////////////////////////////////
// The focused item's bound values
///////////////////////////////////////////////////////////////////////////////////////////////////

void movie_view_state::read_from_project()
{
	youtube_short = project.kind() == movie_kind::youtube_short;
	const auto* const clip = project.current_clip();

	if (!clip)
	{
		item_text.clear();
		stabilize = false;
		return;
	}

	item_text = clip->text;
	stabilize = clip->stabilize;
	if (clip->is_photo || clip->is_text) hold_tenths = std::clamp(core::round(clip->duration() * 10), 1, 600);
}

// Text pasted from elsewhere can carry carriage returns, which a line of drawn text would show.
static std::string panel_text(std::string text)
{
	std::erase(text, '\r');
	return text;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The controls panel
///////////////////////////////////////////////////////////////////////////////////////////////////

movie_view_controls::movie_view_controls(view_state& s, ui::element_host& holder, movie_view_state& ms,
                                         movie_view& view) :
	view_controls_host(s, holder), _movie_state(ms), _view(view),
	_info(add(std::make_unique<view_info_element>(icon_index::video, tt.movie_title, tt.movie_info))),
	_movie_title(add(std::make_unique<ui::title_control>(icon_index::video, tt.movie_settings_title))),
	_short_check(add(std::make_unique<ui::check_control>(frame(), tt.movie_short, _movie_state.youtube_short, false,
                                                         false, [this](bool) { _view.short_changed(); }))),
	_output_text(add(std::make_unique<text_element>(std::string_view{}, render::text_style::multiline))),
	_shorts_buttons(add(ui::wrapping_button_row(
		ui::push_button(icon_index::video, tt.movie_render_shorts, [this] { _view.render_shorts(); })))),
	_shorts_button(_shorts_buttons.button_at(0)), _clip_divider(add(std::make_unique<divider_element>())),
	_clip_title(add(std::make_unique<ui::title_control>(icon_index::edit, tt.movie_clip_title))),
	_clip_text(add(std::make_unique<text_element>(std::string_view{}, render::text_style::multiline))),
	_trim(add(std::make_unique<movie_trim_control>(_view))), _song(add(std::make_unique<movie_song_control>(_view))),
	// The document's bounds, a tenth of a second to a minute, so any length it holds can be shown and typed, in seconds.
	_hold_slider(add(std::make_unique<ui::slider_row>(tt.movie_text_length, _movie_state.hold_tenths, 1, 600, [this]
{ _view.hold_changed(movie_edit_group::hold); }, [this] { _view.end_edit_group(); }, ui::slider_units::tenths))),
	_text_label(add(std::make_unique<text_element>(tt.movie_caption_title))),
	// Return starts a new line, as a screen's lines and a caption's are their own.
	_text_edit(add(std::make_unique<ui::multi_line_edit_control>(frame(), _movie_state.item_text, 3, true,
                                                                 [this](std::string_view) { _view.text_changed(); }))),
	_stabilize_check(add(std::make_unique<ui::check_control>(frame(), tt.movie_stabilize, _movie_state.stabilize, false,
                                                             false, [this](bool) { _view.stabilize_changed(); })))
{
	_scroller.scroll_child_controls = true;
	update_for_document();
}

bool movie_view_controls::update_for_document()
{
	std::vector<bool> visible_before;
	visible_before.reserve(_controls.size());
	for (const auto& c : _controls) visible_before.emplace_back(c->is_visible());

	// Text that gains or loses lines changes the panel's height as surely as a control appearing does.
	auto text_changed = false;
	const auto show_text = [&text_changed](auto& element, std::string& shown, const std::string& text)
	{
		if (shown != text) text_changed = true;
		shown = text;
		element.text(text);
	};

	const auto& project = _movie_state.project;
	const auto* const clip = project.current_clip();
	const auto output = project.output();
	const auto timing = project.timing();

	auto output_text = str_format(tt.movie_output_fmt.sv(), output.extent.cx, output.extent.cy, output.frame_rate,
	                              format_clock(timing.duration));

	// A Short says what becomes of a timeline longer than one may be, and of a tune it ends where it starts again.
	const auto is_short = project.kind() == movie_kind::youtube_short;

	if (is_short && timing.cut)
	{
		output_text += "\n";
		output_text += str_format(tt.movie_short_cut_fmt.sv(), format_clock(timing.whole));
	}
	else if (movie_loops_seamlessly(project.clips(), project.kind()))
	{
		output_text += "\n";
		output_text += tt.movie_short_loops.sv();
	}

	// The size the render will produce, from the bitrates it will use. A unit and a number need no
	// translating, and a user choosing a destination needs the order of magnitude before they run.
	if (timing.duration > 0)
	{
		const auto bytes = static_cast<uint64_t>((output.video_bitrate + output.audio_bitrate) / 8.0 * timing.duration);
		output_text += "\n~ ";
		output_text += platform::format_size(core::file_size(bytes));
	}

	show_text(_output_text, _shown_output_text, output_text);

	// What the view is holding that the user did not ask for and cannot see anywhere else: lines of an
	// opened project that could not be read, and clips whose source or sound file has gone. They are stated
	// here rather than in a dialog, because neither is a thing to dismiss.
	std::string info(tt.movie_info.sv());

	if (_movie_state.load_problems > 0)
	{
		info += "\n\n";
		info += format_plural_text(tt.movie_skipped_lines_fmt, _movie_state.load_problems);
	}

	if (const auto missing = std::count_if(project.clips().begin(), project.clips().end(),
	                                       [](const movie_clip& c) { return c.is_lost() || c.is_sound_file_lost(); });
	    missing > 0)
	{
		info += "\n\n";
		info += format_plural_text(tt.movie_missing_fmt, missing);
	}

	show_text(_info, _shown_info_text, info);

	const auto has_clip = clip != nullptr;
	const auto is_text = has_clip && clip->is_text;
	const auto is_photo = has_clip && clip->is_photo;
	const auto is_video = has_clip && !clip->is_text && !clip->is_photo && !clip->is_audio;

	// A text screen and a clip are edited in the same place under different names, and a name of a
	// different length can wrap differently.
	if (is_text != _shown_text_item)
	{
		_shown_text_item = is_text;
		text_changed = true;
	}

	_clip_title.text(is_text ? tt.movie_screen_title : tt.movie_clip_title);
	_text_label.text(is_text ? tt.movie_screen_text : tt.movie_caption_title);

	_clip_divider.is_visible(has_clip);
	_clip_title.is_visible(has_clip);
	_clip_text.is_visible(has_clip);
	// One Short per item only means something for a Short of more than one.
	_shorts_buttons.is_visible(
		is_short && std::ranges::count_if(project.clips(), [](const movie_clip& c) { return !c.is_text; }) > 1);
	_shorts_button.enable(_view.can_render_shorts());
	// Shown for a photo too, where it is only the frame: the panel and the preview must never
	// disagree about whether there is a picture to see. A text screen's picture is the preview.
	_trim.is_visible(has_clip && !is_text);
	_song.is_visible(has_clip && clip->is_audio && clip->songs > 1);
	_hold_slider.is_visible(is_photo || is_text);
	_text_label.is_visible(has_clip);
	_text_edit.is_visible(has_clip);
	// Only a video can shake; a photo, an audio file's pictures and a text screen are drawn still.
	_stabilize_check.is_visible(is_video);

	// Another file's tunes may take another number of rows.
	if (const auto songs = has_clip ? clip->songs : 0; songs != _shown_songs)
	{
		_shown_songs = songs;
		text_changed = true;
	}

	if (has_clip)
	{
		const auto index = static_cast<int>(project.current()) + 1;
		const auto count = static_cast<int>(project.size());
		const auto starts = format_clock(timing.starts[project.current()]);
		auto text = is_text ? str_format(tt.movie_screen_fmt.sv(), index, count, starts)
		                    : str_format(tt.movie_clip_fmt.sv(), clip->path.name().sv(), index, count, starts);

		// Two numbers and an x need no translating, and the panel has to say what shape the source
		// is before the output line can be read as a consequence of it. An audio file's pictures are
		// drawn in the shape of what holds them, so in a Short they are upright too.
		const auto shape = clip->is_audio && is_short ? output.extent : clip->extent;

		if (shape.cx > 0 && shape.cy > 0)
		{
			text += "\n";
			text += prop::format_dimensions(shape);
		}

		show_text(_clip_text, _shown_clip_text, text);

		// A handle the user is holding owns its value: writing the document back over it while the
		// pointer is down would drag the trim out from under them on every refresh.
		if (_trim._tracking < 0)
		{
			_trim._start = clip->start;
			_trim._end = clip->end;
			// A photo has no track, so it has no range: a limit would put grabbable handles under a
			// control that draws none.
			_trim._limit = is_photo || is_text ? 0.0 : (clip->source_duration > 0 ? clip->source_duration : clip->end);
		}
	}

	for (size_t i = 0; i < _controls.size(); ++i)
	{
		if (_controls[i]->is_visible() != visible_before[i]) return true;
	}

	return text_changed;
}

void movie_view_controls::layout_controls(render::measure_context& mc)
{
	update_for_document();
	view_controls_host::layout_controls(mc);
}

void movie_view_controls::show_item_values() const
{
	_hold_slider.show_bound_value();
	// The text box is not written here. Populating the panel, which follows every read of the document,
	// puts the item's words in only where they differ, so a probe landing while someone types leaves the
	// caret where it is.
	_stabilize_check.show_bound_value();
	_short_check.show_bound_value();
}

void movie_view_controls::options_changed()
{
	view_controls_host::options_changed();

	_info.text(tt.movie_info);
	_movie_title.text(tt.movie_settings_title);
	_hold_slider.label(tt.movie_text_length);
	update_for_document();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The view
///////////////////////////////////////////////////////////////////////////////////////////////////

movie_view::movie_view(view_state& s, ui::element_host& host, movie_view_state& ms) :
	_state(s), _host(host), _movie_state(ms)
{
	_sources = std::make_unique<movie_source_cache>(s);

	// The cache is a member, so it cannot outlive the view, and this runs on the UI thread.
	_sources->on_answered = [this]
	{
		invalidate_controls();
	};
}

movie_view::~movie_view()
{
	close_clip_session();
	close_preview_sources();
	stop_preview_audio();
}

// Made once and kept: the panel follows the document, filled again as it changes.
view_controls_host& movie_view::controls(ui::frame& /*owner*/)
{
	if (!_controls) _controls = std::make_unique<movie_view_controls>(_state, _host, _movie_state, *this);
	return *_controls;
}

view_controls_host* movie_view::panel()
{
	return _controls.get();
}

// The strip of the timeline, whose gestures act on it.
void movie_view::visit_elements(core::function_ref<void(view_element&, pointi)> visit)
{
	if (_timeline) visit(*_timeline, {});
}

void movie_view::activate(const sizei extent)
{
	_extent = extent;

	if (!_timeline)
	{
		_timeline = std::make_unique<movie_timeline_element>(_state, *this);
	}

	_state.stop();
	_movie_state.playing = movie_view_state::playing_t::nothing;

	const auto selection = media_paths(_state.selected_items());

	// Leaving settles unsaved edits, so the timeline held here is saved, untouched or empty, and a
	// different selection can replace it without losing anything. The same selection, or none,
	// returns to it: that is the movie the user left, including what they saved of it.
	if (decide_movie_entry(_movie_state.project, selection, _movie_state.built_from) == movie_entry::seed)
	{
		seed_from(selection);

		// Recorded only when a timeline is built from it. A timeline kept because it still held
		// unsaved work answers to the selection it was built from, so the new one replaces it once
		// that work is settled.
		_movie_state.built_from = selection;
	}
	else
	{
		probe_clips();
	}

	read_document();
	changed();

	// The movie fades in from black, so a view opened at its start parks on the focused item's first frame, as picking
	// it does, rather than showing that black.
	if (_movie_state.playhead <= 0.0) show_focused_clip();
}

void movie_view::seed_from(const std::vector<core::file_path>& paths)
{
	auto& project = _movie_state.project;

	if (should_clear_movie_probe_retries_after_document_replace(true)) _probe_retries.clear();
	project.reset({}, {});
	_movie_state.load_problems = 0;
	add_paths_at(paths, 0);
	project.mark_seeded();
	if (_timeline) _timeline->reveal(0);
	seek(0);
}

// Discard on leaving throws the timeline away, so entering again starts from whatever is selected
// then.
void movie_view::discard_timeline()
{
	stop_playback();

	auto& project = _movie_state.project;
	if (should_clear_movie_probe_retries_after_document_replace(true)) _probe_retries.clear();
	project.reset({}, {});
	_movie_state.load_problems = 0;
	_movie_state.playhead = 0;
	_preview_override.reset();
	_show_focus_frame = false;

	read_document();
	changed();
}

void movie_view::read_document()
{
	_movie_state.read_from_project();
	if (_controls) _controls->show_item_values();
}

void movie_view::deactivate()
{
	_movie_state.playing = movie_view_state::playing_t::nothing;
	close_clip_session();
	close_preview_sources();
	stop_preview_audio();

	// The endpoint goes with the view: a movie nobody is watching has no business holding one.
	_preview_device.reset();
	_preview_audio_rate = 0;
	_preview_audio_priming = false;
	_preview_audio_source_generation = next_movie_preview_audio_source_generation(_preview_audio_source_generation);
	for (auto& entry : _preview_audio) entry = {};

	_sources->clear();
	_texture_a.reset();
	_texture_b.reset();
	_drawn_a.reset();
	_drawn_b.reset();
}

void movie_view::refresh()
{
	_host.frame().invalidate();
}

void movie_view::broadcast_event(const view_element_event& event) const
{
	if (event.type == view_element_event_type::free_graphics_resources)
	{
		_texture_a.reset();
		_texture_b.reset();
		_drawn_a.reset();
		_drawn_b.reset();
		_clip_texture.reset();
		_caption_layer.texture.reset();
		for (auto& screen : _screens) screen.texture.reset();
		for (const auto& preview : _preview_sources) preview.texture.reset();
	}

	if (_timeline) _timeline->dispatch_event(event);
	if (_controls) _controls->_trim.dispatch_event(event);
}

std::string_view movie_view::title()
{
	_title = std::format("{}: {}", core::app_name(), tt.movie_title);
	return _title;
}

// Render is the task's own command, so it ends the bar as every task's Run does, and is the last to give way.
view_bars movie_view::bars() const
{
	return task_view_bars({commands::tool_movie_add, commands::tool_movie_add_text, commands::tool_movie_remove,
	                       commands::tool_movie_relink, commands::tool_movie_open, commands::tool_movie_save,
	                       commands::tool_movie_render});
}

double movie_view::duration() const
{
	return _movie_state.project.timing().duration;
}

// Whether this timeline can be rendered now. Whether this machine can render at all is the frame's to
// say: it asks on a worker at startup, because asking may start the system's media framework.
bool movie_view::can_render() const
{
	return _movie_state.project.is_ready_to_render() && !_progress.active;
}

void movie_view::drag_strip_splitter(const pointi loc)
{
	const auto& s = _strip_splitter;
	const auto available = std::max(0, _extent.cy - s.height);
	if (available <= 0) return;

	const auto lo = std::min(s.min_strip, available / 3);
	const auto hi = std::max(lo, std::min(core::mul_div(available, 3, 5), available - s.min_above));
	const auto strip_cy = std::clamp(s.outer_bottom - loc.y - s.height / 2, lo, hi);
	const auto pos = std::max(1, core::mul_div(strip_cy, settings_t::view_splitter_max, available));

	if (setting.strip_splitter_pos != pos)
	{
		setting.strip_splitter_pos = pos;
		_host.frame().layout();
		_host.frame().redraw_now();
	}
}

void movie_view::save_strip_splitter()
{
	_state.invalidate_view(view_invalid::options_save);
}

void movie_view::layout(render::measure_context& mc, const sizei extent)
{
	_extent = extent;

	const auto outer = recti(extent).inflate(-mc.padding2);
	const auto default_strip_cy = _timeline ? _timeline->measure(mc, outer.width()).cy : 0;
	const auto transport_cy = mc.text_line_height(render::font_face::dialog) + mc.padding2 * 2;
	const auto splitter_cy = _timeline ? core::mul_div(mc.scroll_width, 3, 5) : 0;
	const auto available = std::max(0, extent.cy - splitter_cy);
	const auto min_strip = core::round(96 * mc.scale_factor);
	const auto min_above = core::round(120 * mc.scale_factor) + transport_cy + mc.padding2 * 3;
	const auto lo = std::min(min_strip, available / 3);
	const auto hi = std::max(lo, std::min(core::mul_div(available, 3, 5), available - min_above));
	const auto preferred = setting.strip_splitter_pos > 0
	                           ? core::mul_div(available, setting.strip_splitter_pos, settings_t::view_splitter_max)
	                           : default_strip_cy;
	const auto strip_cy = _timeline ? std::clamp(preferred, lo, hi) : 0;

	const auto strip_top = std::max(outer.top, outer.bottom - strip_cy);
	const recti strip{outer.left, strip_top, outer.right, outer.bottom};

	const auto splitter_top = std::max(outer.top, strip.top - splitter_cy);
	_strip_splitter.bounds = _timeline && splitter_cy > 0 ? recti{outer.left, splitter_top, outer.right, strip.top}
	                                                      : recti{};
	_strip_splitter.height = splitter_cy;
	_strip_splitter.min_strip = min_strip;
	_strip_splitter.min_above = min_above;
	_strip_splitter.outer_bottom = outer.bottom;

	const auto transport_bottom = std::max(outer.top, splitter_top - mc.padding1);
	const auto transport_top = std::max(outer.top, transport_bottom - transport_cy);
	_transport_bounds = {outer.left, transport_top, outer.right, transport_bottom};

	const auto play_cx = mc.icon_cxy * 2;
	_prev_bounds = {_transport_bounds.left, _transport_bounds.top, _transport_bounds.left + play_cx,
	                _transport_bounds.bottom};
	_play_bounds = {_prev_bounds.right, _transport_bounds.top, _prev_bounds.right + play_cx, _transport_bounds.bottom};
	_next_bounds = {_play_bounds.right, _transport_bounds.top, _play_bounds.right + play_cx, _transport_bounds.bottom};

	const auto clock_cx = mc.measure_text("000:00 / 000:00", render::font_face::dialog, render::text_style::single_line,
	                                      _transport_bounds.width())
	                          .cx;

	_scrubber_bounds = {_next_bounds.right + mc.padding2, _transport_bounds.top,
	                    std::max(_next_bounds.right + mc.padding2, _transport_bounds.right - clock_cx - mc.padding2),
	                    _transport_bounds.bottom};

	_preview_bounds = {outer.left, outer.top, outer.right, std::max(outer.top, _transport_bounds.top - mc.padding2)};

	if (_timeline)
	{
		_timeline->layout(mc, strip);
	}
}

recti movie_view::calc_preview_target(const sizei source) const
{
	// A preview squeezed to nothing has no room for a frame. Fitted into an empty limit, one came back
	// at its full source size and was drawn across the transport and the strip.
	if (source.cx <= 0 || source.cy <= 0 || _preview_bounds.is_empty()) return {};

	// Fitted, never stretched. Mixed aspect ratios letterbox on black, which is what the render
	// does, and the preview exists to be believed.
	const auto fitted = core::scale_dimensions(source, _preview_bounds.extent(), false);
	return recti(fitted).offset(_preview_bounds.center() - recti(fitted).center());
}

// A picture is fitted into the movie's frame, as the render fits it into the output: one of another shape stands
// between black bars, or in a Short on its backdrop, rather than across the whole preview.
recti movie_view::calc_preview_picture(const sizei source) const
{
	const auto frame = calc_preview_target(_movie_state.project.output().extent);
	if (source.cx <= 0 || source.cy <= 0 || frame.is_empty()) return {};

	const auto fitted = core::scale_dimensions(source, frame.extent(), false);
	return recti(fitted).offset(frame.center() - recti(fitted).center());
}

// Text is laid out on the movie's own frame, fitted into the preview as the render's frame would be,
// so it wraps and sits where the render puts it. It is drawn at the preview's size rather than the
// output's: a 4K caption shrunk to a window costs a hundred times the drawing for nothing seen.
void movie_view::draw_preview_caption(render::draw_context& dc, const movie_frame_text& shown) const
{
	if (!shown.is_shown()) return;

	const auto& project = _movie_state.project;
	if (static_cast<size_t>(shown.index) >= project.size()) return;

	const auto& text = project.clips()[shown.index].text;
	const auto frame = calc_preview_target(project.output().extent);
	if (text.empty() || frame.is_empty()) return;

	auto& layer = _caption_layer;

	if (layer.text != text || layer.frame != frame.extent() || layer.kind != project.kind())
	{
		layer.text = text;
		layer.frame = frame.extent();
		layer.kind = project.kind();
		layer.drawn = draw_movie_text(text, movie_text_kind::caption, frame.extent(), project.kind());
		layer.texture.reset();
	}

	if (!layer.drawn.surface) return;

	if (!layer.texture)
	{
		layer.texture = dc.create_texture();

		if (!layer.texture || layer.texture->update(layer.drawn.surface) == render::texture_update_result::failed)
		{
			layer.texture.reset();
			return;
		}
	}

	dc.draw_texture(layer.texture, recti(layer.drawn.at, layer.drawn.surface->dimensions()).offset(frame.top_left()),
	                dc.colors.alpha * static_cast<float>(shown.opacity));
}

// A text screen is drawn whole at the size the preview shows it, as the render draws it at the
// movie's: its words are laid out on that frame, so they wrap where the movie's do.
render::texture_ptr movie_view::preview_screen_texture(render::draw_context& dc, const movie_clip& clip,
                                                       const sizei frame) const
{
	if (frame.cx <= 0 || frame.cy <= 0) return {};

	const auto stamp = ++_screens_drawn;
	const auto kind = _movie_state.project.kind();
	auto* oldest = &_screens.front();

	for (auto& screen : _screens)
	{
		if (screen.surface && screen.text == clip.text && screen.frame == frame && screen.kind == kind)
		{
			screen.drawn = stamp;

			if (!screen.texture)
			{
				screen.texture = dc.create_texture();
				if (screen.texture && screen.texture->update(screen.surface) == render::texture_update_result::failed)
				{
					screen.texture.reset();
				}
			}

			return screen.texture;
		}

		if (screen.drawn < oldest->drawn) oldest = &screen;
	}

	*oldest = {};
	oldest->text = clip.text;
	oldest->frame = frame;
	oldest->kind = kind;
	oldest->drawn = stamp;
	oldest->surface = draw_movie_screen(clip.text, frame, kind);
	if (!oldest->surface) return {};

	oldest->texture = dc.create_texture();
	if (oldest->texture && oldest->texture->update(oldest->surface) == render::texture_update_result::failed)
	{
		oldest->texture.reset();
	}

	return oldest->texture;
}

bool movie_view::draw_preview_backdrop(render::draw_context& dc, const size_t which,
                                       const core::const_surface_ptr& source, const float alpha) const
{
	if (which >= _backdrops.size() || !is_valid(source)) return false;

	const auto& project = _movie_state.project;
	const auto frame = calc_preview_target(project.output().extent);
	if (frame.is_empty()) return false;

	auto& backdrop = _backdrops[which];

	if (backdrop.source != source || !backdrop.texture)
	{
		backdrop.source = source;
		backdrop.texture.reset();

		if (const auto made = make_movie_backdrop(source, project.output().extent))
		{
			backdrop.texture = dc.create_texture();
			if (backdrop.texture && backdrop.texture->update(made) == render::texture_update_result::failed)
				backdrop.texture.reset();
		}
	}

	if (!backdrop.texture) return false;

	dc.draw_texture(backdrop.texture, frame, recti({}, backdrop.texture->dimensions()), alpha,
	                render::texture_sampler::bilinear);
	return true;
}

void movie_view::render(render::draw_context& dc, view_controller* controller)
{
	const auto& project = _movie_state.project;

	dc.draw_rect(_preview_bounds, core::color(0, dc.colors.alpha));

	if (project.is_empty())
	{
		dc.draw_text(tt.movie_empty, _preview_bounds, render::font_face::dialog, render::text_style::multiline_center,
		             core::color(dc.colors.foreground, dc.colors.alpha), {});
	}
	else
	{
		auto frame = project.frame(_movie_state.playhead);

		// While a trim handle is captured the preview shows that handle's frame, so the user sets
		// the trim by looking at it rather than by reading a number.
		if (_preview_override)
		{
			frame = {};
			frame.a.index = static_cast<int>(project.current());
			frame.a.source_time = *_preview_override;
			frame.a.weight = 1.0;
		}
		else if (_show_focus_frame)
		{
			if (const auto* const clip = project.current_clip())
			{
				frame = {};
				frame.a.index = static_cast<int>(project.current());
				frame.a.source_time = clip->is_photo || clip->is_text ? 0.0 : clip->start;
				frame.a.weight = 1.0;

				// A clip picked to be looked at shows its caption too, which is where its caption is
				// edited from.
				if (!clip->is_text && !clip->text.empty()) frame.caption = {frame.a.index, 1.0};
			}
		}

		const auto max_dim = std::max(_preview_bounds.width(), _preview_bounds.height());
		// A Short draws its audio clips upright, and puts a picture of another shape whole over a backdrop of itself.
		const auto is_short = project.kind() == movie_kind::youtube_short;
		const auto movie_frame = calc_preview_target(project.output().extent);

		// Slots are bound to clips, not to the frame's a and b positions -- preview_slot_for owns
		// why. The cache slot below stays positional, because it is only a stand-in.
		const auto session_a = preview_slot_for(frame.a, project.clips(), av_max_frame_sessions);
		const auto session_b = preview_slot_for(frame.b, project.clips(), session_a);

		if (session_b >= av_max_frame_sessions) preopen_preview_source(session_a);

		const auto draw_source = [&](const movie_frame_source& source, const size_t cache_slot,
		                             const size_t session_slot, render::texture_ptr& texture,
		                             core::const_surface_ptr& drawn, const float weight) -> recti
		{
			if (source.index < 0 || weight <= 0.0f) return {};

			const auto& clip = project.clips()[source.index];

			// A text screen is drawn whole, its words on near black, over the frame the movie's picture fills.
			if (clip.is_text)
			{
				const auto screen_texture = preview_screen_texture(dc, clip, movie_frame.extent());
				if (!screen_texture) return {};

				dc.draw_texture(screen_texture, movie_frame, dc.colors.alpha * weight);
				return movie_frame;
			}

			// A video comes off a session the player is reading ahead for; a photo is one frame
			// however long it is held, so it stays on the shared cache, and so do the frames drawn for an
			// audio file.
			if (session_slot < av_max_frame_sessions)
			{
				update_preview_source(session_slot, source.index, clip, source.source_time);

				auto& preview = _preview_sources[session_slot];

				if (preview.session)
				{
					preview.session->update_for_present(core::now());

					if (!preview.texture) preview.texture = dc.create_texture();

					if (preview.texture)
					{
						preview.session->update_texture(preview.texture);

						if (preview.texture->is_valid())
						{
							const auto extent = clip.extent.cx > 0
							                        ? clip.extent
							                        : upright_movie_extent(preview.texture->dimensions(),
							                                               preview.texture->orientation());

							// The session's picture is on the GPU, so its backdrop is made from a small frame
							// of the same clip, taken a second at a time while it plays.
							auto covered = recti{};

							if (is_short && movie_needs_backdrop(extent, project.output().extent))
							{
								const auto small = _sources->fetch(clip.path, clip.song, false,
								                                   std::floor(source.source_time),
								                                   movie_backdrop_source_dim);
								if (draw_preview_backdrop(dc, cache_slot, small, dc.colors.alpha * weight))
									covered = movie_frame;
							}

							const auto target = calc_preview_picture(extent);
							dc.draw_texture(preview.texture,
							                upright_movie_destination(target, preview.texture->orientation()),
							                recti({}, preview.texture->dimensions()), dc.colors.alpha * weight,
							                render::texture_sampler::bilinear);
							return covered.is_empty() ? target : covered;
						}
					}
				}
			}

			// Until the session has a picture -- while it opens, and for a photo or an audio file, which have
			// none to decode -- the frame cache stands in, so the preview never goes blank waiting for a decoder.
			const auto surface = _sources->slot_frame(cache_slot, clip.path, clip.song, clip.is_photo,
			                                          source.source_time, max_dim, movie_frame_period(clip), is_short);
			if (!is_valid(surface)) return {};

			// One texture per slot, updated in place. A fresh texture per frame is a GPU allocation
			// twenty-five times a second, which is what a video path never does.
			if (drawn != surface)
			{
				if (!texture) texture = dc.create_texture();
				if (!texture || texture->update(surface) == render::texture_update_result::failed) return {};
				drawn = surface;
			}

			auto covered = recti{};
			if (is_short && movie_needs_backdrop(surface->dimensions(), project.output().extent) &&
			    draw_preview_backdrop(dc, cache_slot, surface, dc.colors.alpha * weight))
				covered = movie_frame;

			const auto target = calc_preview_picture(surface->dimensions());
			dc.draw_texture(texture, target, dc.colors.alpha * weight);
			return covered.is_empty() ? target : covered;
		};

		const auto has_mix = frame.b.index >= 0 && frame.b.weight > 0;
		draw_source(frame.a, slot_frame_a, session_a, _texture_a, _drawn_a,
		            has_mix ? 1.0f : static_cast<float>(frame.a.weight));
		const auto target_b = draw_source(frame.b, slot_frame_b, session_b, _texture_b, _drawn_b,
		                                  static_cast<float>(frame.b.weight));

		if (has_mix)
		{
			const auto attenuation = core::color(0, dc.colors.alpha * static_cast<float>(frame.b.weight));
			if (target_b.is_empty())
			{
				dc.draw_rect(_preview_bounds, attenuation);
			}
			else
			{
				dc.draw_rect({_preview_bounds.left, _preview_bounds.top, _preview_bounds.right, target_b.top},
				             attenuation);
				dc.draw_rect({_preview_bounds.left, target_b.bottom, _preview_bounds.right, _preview_bounds.bottom},
				             attenuation);
				dc.draw_rect({_preview_bounds.left, target_b.top, target_b.left, target_b.bottom}, attenuation);
				dc.draw_rect({target_b.right, target_b.top, _preview_bounds.right, target_b.bottom}, attenuation);
			}
		}

		draw_preview_caption(dc, frame.caption);

		if (frame.fade_to_black > 0)
		{
			dc.draw_rect(_preview_bounds, core::color(0, dc.colors.alpha * static_cast<float>(frame.fade_to_black)));
		}
	}

	const auto clr = core::color(dc.colors.foreground, dc.colors.alpha);
	const auto total = duration();

	// Stepping needs somewhere to step to, so the two clip buttons state whether there is.
	const auto step_clr = core::color(dc.colors.foreground, dc.colors.alpha * (project.size() > 1 ? 1.0f : 0.35f));

	xdraw_icon(dc, icon_index::small_left, _prev_bounds, step_clr, {});
	xdraw_icon(dc, _movie_state.playing == movie_view_state::playing_t::movie ? icon_index::pause : icon_index::play,
	           _play_bounds, clr, {});
	xdraw_icon(dc, icon_index::small_right, _next_bounds, step_clr, {});

	dc.draw_rect(_scrubber_bounds, core::color(ui::style::colors.dialog_background, dc.colors.alpha));

	if (total > 0)
	{
		const auto x = _scrubber_bounds.left +
		               core::round(_scrubber_bounds.width() * std::clamp(_movie_state.playhead / total, 0.0, 1.0));
		dc.draw_rect({_scrubber_bounds.left, _scrubber_bounds.top, x, _scrubber_bounds.bottom},
		             core::color(ui::style::colors.dialog_selected_background, dc.colors.alpha));
	}

	const recti clock{_scrubber_bounds.right + dc.padding2, _transport_bounds.top, _transport_bounds.right,
	                  _transport_bounds.bottom};
	dc.draw_text(std::format("{} / {}", format_clock(_movie_state.playhead), format_clock(total)), clock,
	             render::font_face::dialog, render::text_style::single_line_center, clr, {});

	if (!_strip_splitter.bounds.is_empty() && !_strip_splitter.tracking &&
	    (!controller || controller->bounds() != _strip_splitter.bounds))
	{
		draw_splitter_handle(dc, _strip_splitter.bounds, _strip_splitter.height, false, false, true);
	}

	if (_timeline) _timeline->render(dc, {});
}

view_controller_ptr movie_view::controller_from_location(ui::element_host& host, const pointi loc,
                                                         hit_test_context& ctx)
{
	if (!_strip_splitter.bounds.is_empty() && ctx.occluded(_strip_splitter.bounds))
	{
		return std::make_unique<movie_strip_splitter_controller>(host, _strip_splitter.bounds, *this);
	}

	if (ctx.occluded(_play_bounds))
	{
		return std::make_unique<movie_click_controller>(host, _play_bounds, [this] { toggle_play(); });
	}

	if (ctx.occluded(_prev_bounds))
	{
		return std::make_unique<movie_click_controller>(host, _prev_bounds, [this] { step_clip(false); });
	}

	if (ctx.occluded(_next_bounds))
	{
		return std::make_unique<movie_click_controller>(host, _next_bounds, [this] { step_clip(true); });
	}

	if (ctx.occluded(_scrubber_bounds) && duration() > 0)
	{
		return std::make_unique<scrubber_controller>(host, _scrubber_bounds, *this);
	}

	// The scrollbar's row is tested before the tiles above it, so a press on it never picks a clip.
	if (_timeline && _timeline->can_scroll() && ctx.occluded(_timeline->scrollbar_row()))
	{
		return std::make_unique<timeline_scroll_controller>(host, _timeline->scrollbar_row(), _state, *_timeline);
	}

	if (_timeline && ctx.occluded(_timeline->bounds))
	{
		const auto index = _timeline->hit(loc);
		return std::make_unique<timeline_controller>(host, _timeline->hit_bounds(loc), *this, *_timeline, index);
	}

	return nullptr;
}

bool movie_view::mouse_wheel(const pointi loc, const platform::wheel_notch notch)
{
	// The strip is one row that runs off the side, so either axis moves it along: there is nothing
	// else for the wheel to do while the pointer is over it. It follows the smooth delta rather than
	// whole detents, so a precision touchpad moves it as far as the fingers did.
	if (!_timeline || !_timeline->bounds.contains(loc)) return false;

	// Moving the strip retires the controller under the pointer: the tile there is a different clip.
	_timeline->scroll_by_wheel(notch.is_vertical() ? -notch.delta : notch.delta);
	return true;
}

bool movie_view::key_down(const platform::key key, const platform::key_state keys)
{
	const auto& project = _movie_state.project;

	// Ctrl+Space puts the focused clip in the selection or takes it out, as it does an entry of any list.
	if (key == platform::key::space && keys.primary() && !keys.shift)
	{
		if (!project.is_empty()) select_clip(project.current(), false, true);
		return true;
	}

	if (key == platform::key::space)
	{
		toggle_play();
		return true;
	}

	// A render works from the timeline as it stood when it began, so nothing changes the timeline under it.
	const auto editable = !_progress.active;

	if (key == platform::key::del)
	{
		if (editable) remove_current();
		return true;
	}

	// A plain Left or Right steps a clip, and while the movie plays is the transport's skip.
	if ((key == platform::key::left || key == platform::key::right) && !keys.has_command_modifier() && !keys.shift)
	{
		step_clip(key == platform::key::right);
		return true;
	}

	// Otherwise the keys move along the timeline as along any list: Left and Right a clip, Page Up and Page Down a
	// strip's width of clips, Home and End to either end, Shift taking in the clips from the anchor - and Ctrl with
	// Shift adding them - and Ctrl moving the focus alone.
	if (!project.is_empty())
	{
		const auto page = _timeline ? _timeline->clips_in_view() - 1 : 1;
		const auto to = ui::step_list_cursor(static_cast<int>(project.current()), static_cast<int>(project.size()), key,
		                                     page, true);

		if (to >= 0)
		{
			if (keys.primary() && !keys.shift) set_focus(static_cast<size_t>(to));
			else select_clip(static_cast<size_t>(to), keys.shift, keys.primary());
			return true;
		}
	}

	if (key == platform::key::z && keys.primary())
	{
		if (editable) undo();
		return true;
	}

	return false;
}

bool movie_view::escape()
{
	if (!_movie_state.is_playing()) return false;
	stop_playback();
	return true;
}

bool movie_view::can_exit()
{
	// A render reads the timeline's sources and reports into this view's status, so navigating away
	// while it runs is refused rather than silently detaching it.
	return !_progress.active;
}

// Close, Items and Escape all arrive here, and leaving is where a timeline holding unsaved work
// is settled: saved, discarded, or kept by staying. Settling it here rather than at shutdown is
// what lets entering again with another selection start a new timeline without losing anything.
void movie_view::exit()
{
	// A project read or write finishes in moments. Leaving under it would apply its result to a
	// timeline nobody is looking at, or leave a save the user asked for unfinished.
	if (_project_io_active) return;
	if (!confirm_render_cancel()) return;

	const auto had_unsaved = has_unsaved_changes();

	// Save leaves once the project is written. A cancelled or failed save stays, with the timeline
	// as it was: it never counts as permission to discard.
	if (!confirm_save_or_discard([this]
	{
		if (_state.view_mode() == view_type::movie) _state.view_mode(view_type::items);
	}))
	{
		return;
	}

	if (had_unsaved) discard_timeline();
	_state.view_mode(view_type::items);
}

bool movie_view::tick()
{
	// A block held against an end of the strip keeps carrying it while the pointer rests there.
	if (_timeline && _timeline->is_dragging()) _timeline->edge_scroll();

	if (!_movie_state.is_playing()) return false;

	// The high-resolution clock: GetTickCount's 16 ms steps moved the playhead unevenly.
	const auto now = core::now();
	const auto elapsed = _last_tick == 0.0 ? 0.0 : std::max(0.0, now - _last_tick);
	_last_tick = now;

	const auto frame_rate = _movie_state.project.output().frame_rate;
	auto repaint = false;

	if (_movie_state.playing == movie_view_state::playing_t::movie)
	{
		const auto total = duration();

		// The picture holds while its sound primes, so the two start together. Priming ends inside
		// the pump, and the next tick moves the playhead from where the sound began.
		if (!_preview_audio_priming) _movie_state.playhead += elapsed;

		if (_movie_state.playhead >= total)
		{
			_movie_state.playhead = total;
			_movie_state.playing = movie_view_state::playing_t::nothing;
			stop_preview_audio();
			repaint = true;
		}
		else
		{
			pump_preview_audio();
		}

		// The preview is composed at the movie's frames, as the render composes it, so the view repaints
		// when the playhead reaches another one rather than on every display tick.
		const auto frame = movie_frame_at(_movie_state.playhead, frame_rate);
		repaint |= frame != _painted_frame;
		_painted_frame = frame;
	}
	else
	{
		const auto* const clip = _movie_state.project.current_clip();

		// The clip player runs over the kept region and stops at the out point, because what it is
		// there to answer is "what is left".
		if (!clip || clip->is_photo || clip->is_text || clip->is_missing)
		{
			_movie_state.playing = movie_view_state::playing_t::nothing;
			close_clip_session();
			repaint = true;
		}
		else if (_clip_session)
		{
			// The session's clock, not the wall clock: the audio device drives it, and that is what
			// puts a cut where the user heard it rather than near it.
			const auto media_now = core::now();
			repaint |= _clip_session->update_for_present(media_now);
			_movie_state.clip_playhead = std::clamp(_clip_session->pos(media_now), clip->start, clip->end);

			if (_movie_state.clip_playhead >= clip->end - 0.001 || _clip_session->has_ended(media_now))
			{
				_movie_state.clip_playhead = clip->end;
				_movie_state.playing = movie_view_state::playing_t::nothing;
				close_clip_session();
				repaint = true;
			}
		}

		// A new picture from the clip, or its playhead on another frame of the movie.
		const auto frame = movie_frame_at(_movie_state.clip_playhead, frame_rate);
		repaint |= frame != _painted_frame;
		_painted_frame = frame;

		// The clip plays in the panel, not in the view, so the panel is what has to repaint.
		if (repaint) invalidate_controls();
	}

	if (repaint) _state.invalidate_view(view_invalid::view_redraw);
	return repaint;
}

void movie_view::toggle_play()
{
	if (_movie_state.project.is_empty()) return;

	const auto was_playing_movie = _movie_state.playing == movie_view_state::playing_t::movie;
	_movie_state.playing = was_playing_movie ? movie_view_state::playing_t::nothing
	                                         : movie_view_state::playing_t::movie;
	_last_tick = core::now();
	_painted_frame = -1;

	// Playing is the user saying where to look, so the preview stops answering for the focused clip.
	_show_focus_frame = false;

	// Starting the movie retires the clip player, which is what frees the one session slot.
	close_clip_session();

	if (!was_playing_movie && _movie_state.playhead >= duration()) _movie_state.playhead = 0;

	if (was_playing_movie) stop_preview_audio();
	else start_preview_audio();

	// Playing needs frames at the display's rate, not the five a second the idle timer gives.
	_state.invalidate_view(view_invalid::view_redraw | view_invalid::command_state | view_invalid::animations);
}

void movie_view::toggle_play_clip()
{
	const auto& project = _movie_state.project;
	const auto* const clip = project.current_clip();
	if (!clip || clip->is_photo || clip->is_text || clip->is_missing || clip->duration() <= 0) return;

	if (_movie_state.playing == movie_view_state::playing_t::clip)
	{
		_movie_state.playing = movie_view_state::playing_t::nothing;
		close_clip_session();
	}
	else
	{
		// Starting the clip stops the movie: two pictures moving at once, to two different times,
		// is not a preview -- and two soundtracks at once is not one either.
		_preview_override.reset();
		stop_preview_audio();
		_movie_state.playing = movie_view_state::playing_t::clip;

		if (_movie_state.clip_playhead < clip->start || _movie_state.clip_playhead >= clip->end - 0.05)
		{
			_movie_state.clip_playhead = clip->start;
		}

		open_clip_session(*clip, _movie_state.clip_playhead);
	}

	_last_tick = core::now();
	_painted_frame = -1;
	_state.invalidate_view(view_invalid::view_redraw | view_invalid::command_state | view_invalid::animations);
}

// The clip player is a real session, so it hears the file the ordinary way and the audio device
// times it. It can take the application player's single slot only because it never runs at the same
// time as the movie preview.
void movie_view::open_clip_session(const movie_clip& clip, const double at)
{
	close_clip_session();

	const auto path = clip.path;
	const auto* const file_type = files::file_type_from_name(path);

	if (!_state._player || !file_type)
	{
		// Nothing can play it, so nothing is playing: left set, the clip player would claim to run.
		_movie_state.playing = movie_view_state::playing_t::nothing;
		return;
	}

	_clip_session_path = path;

	// A SID tune is heard through a render the player reads as a stream, as the Items view plays one, spanning
	// the length the probe measured; where it ends exactly is found apart and set on it.
	platform::file_ptr file;

	if (file_type->has_trait(file_traits::sid_tune))
	{
		auto render = std::make_shared<lib64::host::sid_tune_render>(path, clip.song,
		                                                             clip.source_duration > 0
		                                                                 ? clip.source_duration
		                                                                 : lib64::host::sid_tune_seconds);
		file = open_rendered_audio_stream(render);
		_state.queue_async(async_queue::work,
		                   [render = std::weak_ptr(render)] { lib64::host::find_sid_tune_end(render); });
	}

	const auto request = ++_clip_session_request;

	// Answered on the UI thread, and only while the view lives.
	_state._player->open_detached(path, file_type, at, true,
	                              _scope.guard([this, path, request](std::shared_ptr<av_session> ses)
	{ clip_session_opened(path, request, std::move(ses)); }),
	                              std::move(file));
}

void movie_view::clip_session_opened(const core::file_path path, const uint64_t request,
                                     std::shared_ptr<av_session> ses)
{
	// Focus may have moved, or the player stopped, or been started again, while the file was opening.
	// A session for a clip nobody is waiting on is closed rather than adopted: lifetime is not currency.
	const auto still_wanted = _movie_state.playing == movie_view_state::playing_t::clip && _clip_session_path == path;

	switch (decide_movie_clip_session(ses != nullptr, request == _clip_session_request, still_wanted))
	{
	case movie_clip_session_answer::adopt:
		_clip_session = std::move(ses);
		_state.invalidate_view(view_invalid::view_redraw | view_invalid::animations);
		invalidate_controls();
		break;

	case movie_clip_session_answer::close:
		if (_state._player) _state._player->close(ses, {});
		break;

	case movie_clip_session_answer::stop_playing:
		_movie_state.playing = movie_view_state::playing_t::nothing;
		_clip_session_path.clear();
		_state.invalidate_view(view_invalid::view_redraw | view_invalid::command_state);
		invalidate_controls();
		break;

	case movie_clip_session_answer::ignore: break;
	}
}

void movie_view::close_clip_session()
{
	_clip_session_path.clear();
	_clip_texture.reset();

	if (_clip_session)
	{
		if (_state._player) _state._player->close(_clip_session, {});
		_clip_session.reset();
	}
}

// Which preview slot serves one contributor. Bound to the clip, not to the frame's a or b position:
// at the end of a crossfade the incoming clip moves from b to a, and mapping a to slot 0 would tear
// down the warm, reading-ahead session that had just filled and reopen the same file in the other
// slot. That reopen is a black gap in the middle of playback.
//
// Answers av_max_frame_sessions for a contributor no session can serve -- a photo, an audio file whose
// pictures are drawn rather than decoded, or a clip whose source has gone -- which is the caller's signal to
// use the frame cache instead.
size_t movie_view::preview_slot_for(const movie_frame_source& source, const std::vector<movie_clip>& clips,
                                    const size_t avoid)
{
	if (source.index < 0 || source.weight <= 0.0) return av_max_frame_sessions;

	const auto& clip = clips[source.index];
	if (clip.is_photo || clip.is_text || clip.is_audio || clip.is_missing) return av_max_frame_sessions;

	for (size_t slot = 0; slot < _preview_sources.size(); ++slot)
	{
		if (slot == avoid) continue;
		if (_preview_sources[slot].index == source.index && _preview_sources[slot].path == clip.path) return slot;
	}

	for (size_t slot = 0; slot < _preview_sources.size(); ++slot)
	{
		if (slot == avoid) continue;
		if (_preview_sources[slot].index < 0) return slot;
	}

	// Both slots hold other clips, so the one the other contributor is not using is the one the
	// movie has left behind.
	return avoid == 0 ? 1 : 0;
}

// Opens the clip the playhead is about to reach, in whichever slot is free, before its transition
// begins. A crossfade whose incoming session opens when the crossfade opens spends its first
// moments mixing one picture with black, which reads as a flicker rather than as a fade.
void movie_view::preopen_preview_source(const size_t used_slot)
{
	if (_movie_state.playing != movie_view_state::playing_t::movie) return;

	const auto& project = _movie_state.project;
	const auto ahead = project.frame(_movie_state.playhead + preview_preopen_seconds);

	// At a transition the incoming clip is b; away from one it is whatever a names, which may still
	// be a clip the playhead has not reached.
	const auto& next = ahead.b.index >= 0 ? ahead.b : ahead.a;
	if (next.index < 0) return;
	if (used_slot < _preview_sources.size() && next.index == _preview_sources[used_slot].index) return;

	const auto slot = preview_slot_for(next, project.clips(), used_slot);
	if (slot >= av_max_frame_sessions) return;

	const auto& clip = project.clips()[next.index];

	// Opened at its in point rather than at where it will be in a second and a half: it is left
	// paused until it contributes, so that is where it has to be waiting.
	if (!ensure_preview_source(slot, next.index, clip, clip.start)) return;

	// Settled while it waits, so the transition's first frame is one the slot already holds.
	_preview_sources[slot].session->update_for_present(core::now());
}

// Points one preview slot at one clip, and answers whether it has a session yet. Opening is a
// request queued on the player; until it lands the frame cache stands in, so nothing here waits.
bool movie_view::ensure_preview_source(const size_t slot, const int clip_index, const movie_clip& clip,
                                       const double source_time)
{
	if (slot >= _preview_sources.size() || !_state._player) return false;

	auto& preview = _preview_sources[slot];

	if (preview.index == clip_index && preview.path == clip.path) return preview.session != nullptr;

	close_preview_source(slot);

	const auto* const file_type = files::file_type_from_name(clip.path);
	if (!file_type) return false;

	preview.index = clip_index;
	preview.path = clip.path;
	preview.opening = true;
	preview.sought = source_time;

	const auto path = clip.path;

	// Answered on the UI thread, and only while the view lives.
	_state._player->open_frames(slot, path, file_type, source_time,
	                            _scope.guard([this, slot, clip_index, path](std::shared_ptr<av_session> ses)
	{ preview_source_opened(slot, clip_index, path, std::move(ses)); }));

	return false;
}

void movie_view::update_preview_source(const size_t slot, const int clip_index, const movie_clip& clip,
                                       const double source_time)
{
	if (!ensure_preview_source(slot, clip_index, clip, source_time)) return;

	auto& preview = _preview_sources[slot];

	// The session runs while the movie runs and holds while it is parked -- or while the movie waits
	// for its sound, or it would walk on ahead of a playhead that is standing still, or while a trim
	// handle is held, whose frame is the one wanted. Both clocks are the wall clock, so a clip that
	// started in step with the movie stays in step with it.
	const auto playing = _movie_state.playing == movie_view_state::playing_t::movie && !_preview_audio_priming &&
	                     !_preview_override;

	if (playing != preview.session->is_playing())
	{
		if (playing) _state._player->play(preview.session);
		else _state._player->pause(preview.session);

		// Set going or stopped, the session leaves wherever it was last sent, so that is forgotten.
		preview.sought.reset();
	}

	const auto position = preview.session->pos(core::now());
	// Parked, the frame shown must be the one at the playhead or the handle, not a neighbour, so it is
	// held to half a frame of the clip's own.
	const auto tolerance = playing ? preview_seek_tolerance : movie_frame_period(clip) / 2;

	// Only a jump the forward walk cannot absorb is a seek. Re-seeking to every position the
	// playhead passes would decode from a key frame for each one and show almost none of them.
	if (decide_movie_preview_seek(position, source_time, tolerance, preview.sought))
	{
		_state._player->seek(preview.session, source_time, !playing);
	}
}

void movie_view::preview_source_opened(const size_t slot, const int clip_index, const core::file_path path,
                                       std::shared_ptr<av_session> ses)
{
	if (slot >= _preview_sources.size()) return;

	auto& preview = _preview_sources[slot];
	preview.opening = false;

	// The slot may have moved to another clip while the file was opening. A session for a clip
	// nothing is drawing is closed rather than adopted: lifetime is not currency.
	if (!ses || preview.index != clip_index || preview.path != path)
	{
		if (_state._player) _state._player->close_frames(slot, ses);
		return;
	}

	// Left paused. A slot opened ahead of its transition must wait at its in point, and one that is
	// already contributing is set playing by the next paint.
	preview.session = std::move(ses);
	preview.texture.reset();

	_state.invalidate_view(view_invalid::view_redraw);
}

void movie_view::close_preview_source(const size_t slot)
{
	if (slot >= _preview_sources.size()) return;

	auto& preview = _preview_sources[slot];
	if (preview.index < 0 && !preview.session && !preview.opening) return;

	if (_state._player) _state._player->close_frames(slot, preview.session);

	preview = {};
}

void movie_view::close_preview_sources()
{
	for (size_t slot = 0; slot < _preview_sources.size(); ++slot) close_preview_source(slot);
}

// The endpoint is opened on the first play rather than when the view is entered: a movie that is
// only being assembled has nothing to say, and holding an audio device open to say it is rude.
void movie_view::start_preview_audio()
{
	// Set again by the reset below when there is a device to prime. Without one there is nothing to
	// wait for, and a flag left over from before would hold the picture for ever.
	_preview_audio_priming = false;

	if (!_preview_device)
	{
		_preview_device = platform::create_audio_output({}, preview_audio_ring_seconds);

		// No endpoint is not a failure the user has to be told about: the preview is silent, which
		// is what it was before it could speak at all.
		if (!_preview_device) return;

		const auto format = av_audio_info(_preview_device->format());

		// write_device_samples speaks float, 16-bit and 32-bit; an endpoint mixing in anything else
		// is left silent rather than fed noise.
		if (format.sample_rate == 0 || format.channel_count() == 0 || format.bytes_per_sample() == 0 ||
		    format.sample_fmt == prop::audio_sample_t::none)
		{
			_preview_device.reset();
			return;
		}

		_preview_audio_buffer.init(format);
		const auto rate = static_cast<int>(format.sample_rate);

		// The windows hold samples at whatever rate the last endpoint wanted, so a different rate
		// takes them with it.
		if (rate != _preview_audio_rate)
		{
			for (auto& entry : _preview_audio) entry = {};
			_preview_audio_rate = rate;
		}
	}

	reset_preview_audio();
}

void movie_view::stop_preview_audio()
{
	_preview_audio_priming = false;
	if (!_preview_device) return;

	_preview_device->stop();
	_preview_audio_buffer.clear();
}

void movie_view::drop_preview_device()
{
	_preview_device.reset();
	_preview_audio_buffer.clear();
	_preview_audio_priming = false;
}

// Everything queued was mixed for where the playhead was going, so a playhead that has gone
// somewhere else drops it and the sound primes again from where the playhead is. The generation is
// what stops a chunk built before the move being appended to one built after it.
void movie_view::reset_preview_audio()
{
	if (!_preview_device) return;

	++_preview_audio_generation;
	_preview_audio_buffer.clear();
	_preview_audio_time = _movie_state.playhead;
	_preview_device->reset();
	_preview_audio_priming = true;
	_preview_audio_priming_since = core::now_ms();
}

void movie_view::pump_preview_audio()
{
	if (!_preview_device || _preview_audio_rate <= 0) return;

	if (_preview_device->is_device_lost())
	{
		drop_preview_device();
		return;
	}

	const auto& project = _movie_state.project;
	const auto format = av_audio_info(_preview_device->format());
	const auto channels = format.channel_count();
	const auto sample_bytes = format.bytes_per_sample();

	if (channels == 0 || sample_bytes == 0)
	{
		drop_preview_device();
		return;
	}

	// The sound has to stay where the picture is. A queue that ran out behind the playhead -- a stall
	// longer than the lead -- or one left far ahead of it by a jump back, or sound piling up because
	// the endpoint stopped taking it, restarts from the playhead rather than playing out of step with
	// the picture for the rest of the movie. The endpoint's own clock is not asked: a Bluetooth
	// headset reports a latency that is not a drift, and an endpoint whose clock does not move would
	// restart the sound for ever.
	if (!_preview_audio_priming && (_preview_audio_time < _movie_state.playhead ||
	                                _preview_audio_time > _movie_state.playhead + preview_audio_lead * 2 ||
	                                _preview_audio_buffer.seconds() > preview_audio_lead))
	{
		reset_preview_audio();
	}

	// While priming, a window still being read holds the start back so the movie begins with its
	// sound. Once playing it is silence instead: a gap is shorter than the restart a stall costs, and
	// the sound comes back in step as soon as the window arrives.
	const auto waited = static_cast<double>(core::now_ms() - _preview_audio_priming_since) / 1000.0;
	const auto may_wait = _preview_audio_priming && waited < preview_audio_max_priming;
	const auto target = std::min(duration(), _movie_state.playhead + preview_audio_lead);

	std::vector<int32_t> mixed;
	std::vector<uint8_t> chunk;

	while (_preview_audio_time < target)
	{
		const auto seconds = std::min(preview_audio_chunk, target - _preview_audio_time);
		const auto frames = static_cast<size_t>(std::llround(seconds * _preview_audio_rate));
		if (frames == 0) break;

		mixed.assign(frames * 2, 0);

		// The same decision the picture is composed from, at the same instant, so the sound and the
		// frame cannot disagree about which clips are playing or at what level. Each clip's level is
		// ramped to where the decision has it at the chunk's end, so a crossfade and a sound letting go
		// are smooth rather than a step every chunk.
		const auto frame = project.frame(_preview_audio_time);
		const auto next = project.frame(_preview_audio_time + static_cast<double>(frames) / _preview_audio_rate);
		auto unread = false;

		const auto mix = [&](const movie_frame_source& source)
		{
			// The fade at the movie's ends is a fade of the movie, not of its picture.
			const auto from = source.sound * (1.0 - frame.fade_to_black);
			const auto to = movie_sound_level(next, source.index);
			if (source.index < 0 || (from <= 0.0 && to <= 0.0)) return;

			const auto& clip = project.clips()[source.index];
			const auto sound = movie_clip_sound(clip);
			if (clip.is_missing || sound.is_empty()) return;

			auto window_start = 0.0;
			const auto pcm = preview_pcm(sound, source.sound_time, window_start);

			if (!pcm)
			{
				unread = true;
				return;
			}

			const auto first = static_cast<int64_t>(
								   std::llround((source.sound_time - window_start) * _preview_audio_rate)) *
			                   2;

			for (size_t i = 0; i < mixed.size(); ++i)
			{
				const auto at = first + static_cast<int64_t>(i);
				if (at < 0 || at >= static_cast<int64_t>(pcm->size())) continue;

				const auto weight = from + (to - from) * static_cast<double>(i / 2) / static_cast<double>(frames);
				mixed[i] += static_cast<int32_t>(std::lround((*pcm)[static_cast<size_t>(at)] * weight));
			}
		};

		mix(frame.a);
		mix(frame.b);

		if (unread && may_wait) break;

		chunk.assign(frames * channels * sample_bytes, 0);
		write_device_samples(chunk.data(), mixed, channels, format.sample_fmt);

		_preview_audio_buffer.append(chunk.data(), static_cast<uint32_t>(chunk.size()), _preview_audio_time,
		                             _preview_audio_generation);

		_preview_audio_time += static_cast<double>(frames) / _preview_audio_rate;
	}

	prefetch_preview_audio();

	// The user's media volume, as the player applies it. Past 100% is a gain the player puts on its
	// decoded samples, and this mixer has none, so it stops at full.
	_preview_device->set_volume(static_cast<float>(std::clamp(setting.media_volume, 0, 1000)) / 1000.0f);

	if (!_preview_audio_buffer.is_empty()) _preview_audio_buffer.write_to(*_preview_device);

	// Started once the lead is queued, so the device begins on a cushion rather than on a sliver it
	// would run through before the next tick.
	if (_preview_audio_priming && (_preview_audio_time >= target - 0.001 || !may_wait))
	{
		_preview_audio_priming = false;
		_preview_device->start();
	}
}

void movie_view::prefetch_preview_audio()
{
	const auto& project = _movie_state.project;
	const auto total = duration();

	for (const auto reach : {preview_audio_prefetch_near, preview_audio_prefetch_far})
	{
		const auto ahead = _preview_audio_time + reach;
		if (ahead >= total) break;

		const auto frame = project.frame(ahead);

		for (const auto& source : {frame.a, frame.b})
		{
			if (source.index < 0) continue;

			const auto& clip = project.clips()[source.index];
			const auto sound = movie_clip_sound(clip);
			if (clip.is_missing || sound.is_empty()) continue;

			auto window_start = 0.0;
			preview_pcm(sound, source.sound_time, window_start);
		}
	}
}

std::shared_ptr<const std::vector<int16_t>> movie_view::preview_pcm(const movie_sound& sound, const double sound_time,
                                                                    double& window_start)
{
	if (_preview_audio_rate <= 0) return {};

	const auto window = preview_audio_window(sound, sound_time);
	window_start = window.start;

	// Nothing of the item is left to hear at this instant. That is silence, not a read to wait for:
	// answered as unread, it would hold the start of playback for the whole priming allowance.
	if (window.end <= window.start)
	{
		static const auto silence = std::make_shared<const std::vector<int16_t>>();
		return silence;
	}

	const auto stamp = ++_preview_audio_wanted;
	auto* oldest = &_preview_audio.front();

	for (auto& entry : _preview_audio)
	{
		if (entry.path == sound.path && entry.song == sound.song && entry.start == window.start &&
		    entry.end == window.end && entry.sample_rate == _preview_audio_rate)
		{
			entry.wanted = stamp;

			// An Undo can bring back a clip measured before; its first window is still here to judge.
			if (entry.pcm && window.start == sound.start)
			{
				judge_opening_sound(sound.path, sound.song, sound.start, *entry.pcm);
			}

			return entry.pcm;
		}

		if (entry.wanted < oldest->wanted) oldest = &entry;
	}

	*oldest = {};
	oldest->path = sound.path;
	oldest->song = sound.song;
	oldest->start = window.start;
	oldest->end = window.end;
	oldest->sample_rate = _preview_audio_rate;
	oldest->wanted = stamp;

	const auto path = sound.path;
	const auto song = sound.song;
	const auto start = window.start;
	const auto end = window.end;
	const auto rate = _preview_audio_rate;
	const auto source_generation = _preview_audio_source_generation;
	oldest->source_generation = source_generation;
	auto loaded = _scope.guard([this, path, song, start, end, rate, source_generation](std::vector<int16_t> pcm)
	{ preview_pcm_loaded(path, song, start, end, rate, source_generation, std::move(pcm)); });

	// Not the render queue: the preview's pictures must not wait behind sound the playhead has not
	// reached yet.
	_state.queue_async(async_queue::load, [loaded = std::move(loaded), path, song, start, end, rate, &s = _state]
	{
		std::vector<int16_t> pcm;
		av_format_decoder decoder;

		if (open_movie_audio(decoder, path, media_intent::playback, song))
		{
			decoder.init_streams(-1, -1, false, false, false);
			pcm = decoder.extract_audio_pcm_range(rate, start, end - start);
		}

		s.queue_ui([loaded, pcm = std::move(pcm)]() mutable { loaded(std::move(pcm)); });
	});

	return {};
}

void movie_view::preview_pcm_loaded(const core::file_path path, const int song, const double start, const double end,
                                    const int sample_rate, const int source_generation, std::vector<int16_t> pcm)
{
	if (!should_accept_movie_preview_pcm_loaded(_preview_audio_source_generation, source_generation)) return;

	// The window may have been replaced while it was read. Sound for a window nothing is waiting on
	// is dropped rather than kept: lifetime is not currency here either.
	for (auto& entry : _preview_audio)
	{
		if (!entry.pcm && entry.path == path && entry.song == song && entry.start == start && entry.end == end &&
		    entry.sample_rate == sample_rate && entry.source_generation == source_generation)
		{
			entry.pcm = std::make_shared<const std::vector<int16_t>>(std::move(pcm));
			judge_opening_sound(path, song, start, *entry.pcm);
			return;
		}
	}
}

// The first window of an item's sound holds exactly what a crossfade bringing the clip in would mix, so
// that is what is judged, rather than the file being read a second time to ask.
void movie_view::judge_opening_sound(const core::file_path path, const int song, const double start,
                                     const std::vector<int16_t>& pcm)
{
	auto& project = _movie_state.project;

	for (size_t i = 0; i < project.size(); ++i)
	{
		const auto& clip = project.clips()[i];
		if (clip.sound_checked_at == clip.start) continue;

		const auto sound = movie_clip_sound(clip);
		if (sound.is_empty() || sound.path != path || sound.song != song || sound.start != start) continue;

		auto measured = clip;
		measured.sound_checked_at = clip.start;
		measured.sound_is_quiet = movie_opening_is_quiet(pcm, _preview_audio_rate);
		project.replace_quietly(i, measured);
	}
}

void movie_view::retire_source_state()
{
	close_clip_session();
	close_preview_sources();
	stop_preview_audio();
	if (should_clear_movie_preview_audio_after_source_retire(true))
	{
		_preview_audio_source_generation = next_movie_preview_audio_source_generation(_preview_audio_source_generation);
		for (auto& entry : _preview_audio) entry = {};
	}
	if (_sources) _sources->clear();
	_texture_a.reset();
	_texture_b.reset();
	_drawn_a.reset();
	_drawn_b.reset();
}

render::texture_ptr movie_view::clip_texture(render::draw_context& dc)
{
	if (!_clip_session || _movie_state.playing != movie_view_state::playing_t::clip) return {};

	if (!_clip_texture) _clip_texture = dc.create_texture();
	if (!_clip_texture) return {};

	// A session with nothing new leaves the texture holding the frame it last gave, which is what
	// should stay on screen between frames.
	_clip_session->update_texture(_clip_texture);

	return _clip_texture->is_valid() ? _clip_texture : render::texture_ptr{};
}

void movie_view::seek(const double time)
{
	_movie_state.playhead = std::clamp(time, 0.0, duration());

	// The user has said where to look, so the preview stops answering for the focused clip.
	_show_focus_frame = false;

	// Everything queued was mixed for where the playhead was going.
	reset_preview_audio();

	if (_movie_state.playing == movie_view_state::playing_t::clip)
	{
		_movie_state.playing = movie_view_state::playing_t::nothing;
		close_clip_session();
	}

	_state.invalidate_view(view_invalid::view_redraw);
}

void movie_view::seek_preview_only(const double source_time)
{
	_preview_override = source_time;
	_state.invalidate_view(view_invalid::view_redraw);
}

void movie_view::end_preview_override()
{
	if (!_preview_override) return;
	_preview_override.reset();
	_state.invalidate_view(view_invalid::view_redraw);
}

void movie_view::step_clip(const bool forward)
{
	const auto& project = _movie_state.project;
	if (project.is_empty()) return;

	const auto timing = project.timing();
	const auto playing = _movie_state.playing == movie_view_state::playing_t::movie;
	const auto next = movie_step_target(timing.starts, project.current(), playing, _movie_state.playhead, forward);

	select_clip(next, false, false);

	// While the movie plays, stepping is the transport's skip: playback carries on from the clip's
	// start. Parking on its first frame instead froze the picture while the sound played on.
	if (playing && next < timing.starts.size()) seek(timing.starts[next]);
}

// Picking a clip parks the preview on that clip's first kept frame and puts the playhead at its
// start. The playhead alone is not enough: at a crossfade the movie's instant at a clip's start is
// the *previous* clip at full weight, so seeking there would show everything except what was
// clicked.
void movie_view::show_focused_clip()
{
	const auto& project = _movie_state.project;
	if (project.is_empty()) return;

	const auto timing = project.timing();
	const auto index = project.current();
	if (index >= timing.starts.size()) return;

	_preview_override.reset();
	_show_focus_frame = true;
	_movie_state.playhead = timing.starts[index];
}

void movie_view::select_clip(const size_t index, const bool extend, const bool toggle)
{
	_movie_state.project.select(index, extend, toggle);
	if (_timeline) _timeline->reveal(_movie_state.project.current());
	if (should_rewind_movie_clip_after_document_focus_change(true)) rewind_clip_player();
	show_focused_clip();
	read_document();
	changed(false);
}

void movie_view::set_focus(const size_t index)
{
	_movie_state.project.focus(index);
	if (_timeline) _timeline->reveal(index);
	if (should_rewind_movie_clip_after_document_focus_change(true)) rewind_clip_player();
	show_focused_clip();
	read_document();
	changed(false);
}

// The clip player belongs to the focused clip, so moving focus retires it. Without this a position
// left over from the last clip could land inside the new one and play it from the middle.
void movie_view::rewind_clip_player()
{
	const auto* const clip = _movie_state.project.current_clip();

	if (_movie_state.playing == movie_view_state::playing_t::clip)
	{
		_movie_state.playing = movie_view_state::playing_t::nothing;
	}

	close_clip_session();
	_movie_state.clip_playhead = rewound_movie_clip_playhead(clip);
}

void movie_view::stop_playback()
{
	if (!should_retire_movie_clip_session_for_stop(_movie_state.playing)) return;

	_movie_state.playing = movie_view_state::playing_t::nothing;
	close_clip_session();
	stop_preview_audio();
	_state.invalidate_view(view_invalid::view_redraw | view_invalid::command_state);
}

void movie_view::select_all()
{
	_movie_state.project.select_all();
	changed(false);
}

void movie_view::move_selection(const size_t to)
{
	_movie_state.project.move_selection(to);
	if (_timeline) _timeline->reveal(_movie_state.project.current());
	changed();
}

void movie_view::send_selection_to_end()
{
	move_selection(_movie_state.project.size());
}

// The timeline's menu is about its clips; anywhere else in Movie offers Movie's own commands.
view_menu movie_view::context_menu(const pointi loc)
{
	if (!_timeline || !_timeline->bounds.contains(loc)) return view_base::context_menu(loc);

	// Right-clicking outside the selection moves it, as everywhere else: the menu must act on what
	// the user just pointed at, not on what happened to be selected before. Picking it stops playback
	// as a click does, rather than parking the picture on it while the sound plays on.
	if (const auto index = _timeline->hit(loc); index >= 0 && !_movie_state.project.is_selected(index))
	{
		stop_playback();
		select_clip(static_cast<size_t>(index), false, false);
	}

	return {
		.list =
			{
				commands::tool_movie_send_to_end,
				commands::tool_movie_remove,
				commands::tool_movie_relink,
				commands::none,
				commands::tool_movie_select_all,
				commands::tool_movie_add,
				commands::tool_movie_add_text,
			},
	};
}

recti movie_view::keyboard_bounds() const
{
	return _timeline ? _timeline->current_tile_bounds() : recti{};
}

void movie_view::changed(const bool relayout)
{
	if (_controls)
	{
		// Moving focus between a photo and a video swaps the clip controls. The panel is a window of
		// its own that no view relayout reaches, so a control shown or hidden here is positioned now,
		// or a hidden checkbox stays drawn over the trim control that replaced it.
		if (_controls->update_for_document()) _controls->frame().layout();
		_controls->populate();
	}

	_movie_state.playhead = std::clamp(_movie_state.playhead, 0.0, duration());

	invalidate_controls();
	_state.invalidate_view(view_invalid::view_redraw | view_invalid::command_state |
	                       (relayout ? view_invalid::view_layout : view_invalid::none));
}

// The panel is its own window with its own frame, so invalidating the view does not repaint it.
// Without this the clip frame only caught up when a pointer happened to wander over the panel.
void movie_view::invalidate_controls() const
{
	if (_controls) _controls->frame().invalidate();
}

// What is typed is the document's at once, so the preview and the strip show it as it is typed. The item
// is the focused one, which the preview is parked on unless the movie is playing.
void movie_view::text_changed()
{
	auto& project = _movie_state.project;
	if (!project.current_clip()) return;

	project.text(project.current(), panel_text(_movie_state.item_text), movie_edit_group::text);
	if (!_movie_state.is_playing()) show_focused_clip();

	// A caption's words change how long it shows, which the movie's length does not depend on, so only
	// the strip and the preview need drawing again.
	changed(false);
}

void movie_view::stabilize_changed()
{
	auto& project = _movie_state.project;
	const auto* const clip = project.current_clip();
	if (!clip || clip->stabilize == _movie_state.stabilize) return;

	auto updated = *clip;
	updated.stabilize = _movie_state.stabilize;
	project.replace(project.current(), updated);
	changed(false);
}

void movie_view::short_changed()
{
	auto& project = _movie_state.project;
	const auto kind = _movie_state.youtube_short ? movie_kind::youtube_short : movie_kind::movie;
	if (project.kind() == kind) return;

	// The frame changes shape, and a Short may be shorter: what was playing was playing another movie.
	stop_playback();
	project.kind(kind);
	for (auto& backdrop : _backdrops) backdrop = {};
	_movie_state.playhead = std::min(_movie_state.playhead, duration());
	changed();
}

void movie_view::end_edit_group()
{
	_movie_state.project.end_edit_group();
}

void movie_view::hold_changed(const movie_edit_group group)
{
	auto& project = _movie_state.project;
	const auto* const clip = project.current_clip();
	if (!clip || !(clip->is_photo || clip->is_text)) return;

	// The panel speaks tenths. A length it is still showing is the document's own and is kept exactly --
	// a project's 4.25 s shows as 4.3 -- so choosing a value again changes nothing; one typed in is held
	// to the bounds any document is.
	const auto seconds = core::round(clip->duration() * 10) == _movie_state.hold_tenths
	                         ? clip->duration()
	                         : _movie_state.hold_tenths / 10.0;
	project.trim(project.current(), 0, seconds, group);
	changed();
}

void movie_view::trim_current(const double start, const double end)
{
	_preview_override.reset();
	_movie_state.project.trim(_movie_state.project.current(), start, end);
	changed();
}

void movie_view::reset_trim()
{
	auto& project = _movie_state.project;
	const auto* const clip = project.current_clip();
	if (!clip || clip->is_photo || clip->is_text) return;

	_preview_override.reset();
	project.trim(project.current(), 0, clip->source_duration > 0 ? clip->source_duration : clip->end);
	changed();
}

void movie_view::choose_song(const int song)
{
	auto& project = _movie_state.project;
	const auto* const clip = project.current_clip();
	if (!clip || !clip->is_audio || song < 1 || song > clip->songs || song == clip->song) return;

	// Another tune is another source, of another length, so what the clip kept of the last means nothing for it:
	// it is measured again and takes the whole of the new one, as a clip just added does.
	auto chosen = *clip;
	chosen.song = song;
	chosen.start = chosen.end = chosen.source_duration = 0;
	chosen.is_probed = false;

	stop_playback();
	_preview_override.reset();
	project.replace(project.current(), chosen);
	probe_clips();
	changed();
}

void movie_view::add_items(const df::item_set& items)
{
	add_paths(media_paths(items));
}

void movie_view::add_paths(const std::vector<core::file_path>& paths)
{
	add_paths_at(paths, _movie_state.project.size());
}

void movie_view::add_paths_at(const std::vector<core::file_path>& paths, const size_t at)
{
	if (paths.empty()) return;

	auto& project = _movie_state.project;
	std::vector<movie_clip> clips;
	clips.reserve(paths.size());

	for (const auto& path : paths)
	{
		clips.emplace_back(make_movie_clip(path));
	}

	// One Add, or one drop, is one undo step however many files it carried.
	project.insert_many(at, clips);
	if (_timeline) _timeline->reveal(project.current());

	probe_clips();
	read_document();
	rewind_clip_player();
	changed();
}

bool movie_view::drop_paths(const std::vector<core::file_path>& paths, const pointi loc)
{
	// Taken and ignored under a render, which works from the timeline as it stood when it began; refused, it
	// would fall through to the frame's own handling and copy the files into the folder Items shows.
	if (_progress.active) return true;

	std::vector<core::file_path> media;

	for (const auto& path : paths)
	{
		if (is_movie_source(files::file_type_from_name(path))) media.emplace_back(path);
	}

	if (media.empty()) return false;

	// Over the strip the drop lands where the marker showed it would; anywhere else there is no
	// position being pointed at, so it appends.
	const auto at = _timeline && _timeline->bounds.contains(loc) ? static_cast<size_t>(_timeline->drop_index(loc))
	                                                             : _movie_state.project.size();

	add_paths_at(media, at);
	return true;
}

void movie_view::drag_paths_over(const std::optional<pointi> loc)
{
	const auto inserts = loc && !_progress.active && _timeline && _timeline->bounds.contains(*loc);
	if (_timeline) _timeline->external_drag_over(inserts ? loc : std::nullopt);
}

void movie_view::remove_current()
{
	auto& project = _movie_state.project;
	if (project.is_empty()) return;

	if (should_retire_movie_clip_session_for_document_focus_change(true)) stop_playback();
	project.remove_selection();
	read_document();
	rewind_clip_player();
	changed();
}

// After the focused item, as a new page follows the one in view; the first item of an empty movie.
// Focused, with its words ready to be typed, and shown in the preview as the movie will show it.
void movie_view::add_text_screen()
{
	auto& project = _movie_state.project;
	const auto at = project.is_empty() ? 0 : project.current() + 1;

	if (should_retire_movie_clip_session_for_document_focus_change(true)) stop_playback();
	project.insert(at, make_movie_text({}));
	if (_timeline) _timeline->reveal(project.current());
	read_document();
	rewind_clip_player();
	show_focused_clip();
	changed();

	// Its words are what a screen is for, so the box takes them straight away. It starts empty: a word
	// put there for the user to replace is a word that ends up in a movie when they do not.
	if (_controls) _controls->_text_edit.focus();
}

void movie_view::undo()
{
	if (!_movie_state.project.can_undo()) return;

	if (should_retire_movie_clip_session_for_document_focus_change(true)) stop_playback();
	_movie_state.project.undo();

	// A snapshot taken before the probe answered holds clips it never measured. Left unprobed they
	// would never be ready to render, so they are measured again.
	probe_clips();
	read_document();
	changed();
}

// Probing is I/O, so it runs on a worker and comes back as detached values matched to clips by
// path, and tune. A clip whose source has moved keeps its stored times and stays marked missing.
movie_probe_result probe_movie_source(const core::file_path path, const int song)
{
	const auto attributes_before = platform::file_attributes(path);
	movie_probe_result probe;
	probe.path = path;
	probe.song = song;

	const auto* const mt = files::file_type_from_name(path);
	probe.is_photo = mt && mt->group == file_group::photo;
	probe.is_audio = mt && mt->group == file_group::audio;

	if (probe.is_photo)
	{
		const auto loaded = files{}.load(path, true);
		probe.found = loaded.success;
		probe.extent = upright_movie_extent(loaded.dimensions(), loaded.orientation());
	}
	else if (probe.is_audio)
	{
		// No picture of its own: Movie draws one, landscape in a movie and upright in a Short, for as long as the
		// file plays. Its frame rate is the rate its pictures move at, which a Short is made at; and a SID tune that
		// repeats says where, so a Short of it alone can end there.
		const auto tunes = movie_audio_songs(path);
		probe.songs = std::max(1, tunes.count);
		probe.first_song = tunes.start;
		probe.duration = movie_audio_seconds(path, song);
		probe.loop_end = movie_audio_loop_seconds(path, song);
		probe.found = probe.duration > 0;
		probe.extent = movie_audio_extent;
		probe.frame_rate = tunes.picture_rate;
	}
	else
	{
		av_format_decoder decoder;

		if (decoder.open(path, media_intent::metadata))
		{
			decoder.init_streams(-1, -1, false, true, false);

			const auto info = decoder.info();
			probe.found = info.has_video;
			probe.extent = upright_movie_extent(info.display_dimensions, info.display_orientation);
			probe.duration = std::max(0.0, info.end - info.start);
			probe.frame_rate = movie_source_frame_rate(info.video_frame_rate, decoder.video_average_frame_rate());
		}
	}

	const auto attributes_after = platform::file_attributes(path);
	probe.changed_during_probe = attributes_before.exists() != attributes_after.exists() ||
	                             attributes_before.modified != attributes_after.modified ||
	                             attributes_before.size != attributes_after.size;
	return probe;
}

bool movie_opening_is_quiet(const std::vector<int16_t>& pcm, const int sample_rate)
{
	const auto heard = static_cast<size_t>(std::llround(movie_crossfade_seconds * std::max(0, sample_rate))) * 2;
	return movie_sound_is_quiet(std::span<const int16_t>(pcm.data(), std::min(pcm.size(), heard)));
}

movie_sound_probe probe_movie_sound(const core::file_path path)
{
	movie_sound_probe probe;
	probe.path = path;
	// Whatever plays the file's sound for Movie measures it: a SID tune's own length, or the decoder's for any
	// other file with a sound track. Zero for a file with no sound to play.
	probe.duration = movie_audio_seconds(path);
	probe.found = probe.duration > 0;
	return probe;
}

void movie_view::probe_clips()
{
	// Each source once: a file, or for a SID file each of its tunes the timeline plays. And each sound file once.
	std::vector<std::pair<core::file_path, int>> wanted;
	std::vector<core::file_path> sounds;

	for (const auto& clip : _movie_state.project.clips())
	{
		if (clip.has_sound_file() && !clip.sound_file_is_probed && !movie_path_list_contains(sounds, clip.sound_file))
		{
			sounds.emplace_back(clip.sound_file);
		}

		if (clip.is_probed) continue;
		const std::pair source{clip.path, clip.song};
		if (std::find(wanted.begin(), wanted.end(), source) == wanted.end()) wanted.emplace_back(source);
	}

	if (wanted.empty() && sounds.empty()) return;

	const auto generation = ++_probe_generation;
	// What the user did, not what was measured: a clip's sound heard during playback changes the document
	// too, and must not throw a probe's answers away again and again while the movie plays.
	const auto revision = _movie_state.project.edit_revision();
	auto probed = _scope.guard([this, generation, revision](const std::vector<movie_probe_result>& results,
	                                                        const std::vector<movie_sound_probe>& heard)
	{
		if (generation != _probe_generation) return;
		if (revision != _movie_state.project.edit_revision())
		{
			probe_clips();
			return;
		}
		apply_probe(results, heard);
	});

	_state.queue_async(async_queue::load, [probed = std::move(probed), wanted, sounds, &s = _state]
	{
		std::vector<movie_probe_result> results;
		results.reserve(wanted.size());

		for (const auto& [path, song] : wanted)
		{
			results.emplace_back(probe_movie_source(path, song));
		}

		std::vector<movie_sound_probe> heard;
		heard.reserve(sounds.size());
		for (const auto& path : sounds) heard.emplace_back(probe_movie_sound(path));

		s.queue_ui([probed, results = std::move(results), heard = std::move(heard)]() mutable
		{ probed(results, heard); });
	});
}

void movie_view::apply_probe(const std::vector<movie_probe_result>& results,
                             const std::vector<movie_sound_probe>& sounds)
{
	auto& project = _movie_state.project;
	auto changed_any = false;
	auto retry_any = false;
	constexpr auto max_probe_retries = 2;
	auto retry_updates = decide_movie_changed_probe_retries(results, _probe_retries, max_probe_retries);

	for (size_t i = 0; i < project.size(); ++i)
	{
		const auto& clip = project.clips()[i];
		if (clip.is_probed) continue;

		const auto found = std::find_if(results.begin(), results.end(), [&](const movie_probe_result& r)
		{ return r.path == clip.path && r.song == clip.song; });

		if (found == results.end()) continue;

		auto updated = clip;

		if (found->changed_during_probe)
		{
			if (movie_path_list_contains(retry_updates.retry_paths, clip.path))
			{
				retry_any = true;
				continue;
			}
			if (!movie_path_list_contains(retry_updates.missing_paths, clip.path)) continue;

			updated.is_probed = true;
			updated.is_missing = true;
			project.replace_quietly(i, updated);
			changed_any = true;
			continue;
		}

		_probe_retries.erase(clip.path);
		project.replace_quietly(i, apply_movie_probe(clip, *found));
		changed_any = true;
	}

	for (size_t i = 0; i < project.size(); ++i)
	{
		const auto& clip = project.clips()[i];
		if (!clip.has_sound_file() || clip.sound_file_is_probed) continue;

		const auto found = std::ranges::find_if(sounds, [&clip](const movie_sound_probe& r)
		{ return r.path == clip.sound_file; });

		if (found == sounds.end()) continue;

		project.replace_quietly(i, apply_movie_sound_probe(clip, *found));
		changed_any = true;
	}

	if (should_erase_movie_probe_retry_after_missing(!retry_updates.missing_paths.empty()))
	{
		for (const auto& path : retry_updates.missing_paths) _probe_retries.erase(path);
	}

	if (changed_any)
	{
		// A probe can only have measured clips, so only the clip half of the panel can have moved.
		read_document();
		changed();
	}

	if (retry_any) probe_clips();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Project files
///////////////////////////////////////////////////////////////////////////////////////////////////

std::vector<platform::file_dialog_filter> movie_project_filters()
{
	return {
		{std::string(tt.movie_project_files.sv()), "*.dfv"},
	};
}

namespace
{
	// A project file is a document, not a stream: a refusal is better than reading a gigabyte of something that was
	// never a project.
	constexpr uint64_t max_project_bytes = 32 * 1024 * 1024;
}

std::string write_movie_project_file(const core::file_path path, const std::string_view text, const bool fail_if_exists)
{
	return save_file_replacing(path, {std::bit_cast<const uint8_t*>(text.data()), text.size()}, fail_if_exists);
}

void movie_view::load_project(const core::file_path path)
{
	if (_project_io_active) return;

	if (!confirm_save_or_discard([this, path] { load_project(path); })) return;

	_project_io_active = true;
	const auto generation = ++_project_io_generation;
	const auto revision = _movie_state.project.edit_revision();
	_state.invalidate_view(view_invalid::command_state);

	auto read = _scope.guard([this, path, generation, revision](movie_load_result loaded)
	{
		if (generation != _project_io_generation) return;

		_project_io_active = false;
		_state.invalidate_view(view_invalid::command_state);

		if (!loaded)
		{
			make_dlg(_host.owner())
				->show_message(icon_index::error, tt.movie_title,
			                   str_format(tt.movie_open_failed_fmt.sv(), path.name().sv()));
			return;
		}

		auto result = std::make_shared<movie_load_result>(std::move(loaded));
		const auto apply = [this, path, result]
		{
			if (should_retire_movie_sources_after_project_change(true))
			{
				stop_playback();
				retire_source_state();
			}
			_movie_state.project.reset(std::move(result->clips), path, result->kind);
			_movie_state.load_problems = static_cast<int>(result->problems.size());
			_probe_retries.clear();
			read_document();
			probe_clips();
			if (_timeline) _timeline->reveal(0);
			if (should_rewind_movie_clip_after_document_focus_change(true)) rewind_clip_player();
			seek(0);
			changed();
		};

		if (revision != _movie_state.project.edit_revision())
		{
			if (confirm_save_or_discard(apply)) apply();
			return;
		}

		apply();
	});

	_state.queue_async(async_queue::load, [read = std::move(read), path, &s = _state, function = __FUNCTION__]
	{
		movie_load_result loaded;

		try
		{
			const auto text = read_text_file(path, max_project_bytes);
			if (!text.empty()) loaded = read_dfv(text, path.folder());
		}
		catch (const std::exception& e)
		{
			core::log(function, e.what());
		}
		catch (...)
		{
			core::log(function, "project read failed");
		}

		s.queue_ui([read, loaded = std::move(loaded)]() mutable { read(std::move(loaded)); });
	});
}

void movie_view::open_project()
{
	std::vector<core::file_path> paths;
	if (!platform::prompt_for_open_paths(paths, movie_project_filters(), false) || paths.empty()) return;

	load_project(paths.front());
}

void movie_view::save_project()
{
	save_project({});
}

void movie_view::save_project(std::function<void(bool)> complete)
{
	if (_project_io_active)
	{
		if (complete) complete(false);
		return;
	}

	auto path = _movie_state.project.path();

	if (path.is_empty())
	{
		path = core::folder_path(platform::known_path(platform::known_folder::video))
		           .combine_file_ext(std::string(tt.movie_title.sv()), ".dfv");
	}

	if (!platform::prompt_for_save_path(path, movie_project_filters()))
	{
		if (complete) complete(false);
		return;
	}

	const auto revision = _movie_state.project.edit_revision();
	auto text = write_dfv(_movie_state.project.clips(), path.folder(), _movie_state.project.kind());
	const auto generation = ++_project_io_generation;
	_project_save_complete = std::move(complete);
	_project_io_active = true;
	_state.invalidate_view(view_invalid::command_state);

	auto written = _scope.guard([this, path, revision, generation](const std::string& error)
	{
		if (generation != _project_io_generation) return;

		_project_io_active = false;
		_state.invalidate_view(view_invalid::command_state);
		const auto saved = error.empty();
		auto document_clean = false;

		if (saved)
		{
			_movie_state.project.mark_saved(path, revision);
			// Saved is the whole of what the file now holds: a line the open skipped is gone.
			_movie_state.load_problems = 0;
			document_clean = !_movie_state.project.is_modified();
			changed(false);
		}
		else
		{
			make_dlg(_host.owner())
				->show_message(icon_index::error, tt.movie_title,
			                   str_format(tt.movie_save_failed_fmt.sv(), path.name().sv()));
		}

		auto complete = std::move(_project_save_complete);
		if (complete) complete(saved && document_clean);
	});

	// Not the work queue: a render holds that one thread for its whole length, and a save queued
	// behind it would leave Save, Open and leaving Movie disabled until the render ended.
	_state.queue_async(async_queue::load,
	                   [written = std::move(written), path, text = std::move(text), &s = _state]() mutable
	{
		std::string error;

		try
		{
			error = write_movie_project_file(path, text);
		}
		catch (const std::exception& e)
		{
			error = e.what();
		}
		catch (...)
		{
			error = "project write failed";
		}

		s.queue_ui([written, error = std::move(error)]() mutable { written(error); });
	});
}

void movie_view::add_files()
{
	std::vector<core::file_path> paths;

	const std::vector<platform::file_dialog_filter> filters{
		{std::string(tt.movie_media_files.sv()), movie_source_patterns()}};

	if (!platform::prompt_for_open_paths(paths, filters, true)) return;

	add_paths(paths);
}

bool movie_view::has_missing_clips() const
{
	const auto& clips = _movie_state.project.clips();
	return std::any_of(clips.begin(), clips.end(), [](const movie_clip& c) { return c.is_lost(); });
}

void movie_view::relink_missing()
{
	if (!has_missing_clips() || _project_io_active) return;

	core::folder_path folder;
	if (!platform::browse_for_folder(folder) || folder.is_empty()) return;

	struct relink_candidate
	{
		size_t index = 0;
		core::file_path original;
		core::file_path candidate;
	};

	std::vector<relink_candidate> candidates;
	const auto& project = _movie_state.project;

	for (size_t i = 0; i < project.size(); ++i)
	{
		const auto& clip = project.clips()[i];
		if (!clip.is_lost()) continue;

		candidates.emplace_back(relink_candidate{i, clip.path, folder.combine_file(clip.path.name())});
	}

	_project_io_active = true;
	const auto generation = ++_project_io_generation;
	_state.invalidate_view(view_invalid::command_state);

	auto relinked = _scope.guard([this, generation](const bool failed, const std::vector<relink_candidate>& found)
	{
		if (generation != _project_io_generation) return;

		_project_io_active = false;
		_state.invalidate_view(view_invalid::command_state);
		if (failed)
		{
			make_dlg(_host.owner())->show_message(icon_index::error, tt.movie_title, tt.platform_text.error_unknown);
			return;
		}

		auto& project = _movie_state.project;
		std::vector<std::pair<size_t, movie_clip>> replacements;

		for (const auto& candidate : found)
		{
			if (candidate.index >= project.size()) continue;
			const auto& clip = project.clips()[candidate.index];
			if (!clip.is_lost() || clip.path != candidate.original) continue;

			auto updated = clip;
			updated.path = candidate.candidate;
			updated.is_probed = false;
			replacements.emplace_back(candidate.index, std::move(updated));
		}

		if (replacements.empty())
		{
			make_dlg(_host.owner())->show_message(icon_index::error, tt.movie_title, tt.movie_relink_none);
			return;
		}

		project.replace_many(replacements);
		if (should_retire_movie_sources_after_project_change(true))
		{
			stop_playback();
			retire_source_state();
		}
		_probe_retries.clear();
		probe_clips();
		read_document();
		if (should_rewind_movie_clip_after_document_focus_change(true)) rewind_clip_player();
		changed();
	});

	_state.queue_async(async_queue::load, [relinked = std::move(relinked), candidates = std::move(candidates),
	                                       &s = _state, function = __FUNCTION__]() mutable
	{
		auto failed = false;

		try
		{
			std::erase_if(candidates,
			              [](const relink_candidate& candidate) { return !platform::exists(candidate.candidate); });
		}
		catch (const std::exception& e)
		{
			core::log(function, e.what());
			failed = true;
		}
		catch (...)
		{
			core::log(function, "relink probe failed");
			failed = true;
		}

		s.queue_ui([relinked, failed, candidates = std::move(candidates)]() mutable { relinked(failed, candidates); });
	});
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The render
//
// The preview is the render at display rate, so this runs the same decision -- calc_movie_frame --
// with the same weights and the same fit, at output resolution, and hands the result to the
// platform's encoder. It touches no Direct3D device: a driver update or a TDR mid-render would
// otherwise destroy an hour of work, and docs/movie.md#7-rendering is explicit that the display device is
// not the render's to use.
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	// One per clip a crossfade can hold open. The half-clip ceiling in movie_overlap stops a third
	// reaching across a short clip, so two is the whole of it.
	constexpr size_t render_slot_count = 2;

	// The decoders and audio buffers the render keeps open. Worker-owned and shared with nothing:
	// the request is a detached value, and so is everything opened from it.
	class movie_render_sources
	{
	public:
		movie_render_sources(const int frame_rate, core::cancel_token abandon) :
			_abandon(abandon), _frame_rate(std::max(1, frame_rate))
		{
		}

		// The frame `clip` contributes at `source_time`, decoded forward from where this slot's
		// decoder already sits. The render walks the movie in order, so every request but the first
		// of a clip is a step forward and costs no seek - and an audio clip's frames, drawn rather than
		// decoded, carry its tune or its bars on from the last.
		core::const_surface_ptr frame(const size_t slot, const movie_clip& clip, const double source_time,
		                              const sizei max_dim, const sizei shape = movie_audio_extent)
		{
			if (slot >= _slots.size()) return {};

			auto& state = _slots[slot];
			if (state.path != clip.path || state.song != clip.song) open(state, clip, max_dim);

			if (clip.is_photo) return state.photo;
			if (state.audio_frames) return state.audio_frames->frame(source_time, max_dim, _abandon, shape);
			if (!state.decoder) return {};

			core::surface_ptr surface;

			// Half a frame of slack: refining past that costs another walk of the group of pictures
			// for a picture that is the same one.
			return state.decoder->extract_frame_at(surface, max_dim, source_time, 0.5 / _frame_rate, _abandon)
			           ? upright_movie_frame(surface)
			           : core::const_surface_ptr{};
		}

		// One bounded chunk of an item's sound (movie_clip_sound) at the output rate, around `sound_time`. Walking
		// into the next chunk replaces it, so long clips keep complete audio without retaining their whole
		// soundtrack. Kept apart from the slot's picture: a sound file is not the file the picture comes from,
		// and asking for sound must not open the picture before frame() is asked for it.
		const std::vector<int16_t>& audio(const size_t slot, const movie_clip& clip, const int sample_rate,
		                                  const double sound_time, double& buffer_start)
		{
			static const std::vector<int16_t> none;
			if (slot >= _slots.size()) return none;

			auto& state = _slots[slot];
			auto& heard = state.sound;
			const auto sound = movie_clip_sound(clip);

			if (heard.path != sound.path || heard.song != sound.song)
			{
				heard = {};
				heard.path = sound.path;
				heard.song = sound.song;
			}

			const auto offset = std::max(0.0, sound_time - sound.start);
			const auto start = sound.start + std::floor(offset / movie_audio_cache_seconds) * movie_audio_cache_seconds;
			const auto end = std::min(sound.end, start + movie_audio_cache_seconds + movie_audio_overlap_seconds);
			buffer_start = start;

			if (!heard.read || heard.start != start || heard.end != end)
			{
				heard.read = true;
				heard.start = start;
				heard.end = end;
				heard.pcm.clear();

				if (!sound.is_empty() && end > start)
				{
					// Its own decoder: this one reads the stream end to end, and the picture's is
					// opened video-only and positioned wherever the playhead left it.
					av_format_decoder decoder;

					if (open_movie_audio(decoder, sound.path, media_intent::playback, sound.song))
					{
						decoder.init_streams(-1, -1, false, false, false);
						heard.pcm = decoder.extract_audio_pcm_range(sample_rate, start, end - start, _abandon);
					}
				}
			}

			return heard.pcm;
		}

	private:
		// The file a slot's sound is read from, and the chunk of it read last.
		struct sound_state
		{
			core::file_path path;
			int song = 0;
			std::vector<int16_t> pcm;
			bool read = false;
			double start = 0;
			double end = 0;
		};

		struct slot_state
		{
			core::file_path path;
			int song = 0;
			std::unique_ptr<av_format_decoder> decoder;
			std::unique_ptr<movie_audio_frames> audio_frames;
			core::const_surface_ptr photo;
			sound_state sound;
		};

		void open(slot_state& state, const movie_clip& clip, const sizei max_dim)
		{
			// The sound already read for the slot stays: it is keyed by its own file, not by the picture's.
			auto sound = std::move(state.sound);
			state = {};
			state.sound = std::move(sound);
			state.path = clip.path;
			state.song = clip.song;

			if (clip.is_photo)
			{
				// A photo is one frame however long it is held, so it is loaded once and reused for
				// every output frame it covers.
				if (max_dim.cx <= 0) return;
				const auto loaded = files{}.load(clip.path, false);
				if (loaded.success) state.photo = upright_movie_frame(loaded.to_surface(max_dim));
				return;
			}

			if (clip.is_audio)
			{
				state.audio_frames = std::make_unique<movie_audio_frames>(clip.path, clip.song);
				return;
			}

			auto opened = std::make_unique<av_format_decoder>();
			if (!opened->open(clip.path, media_intent::thumbnail)) return;

			opened->init_streams(-1, -1, false, true, true);
			if (opened->has_video()) state.decoder = std::move(opened);
		}

		std::array<slot_state, render_slot_count> _slots;
		core::cancel_token _abandon;
		int _frame_rate = movie_default_frame_rate;
	};
	// Adds one clip's picture into the canvas at `weight`. The canvas starts black and a frame's
	// weights sum to one, so adding is the whole of the mix: a single contributor lands unchanged,
	// and the letterbox stays black because black is what it is added to.
	void add_weighted(core::surface& canvas, const core::surface& src, const pointi at, const double weight)
	{
		const auto scaled = static_cast<uint32_t>(std::lround(std::clamp(weight, 0.0, 1.0) * 256.0));
		if (scaled == 0) return;

		const auto canvas_cx = static_cast<int>(canvas.width());
		const auto canvas_cy = static_cast<int>(canvas.height());
		const auto src_cx = static_cast<int>(src.width());
		const auto src_cy = static_cast<int>(src.height());

		for (auto y = 0; y < src_cy; ++y)
		{
			const auto dst_y = at.y + y;
			if (dst_y < 0 || dst_y >= canvas_cy) continue;

			const auto* const s = std::bit_cast<const uint32_t*>(src.pixels_line(y));
			auto* const d = std::bit_cast<uint32_t*>(canvas.pixels_line(dst_y));

			const auto first = std::max(0, -at.x);
			const auto last = std::min(src_cx, canvas_cx - at.x);

			for (auto x = first; x < last; ++x)
			{
				const auto in = s[x];
				const auto out = d[at.x + x];

				uint32_t result = 0xff000000u;

				for (auto shift = 0; shift < 24; shift += 8)
				{
					const auto v = ((out >> shift) & 0xffu) + ((((in >> shift) & 0xffu) * scaled) >> 8);
					result |= std::min(v, 255u) << shift;
				}

				d[at.x + x] = result;
			}
		}
	}

	// The movie's own fade to black, applied to the finished composite rather than drawn over it, so
	// what reaches the encoder is the pixels the preview showed.
	void darken(core::surface& canvas, const double fade)
	{
		const auto keep = static_cast<uint32_t>(std::lround(std::clamp(1.0 - fade, 0.0, 1.0) * 256.0));
		if (keep >= 256) return;

		const auto cx = static_cast<int>(canvas.width());

		for (auto y = 0; y < static_cast<int>(canvas.height()); ++y)
		{
			auto* const d = std::bit_cast<uint32_t*>(canvas.pixels_line(y));

			for (auto x = 0; x < cx; ++x)
			{
				const auto in = d[x];
				uint32_t result = 0xff000000u;

				for (auto shift = 0; shift < 24; shift += 8)
				{
					result |= ((((in >> shift) & 0xffu) * keep) >> 8) << shift;
				}

				d[x] = result;
			}
		}
	}

	// Adds one clip's samples into the chunk, its level ramping from `from` at the chunk's first sample to
	// `to` at its end, as the frame decision has it at either instant. Reading past the end of a buffer is
	// silence, which is what a clip whose audio is shorter than its picture contributes.
	void add_weighted_audio(std::vector<int16_t>& chunk, const std::vector<int16_t>& pcm, const double source_time,
	                        const int sample_rate, const double from, const double to)
	{
		if (pcm.empty() || (from <= 0.0 && to <= 0.0)) return;

		const auto first = static_cast<int64_t>(std::llround(source_time * sample_rate)) * 2;
		const auto frames = std::max<size_t>(1, chunk.size() / 2);

		for (size_t i = 0; i < chunk.size(); ++i)
		{
			const auto at = first + static_cast<int64_t>(i);
			if (at < 0 || at >= static_cast<int64_t>(pcm.size())) continue;

			const auto weight = from + (to - from) * static_cast<double>(i / 2) / static_cast<double>(frames);
			const auto mixed = chunk[i] + static_cast<int32_t>(std::lround(pcm[static_cast<size_t>(at)] * weight));
			chunk[i] = static_cast<int16_t>(std::clamp(mixed, -32768, 32767));
		}
	}

	// Where a source lands on the canvas: fitted, never stretched, letterboxed on black. The rule the
	// preview draws by, so the two cannot disagree about what a mixed-aspect movie looks like.
	recti fit_into(const sizei source, const sizei canvas)
	{
		const auto fitted = core::scale_dimensions(source, canvas, false);
		return recti(fitted).offset(recti(canvas).center() - recti(fitted).center());
	}

	// A Short's picture of another shape, whole in the middle of the frame over its backdrop scaled up to fill it,
	// as one opaque picture the size of the frame: a crossfade mixes it as it mixes any other.
	core::surface_ptr compose_on_backdrop(const core::const_surface_ptr& source, const sizei frame, av_scaler& scaler)
	{
		const auto backdrop = make_movie_backdrop(source, frame);
		core::surface_ptr result;
		if (!backdrop || !scaler.scale_surface(backdrop, result, frame) || result->dimensions() != frame) return {};

		const auto target = fit_into(source->dimensions(), frame);
		core::surface_ptr fitted;
		if (target.width() <= 0 || target.height() <= 0 || !scaler.scale_surface(source, fitted, target.extent()))
			return {};

		const auto rows = std::min(fitted->dimensions().cy, frame.cy - target.top);
		const auto columns = std::min(fitted->dimensions().cx, frame.cx - target.left);

		for (auto y = 0; y < rows; ++y)
		{
			const auto* const s = std::bit_cast<const uint32_t*>(fitted->pixels_line(y));
			auto* const d = std::bit_cast<uint32_t*>(result->pixels_line(target.top + y)) + target.left;
			for (auto x = 0; x < columns; ++x) d[x] = s[x] | 0xff000000u;
		}

		return result;
	}

	// Text over the finished picture, at its own straight alpha scaled by how far it has faded in.
	void blend_text(core::surface& canvas, const movie_text_layer& layer, const double opacity)
	{
		const auto scaled = static_cast<uint32_t>(std::lround(std::clamp(opacity, 0.0, 1.0) * 256.0));
		if (!layer.surface || scaled == 0) return;

		const auto& src = *layer.surface;
		const auto canvas_cx = static_cast<int>(canvas.width());
		const auto canvas_cy = static_cast<int>(canvas.height());
		const auto src_cx = static_cast<int>(src.width());
		const auto src_cy = static_cast<int>(src.height());

		for (auto y = 0; y < src_cy; ++y)
		{
			const auto dst_y = layer.at.y + y;
			if (dst_y < 0 || dst_y >= canvas_cy) continue;

			const auto* const s = std::bit_cast<const uint32_t*>(src.pixels_line(y));
			auto* const d = std::bit_cast<uint32_t*>(canvas.pixels_line(dst_y));

			const auto first = std::max(0, -layer.at.x);
			const auto last = std::min(src_cx, canvas_cx - layer.at.x);

			for (auto x = first; x < last; ++x)
			{
				const auto in = s[x];
				const auto a = ((in >> 24) * scaled) >> 8;
				if (a == 0) continue;

				const auto out = d[layer.at.x + x];
				uint32_t result = 0xff000000u;

				for (auto shift = 0; shift < 24; shift += 8)
				{
					const auto sv = (in >> shift) & 0xffu;
					const auto dv = (out >> shift) & 0xffu;
					result |= ((sv * a + dv * (255u - a) + 127u) / 255u) << shift;
				}

				d[layer.at.x + x] = result;
			}
		}
	}

	// The caption a render draws, kept while the same one shows, which is the seconds it runs over.
	struct render_text_cache
	{
		int index = -1;
		movie_text_layer layer;
	};

	// The text screens a render draws, each kept while it is on screen: two, for a crossfade between two.
	struct render_screen_cache
	{
		int index = -1;
		core::surface_ptr surface;
	};
}

// Text is sized to the frame's shorter side, so a portrait movie's text reads as well as a landscape
// one's, and set in Segoe UI, a plain face that reads at any size; the text engine stands its own in
// where a system has none.
static constexpr double movie_screen_text_size = 1.0 / 12.0;
static constexpr double movie_caption_text_size = 1.0 / 20.0;
static constexpr double movie_min_text_px = 8.0;
// How far up from the frame's bottom edge a caption sits, and how much of its width and height text may
// take. Text larger than that, such as a screen of credits, is set smaller until it fits, so no line is
// cut off.
static constexpr double movie_caption_margin = 0.06;
// A Short's caption sits this far above the fifth YouTube covers.
static constexpr double movie_short_caption_gap = 0.03;
static constexpr double movie_text_width = 0.84;
static constexpr double movie_text_height = 0.9;
// Text reads over any picture because a dark shadow lies under it: a black copy of its letters blurred wide and
// cast in no direction. Its spread is a Gaussian's sigma as a fraction of the text's size, so the shadow is the
// same at any frame size; one blur of thin strokes leaves them faint, so the blurred letters are darkened by the
// gain and held below fully black by the opacity.
static constexpr double movie_shadow_sigma = 0.22;
static constexpr float movie_shadow_gain = 3.4f;
static constexpr float movie_shadow_opacity = 0.88f;

namespace
{
	// Three box blurs one after another are a Gaussian to within a few percent, at a cost that does not grow with
	// its spread: the widths of the three for a Gaussian of sigma.
	std::array<int, 3> shadow_box_widths(const double sigma)
	{
		constexpr auto passes = 3.0;
		const auto ideal = std::sqrt(12.0 * sigma * sigma / passes + 1.0);
		auto lower = std::max(1, static_cast<int>(std::floor(ideal)));
		if (lower % 2 == 0) --lower;
		const auto upper = lower + 2;
		const auto narrow = std::lround(
			(12.0 * sigma * sigma - passes * lower * lower - 4.0 * passes * lower - 3.0 * passes) /
			(-4.0 * lower - 4.0));

		std::array<int, 3> result{};
		for (auto i = 0; i < 3; ++i) result[i] = i < narrow ? lower : upper;
		return result;
	}

	// One box blur along each row of a plane, nothing beyond its ends.
	void blur_rows(const std::vector<float>& in, std::vector<float>& out, const int width, const int height,
	               const int radius)
	{
		const auto scale = 1.0f / static_cast<float>(radius * 2 + 1);

		for (auto y = 0; y < height; ++y)
		{
			const auto* const row = in.data() + static_cast<size_t>(y) * width;
			auto* const dst = out.data() + static_cast<size_t>(y) * width;
			auto sum = 0.0f;

			for (auto x = 0; x < radius && x < width; ++x) sum += row[x];

			for (auto x = 0; x < width; ++x)
			{
				if (x + radius < width) sum += row[x + radius];
				dst[x] = sum * scale;
				if (x >= radius) sum -= row[x - radius];
			}
		}
	}

	// The same down each column, a row at a time so the plane is read in order.
	void blur_columns(const std::vector<float>& in, std::vector<float>& out, const int width, const int height,
	                  const int radius)
	{
		const auto scale = 1.0f / static_cast<float>(radius * 2 + 1);
		std::vector<float> sums(width, 0.0f);
		const auto row = [&in, width](const int y)
		{
			return in.data() + static_cast<size_t>(y) * width;
		};

		for (auto y = 0; y < radius && y < height; ++y)
		{
			const auto* const r = row(y);
			for (auto x = 0; x < width; ++x) sums[x] += r[x];
		}

		for (auto y = 0; y < height; ++y)
		{
			if (y + radius < height)
			{
				const auto* const r = row(y + radius);
				for (auto x = 0; x < width; ++x) sums[x] += r[x];
			}

			auto* const dst = out.data() + static_cast<size_t>(y) * width;
			for (auto x = 0; x < width; ++x) dst[x] = sums[x] * scale;

			if (y >= radius)
			{
				const auto* const r = row(y - radius);
				for (auto x = 0; x < width; ++x) sums[x] -= r[x];
			}
		}
	}

	// The letters laid over their shadow, in a surface large enough for the shadow round them but no further than
	// the frame they are placed in at `at`, since nothing beyond it is seen. Straight alpha, as the letters are.
	movie_text_layer shadow_text(const core::surface_ptr& letters, const pointi at, const sizei frame,
	                             const double font_px)
	{
		const auto sigma = std::max(1.0, font_px * movie_shadow_sigma);
		const auto spread = static_cast<int>(std::ceil(sigma * 3.0));
		const auto size = letters->dimensions();
		const auto left = std::clamp(at.x, 0, spread);
		const auto top = std::clamp(at.y, 0, spread);
		const auto right = std::clamp(frame.cx - (at.x + size.cx), 0, spread);
		const auto bottom = std::clamp(frame.cy - (at.y + size.cy), 0, spread);
		const auto width = size.cx + left + right;
		const auto height = size.cy + top + bottom;

		std::vector<float> plane(static_cast<size_t>(width) * height, 0.0f);

		for (auto y = 0; y < size.cy; ++y)
		{
			const auto* const src = letters->pixels_line(y);
			auto* const dst = plane.data() + static_cast<size_t>(y + top) * width + left;
			for (auto x = 0; x < size.cx; ++x) dst[x] = src[static_cast<size_t>(x) * 4 + 3] / 255.0f;
		}

		std::vector<float> across(plane.size());

		for (const auto box : shadow_box_widths(sigma))
		{
			const auto radius = box / 2;
			blur_rows(plane, across, width, height, radius);
			blur_columns(across, plane, width, height, radius);
		}

		auto surface = std::make_shared<core::surface>();
		if (!surface->alloc(width, height, core::pixel_format::bgra8, core::orientation::top_left))
		{
			// Too large for the shadow's memory: the letters alone still read on most pictures.
			return {letters, at, recti(size)};
		}

		for (auto y = 0; y < height; ++y)
		{
			auto* const dst = surface->pixels_line(y);
			const auto* const shadow = plane.data() + static_cast<size_t>(y) * width;
			const auto letter_y = y - top;
			const auto* const src = letter_y >= 0 && letter_y < size.cy ? letters->pixels_line(letter_y) : nullptr;

			for (auto x = 0; x < width; ++x)
			{
				const auto s = std::min(1.0f, shadow[x] * movie_shadow_gain) * movie_shadow_opacity;
				const auto letter_x = x - left;
				const auto* const letter = src && letter_x >= 0 && letter_x < size.cx
				                               ? src + static_cast<size_t>(letter_x) * 4
				                               : nullptr;
				const auto t = letter ? letter[3] / 255.0f : 0.0f;

				// Straight alpha, the letters over a black shadow: a = t + s(1 - t), each colour the letters' share.
				const auto a = t + s * (1.0f - t);
				auto* const p = dst + static_cast<size_t>(x) * 4;

				if (a <= 0.0f)
				{
					p[0] = p[1] = p[2] = p[3] = 0;
					continue;
				}

				const auto share = t / a;
				for (auto c = 0; c < 3; ++c)
					p[c] = letter ? static_cast<uint8_t>(std::lround(letter[c] * share)) : uint8_t{0};
				p[3] = static_cast<uint8_t>(std::clamp(std::lround(a * 255.0f), 0L, 255L));
			}
		}

		return {std::move(surface), {at.x - left, at.y - top}, recti(pointi{left, top}, size)};
	}
}

movie_text_layer draw_movie_text(const std::string_view text, const movie_text_kind kind, const sizei frame,
                                 const movie_kind movie)
{
	movie_text_layer result;
	if (text.find_first_not_of(" \t\r\n") == std::string_view::npos || kind == movie_text_kind::none || frame.cx <= 0 ||
	    frame.cy <= 0)
	{
		return result;
	}

	// A Short's text keeps clear of what YouTube lays over it: within the width its buttons leave free, and above
	// the fifth along its foot - a caption just above it, and a screen's words in the middle of what is left.
	const auto is_short = movie == movie_kind::youtube_short;
	const auto width = is_short ? 1.0 - 2.0 * movie_short_side_reserve : movie_text_width;
	const auto usable_cy = is_short ? static_cast<int>(frame.cy * (1.0 - movie_short_bottom_reserve)) : frame.cy;
	const auto caption_margin = is_short ? movie_short_bottom_reserve + movie_short_caption_gap : movie_caption_margin;

	const auto is_caption = kind == movie_text_kind::caption;
	const auto side = std::min(frame.cx, frame.cy);
	const auto room_cx = std::max(1, static_cast<int>(frame.cx * width));
	const auto room_cy = std::max(1, static_cast<int>(usable_cy * movie_text_height));
	auto font_px = std::max(movie_min_text_px, side * (is_caption ? movie_caption_text_size : movie_screen_text_size));

	render::styled_text spec;
	spec.runs.push_back({std::string(text), !is_caption, false, 0xFFFFFFFFu});
	spec.font_family = "Segoe UI";
	// The shadow laid under the letters is what sets them off a picture, so the text engine draws them bare.
	spec.outline_px = 0.0f;
	spec.alignment = 1;
	spec.wrap_width = room_cx;

	core::surface_ptr letters;

	// A smaller size wraps into fewer lines, so each attempt is measured again rather than scaled once. Text
	// laid out larger than any surface may be comes back as nothing, and is set smaller and tried again.
	for (auto attempt = 0; attempt < 8; ++attempt)
	{
		spec.font_px = static_cast<float>(font_px);
		letters = render::render_styled_text(spec);

		if (!letters)
		{
			if (font_px <= movie_min_text_px) return result;
			font_px = std::max(movie_min_text_px, font_px / 2);
			continue;
		}

		// Wrapped lines reach the wrap width, so only a word too long to wrap makes text too wide.
		const auto size = letters->dimensions();
		if (size.cy <= room_cy && size.cx <= frame.cx) break;

		// A word the text engine does not break - Pango keeps whole words, where DirectWrite breaks one
		// wider than the line - is set as small as fitting across needs, below the usual floor: cut off
		// at the frame's edge it would not read at all.
		const auto floor = size.cx > frame.cx ? 1.0 : movie_min_text_px;
		if (font_px <= floor) break;

		const auto fit = std::min(static_cast<double>(room_cy) / size.cy, static_cast<double>(room_cx) / size.cx);
		font_px = std::max(floor, font_px * std::min(fit, 1.0) * 0.98);
	}

	if (!letters) return result;

	// Placed by the letters, so the shadow round them moves nothing.
	const auto size = letters->dimensions();
	const auto top = is_caption ? frame.cy - static_cast<int>(std::lround(frame.cy * caption_margin)) - size.cy
	                            : (usable_cy - size.cy) / 2;
	const pointi at{std::max(0, (frame.cx - size.cx) / 2), std::max(0, top)};
	return shadow_text(letters, at, frame, font_px);
}

core::surface_ptr draw_movie_screen(const std::string_view text, const sizei frame, const movie_kind movie)
{
	if (frame.cx <= 0 || frame.cy <= 0) return {};

	auto screen = std::make_shared<core::surface>();
	if (!screen->alloc(frame, core::pixel_format::bgrx8)) return {};

	// Opaque, so the screen covers what it crossfades with exactly as a photo would. Words stand on near black - a
	// tenth of the way to white - so the shadow under them shows, faintly; a screen with no words is black.
	const auto has_words = text.find_first_not_of(" \t\r\n") != std::string_view::npos;
	const auto background = has_words ? movie_screen_background : 0xff000000u;

	for (auto y = 0; y < frame.cy; ++y)
	{
		std::fill_n(std::bit_cast<uint32_t*>(screen->pixels_line(y)), frame.cx, background);
	}

	blend_text(*screen, draw_movie_text(text, movie_text_kind::screen, frame, movie), 1.0);
	return screen;
}

// A backdrop is a sixteenth of its frame's size: averaging the source down to it is most of the blur, a little more
// smooths what is left, and drawing it scaled up smooths it again. Dark, so the picture over it is what is seen.
static constexpr int movie_backdrop_scale = 16;
static constexpr int movie_backdrop_blur_radius = 2;
static constexpr float movie_backdrop_brightness = 0.45f;

bool movie_needs_backdrop(const sizei source, const sizei frame)
{
	if (source.cx <= 0 || source.cy <= 0 || frame.cx <= 0 || frame.cy <= 0) return false;

	const auto fitted = core::scale_dimensions(source, frame, false);
	return fitted.cx < frame.cx - 1 || fitted.cy < frame.cy - 1;
}

core::surface_ptr make_movie_backdrop(const core::const_surface_ptr& source, const sizei frame)
{
	if (!is_valid(source) || frame.cx <= 0 || frame.cy <= 0) return {};
	if (source->format() != core::pixel_format::bgrx8 && source->format() != core::pixel_format::bgra8) return {};

	const auto src = source->dimensions();
	const sizei small{std::max(4, frame.cx / movie_backdrop_scale), std::max(4, frame.cy / movie_backdrop_scale)};

	// The middle of the source in the frame's shape, so it covers the frame rather than sitting inside it.
	const auto cover = std::max(static_cast<double>(small.cx) / src.cx, static_cast<double>(small.cy) / src.cy);
	const auto crop_cx = small.cx / cover;
	const auto crop_cy = small.cy / cover;
	const auto left = (src.cx - crop_cx) / 2;
	const auto top = (src.cy - crop_cy) / 2;

	const auto plane_size = static_cast<size_t>(small.cx) * small.cy;
	std::array<std::vector<float>, 3> planes;
	for (auto& p : planes) p.assign(plane_size, 0.0f);

	for (auto y = 0; y < small.cy; ++y)
	{
		const auto y0 = std::clamp(static_cast<int>(top + y * crop_cy / small.cy), 0, src.cy - 1);
		const auto y1 = std::clamp(static_cast<int>(top + (y + 1) * crop_cy / small.cy), y0 + 1, src.cy);

		for (auto x = 0; x < small.cx; ++x)
		{
			const auto x0 = std::clamp(static_cast<int>(left + x * crop_cx / small.cx), 0, src.cx - 1);
			const auto x1 = std::clamp(static_cast<int>(left + (x + 1) * crop_cx / small.cx), x0 + 1, src.cx);
			std::array<uint64_t, 3> sum{};

			for (auto sy = y0; sy < y1; ++sy)
			{
				const auto* const row = source->pixels_line(sy) + static_cast<size_t>(x0) * 4;
				for (auto sx = 0; sx < x1 - x0; ++sx)
					for (auto c = 0; c < 3; ++c) sum[c] += row[static_cast<size_t>(sx) * 4 + c];
			}

			const auto count = static_cast<float>((y1 - y0) * (x1 - x0));
			const auto at = static_cast<size_t>(y) * small.cx + x;
			for (auto c = 0; c < 3; ++c) planes[c][at] = static_cast<float>(sum[c]) / count;
		}
	}

	std::vector<float> across(plane_size);

	for (auto& p : planes)
	{
		blur_rows(p, across, small.cx, small.cy, movie_backdrop_blur_radius);
		blur_columns(across, p, small.cx, small.cy, movie_backdrop_blur_radius);
	}

	auto result = std::make_shared<core::surface>();
	if (!result->alloc(small, core::pixel_format::bgrx8)) return {};

	for (auto y = 0; y < small.cy; ++y)
	{
		auto* const d = result->pixels_line(y);

		for (auto x = 0; x < small.cx; ++x)
		{
			const auto at = static_cast<size_t>(y) * small.cx + x;
			for (auto c = 0; c < 3; ++c)
			{
				d[static_cast<size_t>(x) * 4 + c] = static_cast<uint8_t>(
					std::clamp(planes[c][at] * movie_backdrop_brightness, 0.0f, 255.0f));
			}
			d[static_cast<size_t>(x) * 4 + 3] = 0xff;
		}
	}

	return result;
}

std::string movie_short_name(const movie_clip& clip)
{
	std::string title;
	std::string by;
	const auto* const type = files::file_type_from_name(clip.path);

	if (type && type->has_trait(file_traits::sid_tune))
	{
		const auto head = platform::blob_head_from_file(clip.path, 0x80);
		const auto texts = lib64::host::read_sid_header_texts({head.data(), head.size()});
		title = texts.title;
		by = texts.author;
		// Each of a SID file's tunes is a Short of its own.
		if (clip.songs > 1 && clip.song > 0 && !title.empty()) title += std::format(" #{}", clip.song);
	}
	else if (!clip.is_text)
	{
		files ff;
		const auto scanned = ff.scan_file(clip.path, false, type);

		if (scanned.success)
		{
			if (const auto md = scanned.to_props())
			{
				title = md->title.str();
				by = !md->artist.is_empty() ? std::string(md->artist.sv()) : std::string(md->album_artist.sv());
			}
		}
	}

	if (title.empty()) return std::string(clip.path.file_name_without_extension());

	auto name = by.empty() ? title : std::format("{} - {}", title, by);

	// Only what any file system takes: a character it refuses becomes a space, and a name ends on neither.
	for (auto& c : name)
	{
		if (std::string_view("\\/:*?\"<>|").contains(c) || static_cast<unsigned char>(c) < 0x20) c = ' ';
	}

	while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
	return name.empty() ? std::string(clip.path.file_name_without_extension()) : name;
}

movie_render_result render_movie_to_file(const movie_render_request& request, const std::function<void(double)>& report,
                                         const core::cancel_token& token,
                                         const std::shared_ptr<movie_render_control>& control)
{
	movie_render_result result;

	// The render's own copy, which learns as it goes whether each clip a crossfade brings in has any sound.
	// It hears each one itself rather than trusting what the preview stored, which may come from a read
	// that failed.
	auto clips = request.clips;
	for (auto& clip : clips) clip.sound_checked_at = -1;
	const auto timing = calc_movie_timing(clips, request.kind);
	const auto frame_rate = std::max(1, request.output.frame_rate);
	const auto sample_rate = std::max(8000, request.output.sample_rate);
	// A Short's audio clips are drawn upright in its frame, and a picture of another shape sits whole over a
	// backdrop of itself rather than between black bars.
	const auto is_short = request.kind == movie_kind::youtube_short;
	const auto audio_shape = is_short ? request.output.extent : movie_audio_extent;

	if (timing.duration <= 0 || request.output.extent.cx <= 0 || request.output.extent.cy <= 0)
	{
		result.reason = movie_render_error::no_length;
		return result;
	}

	// The output is replaced only after the last clip has been read, so an output that names a
	// clip would consume that source without the timeline ever showing it gone. Refused here,
	// where the replace is owned, rather than trusted to whichever caller chose the path.
	if (movie_output_names_a_clip(request.clips, request.path))
	{
		result.reason = movie_render_error::output_is_source;
		return result;
	}

	// Staged beside the destination and moved into place on success, the rule docs/file-io.md
	// already owns: a cancelled or failed render leaves no partial file behind.
	const auto staged = platform::temp_file(".mp4", request.path.folder());

	platform::movie_writer_request writer_request;
	writer_request.path = staged;
	writer_request.extent = request.output.extent;
	writer_request.frame_rate = frame_rate;
	writer_request.video_bitrate = request.output.video_bitrate;
	writer_request.sample_rate = sample_rate;
	writer_request.channels = request.output.channels;
	writer_request.audio_bitrate = request.output.audio_bitrate;
	writer_request.with_audio = std::any_of(clips.begin(), clips.end(), [](const movie_clip& c)
	{ return c.has_sound_file() || (!c.is_photo && !c.is_text && !c.is_missing); });

	const auto writer = df::create_movie_writer(writer_request);

	if (!writer)
	{
		result.reason = movie_render_error::no_encoder;
		return result;
	}

	movie_render_sources sources(frame_rate, token);

	av_scaler scaler;

	const auto canvas = std::make_shared<core::surface>();
	if (!canvas->alloc(request.output.extent, core::pixel_format::bgrx8))
	{
		result.reason = movie_render_error::no_memory;
		writer->abandon();
		return result;
	}

	core::surface_ptr fitted;
	std::vector<int16_t> chunk;
	render_text_cache caption_text;
	std::array<render_screen_cache, render_slot_count> screens;

	// A picture made whole over its backdrop, kept for as long as its source is the same one - a photo's for as
	// long as it shows - and made again for each new frame of a video.
	struct backdropped
	{
		core::const_surface_ptr source;
		core::surface_ptr picture;
	};

	std::array<backdropped, render_slot_count> backdropped_pictures;

	const auto frames = std::ceil(timing.duration * frame_rate);

	// The document bounds its own durations, but a frame count that does not fit the arithmetic
	// that walks it is not a movie to attempt: the conversion below would be undefined.
	if (!std::isfinite(frames) || frames > static_cast<double>(movie_max_frames))
	{
		result.reason = movie_render_error::no_length;
		return result;
	}

	const auto frame_count = std::max<int64_t>(1, static_cast<int64_t>(frames));
	int64_t samples_written = 0;

	for (int64_t i = 0; i < frame_count; ++i)
	{
		if (token.is_cancelled())
		{
			writer->abandon();
			result.cancelled = true;
			return result;
		}

		const auto time = static_cast<double>(i) / frame_rate;
		auto frame = calc_movie_frame(clips, timing, time);

		// Whether the clip a crossfade brings in has sound of its own is heard from that sound, the first
		// time a crossfade reaches it: the clip going out keeps its own up when there is none. The chunk
		// read to hear it is the one the crossfade then mixes.
		if (writer_request.with_audio && frame.b.index >= 0)
		{
			auto& incoming = clips[frame.b.index];

			if (!incoming.has_no_sound() && incoming.sound_checked_at != incoming.start)
			{
				const auto opening = movie_clip_sound(incoming).start;
				auto buffer_start = opening;
				const auto& pcm = sources.audio(1, incoming, sample_rate, opening, buffer_start);
				incoming.sound_checked_at = incoming.start;
				incoming.sound_is_quiet = movie_opening_is_quiet(pcm, sample_rate);
				frame = calc_movie_frame(clips, timing, time);
			}
		}

		canvas->make_blank();

		// A text screen is drawn once, whole, at the movie's size, and kept while it is on screen. Looked
		// up by item rather than by slot, so the screen a crossfade hands from b to a is not drawn again.
		const auto screen_for = [&](const int index, const int other) -> const core::surface_ptr&
		{
			for (const auto& cached : screens)
			{
				if (cached.index == index && cached.surface) return cached.surface;
			}

			auto& free = screens[0].index == other ? screens[1] : screens[0];
			free.index = index;
			free.surface = draw_movie_screen(clips[index].text, request.output.extent, request.kind);
			return free.surface;
		};

		const auto draw = [&](const movie_frame_source& source, const size_t slot, const int other)
		{
			if (source.index < 0 || source.weight <= 0.0) return true;

			const auto& clip = clips[source.index];

			if (clip.is_text)
			{
				const auto& screen = screen_for(source.index, other);
				if (!screen) return false;

				add_weighted(*canvas, *screen, {}, source.weight);
				return true;
			}

			if (clip.is_missing) return false;

			// Square, on the output's longer side: the limit applies to the stored frame, and a quarter-
			// turned source is stored the other way round, so an output-shaped limit would decode it at
			// a fraction of the size it is drawn and stretch it back up.
			const auto decode_side = std::max(request.output.extent.cx, request.output.extent.cy);
			const auto surface = sources.frame(slot, clip, source.source_time, {decode_side, decode_side}, audio_shape);
			if (!is_valid(surface)) return false;

			if (is_short && movie_needs_backdrop(surface->dimensions(), request.output.extent))
			{
				auto& made = backdropped_pictures[slot];

				if (made.source != surface)
				{
					made.source = surface;
					made.picture = compose_on_backdrop(surface, request.output.extent, scaler);
				}

				if (!made.picture) return false;
				add_weighted(*canvas, *made.picture, {}, source.weight);
				return true;
			}

			const auto target = fit_into(surface->dimensions(), request.output.extent);
			if (target.width() <= 0 || target.height() <= 0) return false;
			if (!scaler.scale_surface(surface, fitted, target.extent())) return false;

			add_weighted(*canvas, *fitted, target.top_left(), source.weight);
			return true;
		};

		const movie_frame_source* failed = nullptr;
		if (!draw(frame.a, 0, frame.b.index)) failed = &frame.a;
		else if (!draw(frame.b, 1, frame.a.index)) failed = &frame.b;

		if (failed)
		{
			writer->abandon();

			if (token.is_cancelled())
			{
				result.cancelled = true;
			}
			else
			{
				result.reason = movie_render_error::undecodable;
				result.source = clips[failed->index].path;
				result.source_time = failed->source_time;
				core::log(__FUNCTION__, std::format("no frame from {} at {:.3f}s", result.source, result.source_time));
			}

			return result;
		}

		// The caption goes over the pictures and under the fade, as the preview draws it.
		if (frame.caption.is_shown())
		{
			if (caption_text.index != frame.caption.index)
			{
				caption_text.index = frame.caption.index;
				caption_text.layer = draw_movie_text(clips[frame.caption.index].text, movie_text_kind::caption,
				                                     request.output.extent, request.kind);
			}

			blend_text(*canvas, caption_text.layer, frame.caption.opacity);
		}

		if (frame.fade_to_black > 0) darken(*canvas, frame.fade_to_black);

		if (!writer->write_frame(canvas, time))
		{
			core::log(__FUNCTION__, writer->last_error());
			result.reason = movie_render_error::encoder_failed;
			writer->abandon();
			return result;
		}

		if (writer_request.with_audio)
		{
			// Counted from the sample the last chunk ended on rather than from the frame index,
			// so a rate that does not divide the frame rate cannot drift the sound off the
			// picture over a long movie.
			const auto next = static_cast<int64_t>(std::llround(static_cast<double>(i + 1) / frame_rate * sample_rate));
			const auto chunk_frames = std::max<int64_t>(0, next - samples_written);

			chunk.assign(static_cast<size_t>(chunk_frames) * 2, 0);

			// Each clip's level ramps across the chunk to where the decision has it at the next frame, so
			// a crossfade, and a sound carried through one letting go, are smooth rather than stepped.
			const auto after = calc_movie_frame(clips, timing, static_cast<double>(i + 1) / frame_rate);

			const auto mix = [&](const movie_frame_source& source, const size_t slot)
			{
				// The fade at the movie's ends is a fade of the movie, not of its picture: an
				// image fading to black over a soundtrack still at full level is the thing
				// nobody means by "fade out".
				const auto from = source.sound * (1.0 - frame.fade_to_black);
				const auto to = movie_sound_level(after, source.index);
				if (source.index < 0 || (from <= 0.0 && to <= 0.0)) return;

				const auto& clip = clips[source.index];
				if (clip.is_missing || movie_clip_sound(clip).is_empty()) return;

				auto buffer_start = source.sound_time;
				const auto& pcm = sources.audio(slot, clip, sample_rate, source.sound_time, buffer_start);
				add_weighted_audio(chunk, pcm, source.sound_time - buffer_start, sample_rate, from, to);
			};

			mix(frame.a, 0);
			mix(frame.b, 1);

			if (!chunk.empty() &&
			    !writer->write_audio(chunk.data(), chunk.size(), static_cast<double>(samples_written) / sample_rate))
			{
				core::log(__FUNCTION__, writer->last_error());
				result.reason = movie_render_error::encoder_failed;
				writer->abandon();
				return result;
			}

			samples_written = next;
		}

		report(static_cast<double>(i + 1) / static_cast<double>(frame_count));
	}

	if (!writer->close())
	{
		core::log(__FUNCTION__, writer->last_error());
		result.reason = movie_render_error::encoder_failed;
		writer->abandon();
		return result;
	}

	// Cancel and this replace decide each other here: only one of them can claim the render, so a
	// cancel that lands while the encoder was closing discards the file, and one that lands after
	// this point leaves the movie the user already has.
	if (!control || !control->claim_publication())
	{
		platform::delete_file(staged);
		result.cancelled = true;
		return result;
	}

	const auto moved = request.fail_if_exists ? platform::move_file(staged, request.path, true)
	                                          : platform::replace_file(request.path, staged);

	if (moved.failed())
	{
		platform::delete_file(staged);
		// Already worded by the operating system in the user's own language.
		result.message = moved.format_error();
		return result;
	}

	result.ok = true;
	return result;
}

void movie_view::render_movie()
{
	if (!can_render()) return;

	const auto& project = _movie_state.project;

	auto path = project.path().is_empty()
	                ? core::folder_path(platform::known_path(platform::known_folder::video))
	                      .combine_file_ext(std::string(tt.movie_title.sv()), ".mp4")
	                : project.path().folder().combine_file_ext(std::string(
																   project.path().file_name_without_extension()),
	                                                           ".mp4");

	const std::vector<platform::file_dialog_filter> filters{{std::string(tt.movie_video_files.sv()), "*.mp4"}};

	if (!platform::prompt_for_save_path(path, filters)) return;

	// Playing and rendering are two readers of the same files at once, and the render is the one
	// that matters.
	stop_playback();

	movie_render_request request;
	request.clips = project.clips();
	request.output = project.output();
	request.kind = project.kind();
	request.path = path;

	++_render_generation;
	_render_control = std::make_shared<movie_render_control>();
	_progress = {true, 0, 100};
	_status = std::string(tt.movie_rendering.sv());

	const auto generation = _render_generation;
	const auto control = _render_control;
	const auto token = core::cancel_token(control->cancelled);
	auto progressed = _scope.guard([this, generation](const int percent) { render_progress(generation, percent); });
	auto finished = _scope.guard([this, generation, name = request.path.name()](const movie_render_result& result)
	{ render_finished(generation, result.ok, result.cancelled, result.reason, result.message, name); });

	_state.invalidate_view(view_invalid::status | view_invalid::command_state | view_invalid::app_layout);

	_state.queue_async(async_queue::work, [progressed = std::move(progressed), finished = std::move(finished), request,
	                                       token, control, &s = _state, function = __FUNCTION__]
	{
		// Coalesced to whole percent: a queued UI message per frame is tens a second of work the UI
		// thread has no use for.
		auto last_percent = -1;

		const auto report = [&](const double fraction)
		{
			const auto percent = std::clamp(static_cast<int>(fraction * 100), 0, 100);
			if (percent == last_percent) return;
			last_percent = percent;

			s.queue_ui([progressed, percent]() mutable { progressed(percent); });
		};

		movie_render_result result;

		try
		{
			result = render_movie_to_file(request, report, token, control);
		}
		catch (const std::exception& e)
		{
			// A codec that throws is a bad file, not a broken application: it stops this run and
			// reports why.
			core::log(function, core::utf8_cast(e.what()));
			result.reason = movie_render_error::undecodable;
		}

		s.queue_ui([&s, finished, result, path = request.path]() mutable
		{
			// The movie was made whatever became of the view that asked for it.
			if (result.ok) s.record_change(icon_index::video, tt.command_movie.sv(), {path});
			finished(result);
		});
	});
}

void movie_view::render_progress(const size_t generation, const int percent)
{
	if (generation != _render_generation || !_progress.active) return;

	_progress.position = percent;
	_state.invalidate_view(view_invalid::status);
}

// Why a render stopped, in the user's words.
static std::string_view movie_render_reason(const movie_render_error reason, const std::string& message)
{
	switch (reason)
	{
	case movie_render_error::no_length: return tt.movie_error_no_length.sv();
	case movie_render_error::no_encoder: return tt.movie_error_no_encoder.sv();
	case movie_render_error::no_memory: return tt.movie_error_no_memory.sv();
	case movie_render_error::undecodable: return tt.movie_error_undecodable.sv();
	case movie_render_error::encoder_failed: return tt.movie_error_encoder_failed.sv();
	case movie_render_error::output_is_source: return tt.movie_error_output_is_source.sv();
	case movie_render_error::none: break;
	}

	return message.empty() ? tt.platform_text.error_unknown.sv() : std::string_view(message);
}

void movie_view::render_finished(const size_t generation, const bool ok, const bool cancelled,
                                 const movie_render_error reason, const std::string& message, const core::cached name)
{
	if (generation != _render_generation) return;

	_progress = {};
	_render_control.reset();

	_status = cancelled ? std::string(tt.movie_render_cancelled.sv())
	          : ok      ? str_format(tt.movie_rendered_fmt.sv(), name.sv())
	                    : str_format(tt.movie_render_failed_fmt.sv(), movie_render_reason(reason, message));

	_state.invalidate_view(view_invalid::status | view_invalid::command_state | view_invalid::app_layout);
	if (_controls) _controls->update_for_document();
}

bool movie_view::can_render_shorts() const
{
	const auto& project = _movie_state.project;
	if (project.kind() != movie_kind::youtube_short || !can_render()) return false;
	return std::ranges::count_if(project.clips(), [](const movie_clip& c) { return !c.is_text; }) > 1;
}

void movie_view::render_shorts()
{
	if (!can_render_shorts()) return;

	const auto& project = _movie_state.project;
	auto folder = project.path().is_empty() ? core::folder_path(platform::known_path(platform::known_folder::video))
	                                        : project.path().folder();
	if (!platform::browse_for_folder(folder) || folder.is_empty()) return;

	stop_playback();

	// Each clip a Short of its own, its caption with it. A text screen is a page between clips, not a Short.
	std::vector<movie_clip> items;
	for (const auto& clip : project.clips())
		if (!clip.is_text) items.emplace_back(clip);

	++_render_generation;
	_render_control = std::make_shared<movie_render_control>();
	_progress = {true, 0, 100};
	_status = str_format(tt.movie_rendering_shorts_fmt.sv(), 1, items.size());
	if (_controls) _controls->update_for_document();

	const auto generation = _render_generation;
	const auto control = _render_control;
	const auto token = core::cancel_token(control->cancelled);
	auto progressed = _scope.guard([this, generation](const size_t index, const size_t count, const int percent)
	{ render_shorts_progress(generation, index, count, percent); });
	auto finished = _scope.guard([this, generation](const movie_shorts_result& result)
	{
		render_shorts_finished(generation, result.made.size(), result.last.cancelled, result.last.reason,
		                       result.last.message, result.failed_name);
	});

	_state.invalidate_view(view_invalid::status | view_invalid::command_state | view_invalid::app_layout);

	_state.queue_async(async_queue::work, [progressed = std::move(progressed), finished = std::move(finished), items,
	                                       folder, token, control, &s = _state, function = __FUNCTION__]
	{
		auto last_percent = -1;

		const auto report = [&](const size_t index, const size_t count, const double fraction)
		{
			const auto percent = std::clamp(static_cast<int>((static_cast<double>(index) + fraction) * 100.0 /
			                                                 static_cast<double>(count)),
			                                0, 100);
			if (percent == last_percent) return;
			last_percent = percent;

			s.queue_ui([progressed, percent, index, count]() mutable { progressed(index, count, percent); });
		};

		movie_shorts_result result;

		try
		{
			result = render_movie_shorts(items, folder, report, token);
		}
		catch (const std::exception& e)
		{
			core::log(function, core::utf8_cast(e.what()));
			result.last = {};
			result.last.reason = movie_render_error::undecodable;
		}

		s.queue_ui([&s, finished, result]() mutable
		{
			if (!result.made.empty()) s.record_change(icon_index::video, tt.command_movie.sv(), result.made);
			finished(result);
		});
	});
}

movie_shorts_result render_movie_shorts(const std::vector<movie_clip>& clips, const core::folder_path folder,
                                        const std::function<void(size_t, size_t, double)>& report,
                                        const core::cancel_token& token)
{
	movie_shorts_result result;
	result.last.ok = true;

	std::vector<movie_clip> items;
	for (const auto& clip : clips)
		if (!clip.is_text) items.emplace_back(clip);

	for (size_t i = 0; i < items.size(); ++i)
	{
		if (token.is_cancelled())
		{
			result.last = {};
			result.last.cancelled = true;
			break;
		}

		const std::vector<movie_clip> one{items[i]};
		movie_render_request request;
		request.clips = one;
		request.kind = movie_kind::youtube_short;
		request.output = derive_movie_output(one, request.kind);
		request.fail_if_exists = true;

		// Named for what it plays, and never over a file already there or one this run has made.
		const auto name = movie_short_name(items[i]);
		request.path = folder.combine_file_ext(name, ".mp4");

		for (auto n = 2;
		     platform::exists(request.path) || std::ranges::find(result.made, request.path) != result.made.end(); ++n)
		{
			request.path = folder.combine_file_ext(std::format("{} ({})", name, n), ".mp4");
		}

		// A publication claim of its own, as each Short is published apart; the cancel is the run's.
		result.last = render_movie_to_file(request, [&](const double fraction) { report(i, items.size(), fraction); },
		                                   token, std::make_shared<movie_render_control>());

		if (!result.last.ok)
		{
			if (!result.last.cancelled) result.failed_name = std::string(request.path.name());
			break;
		}

		result.made.emplace_back(request.path);
	}

	return result;
}

void movie_view::render_shorts_progress(const size_t generation, const size_t index, const size_t count,
                                        const int percent)
{
	if (generation != _render_generation || !_progress.active) return;

	_progress.position = percent;
	_status = str_format(tt.movie_rendering_shorts_fmt.sv(), index + 1, count);
	_state.invalidate_view(view_invalid::status);
}

void movie_view::render_shorts_finished(const size_t generation, const size_t made, const bool cancelled,
                                        const movie_render_error reason, const std::string& message,
                                        const std::string& failed_name)
{
	if (generation != _render_generation) return;

	if (!cancelled && failed_name.empty())
	{
		_progress = {};
		_render_control.reset();
		_status = format_plural_text(tt.movie_rendered_shorts_fmt, made);
		_state.invalidate_view(view_invalid::status | view_invalid::command_state | view_invalid::app_layout);
		if (_controls) _controls->update_for_document();
		return;
	}

	// A run stopped part way keeps the Shorts it made, and says so; the one it stopped on is named.
	_progress = {};
	_render_control.reset();

	if (cancelled)
	{
		_status = made > 0 ? format_plural_text(tt.movie_shorts_cancelled_fmt, made)
		                   : std::string(tt.movie_render_cancelled.sv());
	}
	else
	{
		_status = str_format(tt.movie_short_failed_fmt.sv(), failed_name, movie_render_reason(reason, message));
	}

	_state.invalidate_view(view_invalid::status | view_invalid::command_state | view_invalid::app_layout);
	if (_controls) _controls->update_for_document();
}

void movie_view::cancel_operation()
{
	if (_render_control)
	{
		_render_control->cancel();
	}
}

std::string_view movie_view::operation_name() const
{
	return tt.command_movie_render.sv();
}

std::string_view movie_view::status()
{
	return _status;
}

view_base::progress_state movie_view::progress() const
{
	return _progress;
}

// Quitting while Movie is open asks what leaving it asks. Quitting from another view finds nothing
// to ask about, because leaving Movie already settled the timeline.
bool movie_view::confirm_exit()
{
	if (!confirm_render_cancel()) return false;

	return confirm_save_or_discard([this]
	{
		// The view's owner is the application's window, which closing goes on to quit.
		if (auto* const window = _host.owner().as_window_frame()) window->close();
	});
}

// A render is asked about before the timeline: it is running work, and the save question is about
// work that is only sitting there. Answers whether the caller may go on.
bool movie_view::confirm_render_cancel()
{
	if (!_progress.active) return true;

	const auto busy = make_dlg(_host.owner());

	if (busy->show_modal(
			{
				set_margin(
					std::make_unique<ui::title_control2>(busy->frame(), icon_index::question, tt.cancel_operation_title,
	                                                     str_format(tt.cancel_operation_fmt.sv(), operation_name()))),
				std::make_unique<divider_element>(),
				std::make_unique<ui::ok_cancel_control>(busy->frame(), tt.button_cancel_operation,
	                                                    tt.button_keep_running),
			},
			{44}, {33}) != ui::close_result::ok)
		return false;

	cancel_operation();
	return true;
}

bool movie_view::has_unsaved_changes() const
{
	return _movie_state.project.is_modified();
}

bool movie_view::can_save_project() const
{
	return has_clips() || has_unsaved_changes();
}

bool movie_view::confirm_save_or_discard(std::function<void()> after_save)
{
	if (!has_unsaved_changes()) return true;

	enum class exit_choice
	{
		cancel,
		save,
		discard,
	};

	auto answer = exit_choice::cancel;
	const auto dlg = make_dlg(_host.owner());
	auto& frame = dlg->frame();

	if (dlg->show_modal(
			{
				set_margin(std::make_unique<ui::title_control2>(frame, icon_index::video, tt.movie_title,
	                                                            tt.movie_unsaved_prompt)),
				std::make_unique<divider_element>(),
				ui::save_discard_cancel(
					[&answer, &frame]
	{
		answer = exit_choice::save;
		frame.close(false);
	},
					[&answer, &frame]
	{
		answer = exit_choice::discard;
		frame.close(false);
	}, [&frame] { frame.close(true); }),
			},
			{44}, {44}) != ui::close_result::ok)
		return false;
	if (answer == exit_choice::save)
	{
		save_project([after_save = std::move(after_save)](const bool saved)
		{
			if (saved && after_save) after_save();
		});
		return false;
	}

	return answer == exit_choice::discard;
}
