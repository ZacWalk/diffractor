// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What every screen recorder shares. The pointer a script shows, gliding and clicking, and the ring a click
// spreads, drawn into a frame; the moments a script names and the markers file they are written to; and the recorder
// of a platform that can only read a window's own pixels, which asks the UI thread for each frame at a steady rate
// and encodes on a worker of its own, writing every frame the wall clock has reached so a script's timings stay true
// in the movie.

#include "pch.h"
#include "app_record.h"
#include "av_movie_writer.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <thread>

pointi scripted_pointer::at(const double t) const
{
	if (move_seconds <= 0.0 || t >= move_start + move_seconds) return to;
	if (t <= move_start) return from;

	// Eased in and out, as a hand moves a mouse.
	const auto u = (t - move_start) / move_seconds;
	const auto eased = u * u * (3.0 - 2.0 * u);
	return {from.x + static_cast<int>(std::lround((to.x - from.x) * eased)),
	        from.y + static_cast<int>(std::lround((to.y - from.y) * eased))};
}

recti click_ring::bounds() const
{
	const auto reach = static_cast<int>(std::ceil(radius + thickness)) + 1;
	return {center.x - reach, center.y - reach, center.x + reach + 1, center.y + reach + 1};
}

void recording_script::pointer(const std::optional<pointi> screen, const double glide_seconds, const double now)
{
	const std::lock_guard lock(_mutex);

	if (!screen)
	{
		_pointer.shown = false;
		return;
	}

	_pointer.from = _pointer.shown ? _pointer.at(now) : *screen;
	_pointer.to = *screen;
	_pointer.move_start = now;
	_pointer.move_seconds = _pointer.shown ? std::max(0.0, glide_seconds) : 0.0;
	_pointer.shown = true;
}

void recording_script::click(const double now)
{
	const std::lock_guard lock(_mutex);
	_pointer.click_at = now;
	_click_point = _pointer.at(now);
}

void recording_script::mark(const std::string_view name, const double now)
{
	const std::lock_guard lock(_mutex);
	_markers.emplace_back(now, std::string(name));
}

recording_script::view recording_script::current() const
{
	const std::lock_guard lock(_mutex);
	return {_pointer, _click_point};
}

// The ring grows from the pointer's tip, eased out, and fades as it does.
std::optional<click_ring> recording_script::view::ring(const double t, const int cell) const
{
	const auto age = t - pointer.click_at;
	if (!pointer.shown || pointer.click_at < 0.0 || age < 0.0 || age >= click_ring_seconds) return {};

	const auto progress = age / click_ring_seconds;
	const auto spread = 1.0 - (1.0 - progress) * (1.0 - progress);

	click_ring result;
	result.center = click_point;
	result.radius = cell * (0.12 + 0.5 * spread);
	result.thickness = std::max(2.0, cell * 0.07);
	result.opacity = 0.9 * (1.0 - progress);
	return result;
}

bool recording_script::write_markers(const core::file_path movie, const double length) const
{
	std::string text;

	{
		const std::lock_guard lock(_mutex);
		for (const auto& [seconds, name] : _markers) text += std::format("{:.3f}\t{}\n", seconds, name);
	}

	text += std::format("{:.3f}\tend\n", length);

	const auto path = screen_recording_markers_path(movie);

	if (!platform::blob_save_to_file({std::bit_cast<const uint8_t*>(text.data()), text.size()}, path))
	{
		core::log(__FUNCTION__, std::format("Recording's markers could not be written to {}", path));
		return false;
	}

	return true;
}

namespace
{
	// Diffractor's accent, in the order a surface stores it.
	constexpr uint8_t ring_blue = 0xff;
	constexpr uint8_t ring_green = 0x9e;
	constexpr uint8_t ring_red = 0x4a;

	// The arrow's outline on a 12 x 19 grid, as the system's own arrow is drawn: tip first, down the left edge to the
	// notch, round the tail and back to the right wing.
	constexpr std::array<std::pair<double, double>, 7> arrow_outline = {
		{{0.0, 0.0}, {0.0, 16.0}, {4.0, 12.0}, {7.0, 19.0}, {9.0, 18.0}, {6.0, 11.0}, {11.0, 11.0}}};
	constexpr double arrow_grid_height = 19.0;

	// How far a point is from a segment.
	double distance_to_segment(const double px, const double py, const std::pair<double, double> a,
	                           const std::pair<double, double> b)
	{
		const auto dx = b.first - a.first;
		const auto dy = b.second - a.second;
		const auto length_squared = dx * dx + dy * dy;
		const auto along = length_squared > 0.0
		                       ? std::clamp(((px - a.first) * dx + (py - a.second) * dy) / length_squared, 0.0, 1.0)
		                       : 0.0;
		return std::hypot(px - (a.first + along * dx), py - (a.second + along * dy));
	}

	using seconds_t = std::chrono::duration<double>;
	using clock = std::chrono::steady_clock;

	// What only the UI thread can read for one frame: the window's pixels, where its client area is on the screen, and
	// where the system's pointer is in it.
	struct window_frame
	{
		core::surface_ptr pixels;
		pointi origin;
		std::optional<pointi> pointer;
	};

	// A request for a frame, made to the UI thread, which the recorder waits on and gives up on once it is stopped or
	// the thread has not answered for too long: a UI thread that has gone is not one to wait for.
	class frame_request
	{
	public:
		void complete(window_frame frame)
		{
			const std::lock_guard lock(_mutex);
			_frame = std::move(frame);
			_done = true;
			_signal.notify_all();
		}

		bool wait(const std::atomic_bool& stopping, const double timeout_seconds, window_frame& frame)
		{
			const auto give_up = clock::now() + std::chrono::duration_cast<clock::duration>(seconds_t(timeout_seconds));
			std::unique_lock lock(_mutex);

			while (!_done)
			{
				if (stopping.load() || clock::now() >= give_up) return false;
				_signal.wait_for(lock, std::chrono::milliseconds(10));
			}

			frame = std::move(_frame);
			return true;
		}

	private:
		std::mutex _mutex;
		std::condition_variable _signal;
		window_frame _frame;
		bool _done = false;
	};

	class window_recording final : public screen_recording
	{
	public:
		window_recording(screen_recording_request request, std::function<core::surface_ptr()> capture) :
			_request(std::move(request)), _capture(std::move(capture)), _alive(std::make_shared<std::atomic_bool>(true))
		{
			_worker = platform::create_serial_executor("recording");

			if (!_worker || !_worker->post([this] { run(); }))
			{
				finish("Recording failed: no thread to record on");
			}
		}

		~window_recording() override { stop(); }

		window_recording(const window_recording&) = delete;
		window_recording& operator=(const window_recording&) = delete;

		bool is_finished() const override { return _finished.load(); }

		void stop() override
		{
			_stopping.store(true);
			if (_worker) _worker->stop();
			// A frame still asked of the UI thread is answered with nothing, so the window is not read after this.
			_alive->store(false);
		}

		std::string summary() const override
		{
			const std::lock_guard lock(_summary_mutex);
			return _summary;
		}

		double elapsed() const override
		{
			const auto started = _started.load();
			if (started == not_started) return -1.0;
			return seconds_t(clock::now().time_since_epoch() - clock::duration(started)).count();
		}

		void pointer(const std::optional<pointi> screen, const double glide_seconds) override
		{
			_script.pointer(screen, glide_seconds, std::max(0.0, elapsed()));
		}

		void click() override { _script.click(std::max(0.0, elapsed())); }

		void mark(const std::string_view name) override { _script.mark(name, std::max(0.0, elapsed())); }

	private:
		static constexpr clock::rep not_started = std::numeric_limits<clock::rep>::min();

		// Longer than this, the UI thread has not answered and the frame is taken for lost.
		static constexpr double frame_timeout_seconds = 3.0;
		// A window nothing can be read from for this long is gone, and the movie ends where it did.
		static constexpr double give_up_seconds = 2.0;

		void run() { finish(record()); }

		void finish(std::string summary)
		{
			core::log(__FUNCTION__, summary);

			{
				const std::lock_guard lock(_summary_mutex);
				_summary = std::move(summary);
			}

			_finished.store(true);
		}

		// One frame, from the UI thread.
		window_frame capture_frame()
		{
			const auto request = std::make_shared<frame_request>();

			platform::run_ui([request, alive = _alive, capture = _capture, origin = _request.client_origin,
			                  pointer = _request.window_pointer]
			{
				window_frame frame;

				if (alive->load())
				{
					frame.pixels = capture();
					if (origin) frame.origin = origin();
					if (pointer) frame.pointer = pointer();
				}

				request->complete(std::move(frame));
			});

			window_frame frame;
			request->wait(_stopping, frame_timeout_seconds, frame);
			return frame;
		}

		// Waits until `at`, in short steps so that a stop is not waited out.
		void pause_until(const clock::time_point at) const
		{
			using namespace std::chrono_literals;

			while (!_stopping.load())
			{
				const auto now = clock::now();
				if (now >= at) return;
				std::this_thread::sleep_for(std::min<clock::duration>(at - now, 10ms));
			}
		}

		// The window as the movie shows it: its pixels at the movie's size, from its top left and black where it has
		// none, with the pointers over them where each was when the frame was captured, `t` seconds in.
		void compose(const window_frame& frame, const sizei extent, const double t, core::surface& picture) const
		{
			picture.alloc(extent, core::pixel_format::bgrx8);
			picture.make_blank();

			const auto size = frame.pixels->dimensions();
			const auto rows = std::min(size.cy, extent.cy);
			const auto row_bytes = static_cast<size_t>(std::min(size.cx, extent.cx)) * 4;

			for (auto y = 0; y < rows; ++y) memcpy(picture.pixels_line(y), frame.pixels->pixels_line(y), row_bytes);

			// A pointer's image is 32 pixels at 96 DPI, which a window of 1080 rows is taken to be at. A script's is
			// half as large again, as a viewer watches it on a smaller screen than it was made on.
			const auto cell = std::max(24, static_cast<int>(std::lround(48.0 * extent.cy / 1080.0)));
			const auto in_picture = [extent](const pointi p)
			{
				return p.x >= 0 && p.y >= 0 && p.x < extent.cx && p.y < extent.cy;
			};

			if (_request.draw_pointer && frame.pointer && in_picture(*frame.pointer))
			{
				draw_pointer_arrow(picture, *frame.pointer, cell * 2 / 3);
			}

			const auto script = _script.current();
			const auto to_picture = [&frame](const pointi screen)
			{
				return pointi{screen.x - frame.origin.x, screen.y - frame.origin.y};
			};

			if (auto ring = script.ring(t, cell))
			{
				ring->center = to_picture(ring->center);
				draw_click_ring(picture, *ring);
			}

			if (script.pointer.shown) draw_pointer_arrow(picture, to_picture(script.pointer.at(t)), cell);
		}

		std::string record()
		{
			const auto fps = std::max(1, _request.frame_rate);
			_started.store(clock::now().time_since_epoch().count());

			// The first frame gives the movie its size, which a window resized meanwhile does not change: it is
			// recorded at the size it started at, from its top left. Not every window has been drawn yet.
			window_frame current;

			for (auto tries = 0; tries < 10 && !current.pixels && !_stopping.load(); ++tries)
			{
				current = capture_frame();
				if (!current.pixels) pause_until(clock::now() + std::chrono::milliseconds(100));
			}

			if (!current.pixels)
			{
				return _stopping.load() ? "Recording failed: it was stopped before the window gave a frame"
				                        : "Recording failed: there is no window to record";
			}

			const auto size = current.pixels->dimensions();
			// Even, as every encoder here wants.
			const sizei extent{size.cx & ~1, size.cy & ~1};
			if (extent.cx < 16 || extent.cy < 16) return "Recording failed: the window has no client area to record";

			platform::movie_writer_request request;
			request.path = _request.path;
			request.extent = extent;
			request.frame_rate = fps;
			request.video_bitrate = screen_recording_bitrate(extent, fps);
			const auto writer = df::create_movie_writer(request);
			if (!writer) return std::format("Recording failed: no movie can be written to {}", _request.path);

			const auto picture = std::make_shared<core::surface>();

			const auto max_frames = _request.seconds > 0 ? std::max<int64_t>(1, std::llround(_request.seconds * fps))
			                                             : std::numeric_limits<int64_t>::max();
			int64_t written = 0;
			int64_t captures = 0;
			int64_t late = 0;
			int64_t lost = 0;
			auto capture_seconds = 0.0;
			std::string failure;

			while (!_stopping.load() && written < max_frames)
			{
				const auto capture_started = elapsed();

				if (captures > 0)
				{
					auto next = capture_frame();

					if (next.pixels)
					{
						current = std::move(next);
						lost = 0;
					}
					else if (++lost > give_up_seconds * fps)
					{
						break;
					}
				}

				capture_seconds += elapsed() - capture_started;
				++captures;
				compose(current, extent, capture_started, *picture);

				// Every frame up to now is written, so the movie keeps the wall clock's time: a frame the loop was late
				// for repeats the picture rather than shortening the movie, and a script's timings stay true in it.
				const auto due = std::min(max_frames - 1, static_cast<int64_t>(elapsed() * fps));
				late += std::max<int64_t>(0, due - written);

				for (; written <= due; ++written)
				{
					if (!writer->write_frame(picture, static_cast<double>(written) / fps))
					{
						failure = writer->last_error();
						break;
					}
				}

				if (!failure.empty()) break;

				pause_until(clock::time_point(clock::duration(_started.load())) +
				            std::chrono::duration_cast<clock::duration>(seconds_t(static_cast<double>(written) / fps)));
			}

			if (!failure.empty())
			{
				writer->abandon();
				return std::format("Recording failed: {}", failure);
			}

			if (written == 0)
			{
				writer->abandon();
				return "Recording failed: no frame was written";
			}

			if (!writer->close())
				return std::format("Recording failed to finish {}: {}", _request.path, writer->last_error());

			const auto length = static_cast<double>(written) / fps;
			_script.write_markers(_request.path, length);

			return std::format("Recorded {}: {}x{} at {} fps, {:.2f} s in {} frames ({} late) from the window's own "
			                   "pixels, {:.1f} ms a capture",
			                   _request.path, extent.cx, extent.cy, fps, length, written, late,
			                   captures > 0 ? capture_seconds * 1000.0 / static_cast<double>(captures) : 0.0);
		}

		screen_recording_request _request;
		std::function<core::surface_ptr()> _capture;
		std::shared_ptr<std::atomic_bool> _alive;
		std::atomic_bool _stopping = false;
		std::atomic_bool _finished = false;
		std::atomic<clock::rep> _started = not_started;
		mutable std::mutex _summary_mutex;
		std::string _summary;
		recording_script _script;
		// Last, so everything the worker reads exists before it starts.
		platform::serial_executor_ptr _worker;
	};
}

void draw_click_ring(core::surface& frame, const click_ring& ring)
{
	const auto size = frame.dimensions();
	const auto bounds = ring.bounds();
	const auto blend = [](const uint8_t under, const uint8_t over, const double amount)
	{
		return static_cast<uint8_t>(std::lround(under + (over - under) * amount));
	};

	for (auto y = std::max(0, bounds.top); y < std::min(size.cy, bounds.bottom); ++y)
	{
		auto* const line = frame.pixels_line(y);

		for (auto x = std::max(0, bounds.left); x < std::min(size.cx, bounds.right); ++x)
		{
			const auto distance = std::hypot(x - ring.center.x, y - ring.center.y);
			const auto coverage = std::clamp(ring.thickness / 2.0 + 0.5 - std::abs(distance - ring.radius), 0.0, 1.0) *
			                      ring.opacity;
			if (coverage <= 0.0) continue;

			auto* const pixel = line + static_cast<size_t>(x) * 4;
			pixel[0] = blend(pixel[0], ring_blue, coverage);
			pixel[1] = blend(pixel[1], ring_green, coverage);
			pixel[2] = blend(pixel[2], ring_red, coverage);
		}
	}
}

void draw_pointer_arrow(core::surface& frame, const pointi tip, const int cell)
{
	const auto size = frame.dimensions();
	const auto scale = 0.6 * cell / arrow_grid_height;
	// The dark edge lies outside the white, as the system's arrow has it.
	const auto edge = std::max(1.25, scale * 1.1);

	std::array<std::pair<double, double>, arrow_outline.size()> points{};
	auto left = std::numeric_limits<double>::max();
	auto top = left;
	auto right = std::numeric_limits<double>::lowest();
	auto bottom = right;

	for (size_t i = 0; i < points.size(); ++i)
	{
		points[i] = {tip.x + arrow_outline[i].first * scale, tip.y + arrow_outline[i].second * scale};
		left = std::min(left, points[i].first);
		right = std::max(right, points[i].first);
		top = std::min(top, points[i].second);
		bottom = std::max(bottom, points[i].second);
	}

	const auto reach = edge + 1.0;
	const auto blend = [](const uint8_t under, const uint8_t over, const double amount)
	{
		return static_cast<uint8_t>(std::lround(under + (over - under) * amount));
	};

	for (auto y = std::max(0, static_cast<int>(std::floor(top - reach)));
	     y < std::min(size.cy, static_cast<int>(std::ceil(bottom + reach))); ++y)
	{
		auto* const line = frame.pixels_line(y);

		for (auto x = std::max(0, static_cast<int>(std::floor(left - reach)));
		     x < std::min(size.cx, static_cast<int>(std::ceil(right + reach))); ++x)
		{
			// The pixel's centre, and how far it is from the arrow: negative inside it.
			const auto px = x + 0.5;
			const auto py = y + 0.5;
			auto nearest = std::numeric_limits<double>::max();
			auto inside = false;

			for (size_t i = 0; i < points.size(); ++i)
			{
				const auto a = points[i];
				const auto b = points[(i + 1) % points.size()];
				nearest = std::min(nearest, distance_to_segment(px, py, a, b));

				if ((a.second > py) != (b.second > py) &&
				    px < (b.first - a.first) * (py - a.second) / (b.second - a.second) + a.first)
				{
					inside = !inside;
				}
			}

			const auto distance = inside ? -nearest : nearest;
			const auto dark = std::clamp(edge + 0.5 - distance, 0.0, 1.0);
			const auto light = std::clamp(0.5 - distance, 0.0, 1.0);
			if (dark <= 0.0) continue;

			auto* const pixel = line + static_cast<size_t>(x) * 4;

			for (auto c = 0; c < 3; ++c)
			{
				pixel[c] = blend(pixel[c], 0x18, dark);
				pixel[c] = blend(pixel[c], 0xff, light);
			}
		}
	}
}

std::unique_ptr<screen_recording> start_window_recording(const screen_recording_request& request,
                                                         std::function<core::surface_ptr()> capture)
{
	return std::make_unique<window_recording>(request, std::move(capture));
}
