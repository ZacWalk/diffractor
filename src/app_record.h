// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The screen recorder, for tutorial videos made from the running application: its window's client area -
// menus, bubbles and the pointer included where the platform can ask the desktop for them, as Windows can
// (platform_win_record.cpp), and as the window itself draws it where it cannot, as on Linux
// (platform_linux_app.cpp) - written to an MP4 at a steady rate until it is stopped, with the pointer and clicks a
// script shows drawn in, and the moments it names written beside the movie. What the application asks of it; the
// capture is the platform's and the encoder the movie writer's (av_movie_writer.h). What both platforms share is
// app_record.cpp's: the script's pointer, the ring a click spreads, the markers file, and the recorder that polls a
// window's own pixels.

#pragma once

// The rate a recording is made at: one Movie mixer makes movies at, so a recording joins a movie with no frame
// repeated or dropped unevenly.
inline constexpr int screen_recording_frame_rate = 30;

struct screen_recording_request
{
	// The window whose client area is recorded, as its frame's handle() gives it.
	platform::native_window_handle window;
	core::file_path path;
	int frame_rate = screen_recording_frame_rate;
	// Stops by itself once this long has been written; zero records until stop().
	double seconds = 0;
	// Draws the system pointer into the frames, where it is over the window.
	bool draw_pointer = true;
	// Holds the window still for an audience while it records: above every other window, so nothing that pops up
	// covers it, and with square corners and no border, so its edges are its own. Where a platform cannot hold a
	// window so, it records the window as it is.
	bool present_window = false;
	// What a platform that records the window's own pixels cannot ask the desktop, asked on the UI thread: where
	// the window's client area starts on the screen, which a script's screen points are measured from, and where
	// the system's pointer is, in the window's client pixels. A platform that records the desktop does not ask
	// them, and a request without them has the client area at the screen's origin and no pointer to draw.
	std::function<pointi()> client_origin;
	std::function<std::optional<pointi>()> window_pointer;
};

class screen_recording
{
public:
	virtual ~screen_recording() = default;

	// True once the recording has ended by itself: its length written, or a failure.
	virtual bool is_finished() const = 0;
	// Ends the recording and finishes its file, waiting for both. Safe to call more than once.
	virtual void stop() = 0;
	// What was written, or why nothing was, in one line for the log and the console. Final once stopped.
	virtual std::string summary() const = 0;

	// Seconds into the movie now: where a frame captured now lands. Negative until the first frame is captured.
	virtual double elapsed() const = 0;
	// A pointer drawn at this point on the screen, gliding there from where it was over glide_seconds, so a
	// script can show where it acts without moving the user's own; none hides it. It is drawn whatever
	// draw_pointer says, which is about the system's.
	virtual void pointer(std::optional<pointi> screen, double glide_seconds) = 0;
	// A ring spreads from the drawn pointer, as a click shows.
	virtual void click() = 0;
	// Names this moment of the movie. The names are written beside it, one "<seconds><TAB><name>" a line, in
	// <movie>.markers.txt, once it is finished.
	virtual void mark(std::string_view name) = 0;
};

// Starts recording on a thread of its own. Null where the platform cannot record.
std::unique_ptr<screen_recording> start_screen_recording(const screen_recording_request& request);

// Where a recording's markers are written.
inline core::file_path screen_recording_markers_path(const core::file_path movie)
{
	return movie.folder().combine_file(std::format("{}.markers.txt", movie.file_name_without_extension()));
}

// The bitrate a recording is written at. A recording is a first generation that Movie mixer encodes again at 0.10
// bits a pixel a frame, so it is kept well above that - 0.25 - since interface text and thumbnail edges are what a
// second generation softens first.
inline int screen_recording_bitrate(const sizei extent, const int frame_rate)
{
	constexpr auto bits_per_pixel = 0.25;
	constexpr auto most = 60000000.0;
	return static_cast<int>(std::min(most, static_cast<double>(extent.cx) * extent.cy * frame_rate * bits_per_pixel));
}

// The pointer a script shows: where it glides from and to, and when, and when it last clicked - all in seconds
// into the movie, so each frame draws it where it was when the frame was captured.
struct scripted_pointer
{
	bool shown = false;
	pointi from;
	pointi to;
	double move_start = 0.0;
	double move_seconds = 0.0;
	double click_at = -1.0;

	pointi at(double t) const;
};

// The ring a click spreads from its pointer: Diffractor's accent, smoothed at its edges, `opacity` of it over what
// is under. It takes this long to spread and fade.
inline constexpr double click_ring_seconds = 0.45;

struct click_ring
{
	pointi center;
	double radius = 0.0;
	double thickness = 0.0;
	double opacity = 0.0;

	recti bounds() const;
};

// What a script shows - the pointer, and the ring a click spreads from it - and the moments it names, the same on
// every platform. Its times are seconds into the movie, given by the recorder that holds it, and its points are
// those the script gave: on the screen.
class recording_script
{
public:
	void pointer(std::optional<pointi> screen, double glide_seconds, double now);
	void click(double now);
	void mark(std::string_view name, double now);

	// The script as it stood, so one frame is drawn from one moment of it: the pointer, and where it clicked last.
	struct view
	{
		scripted_pointer pointer;
		pointi click_point;

		// The ring that click has spread to `t` seconds in, if it is spreading. `cell` is the size of the pointer's
		// image, which the ring grows from.
		std::optional<click_ring> ring(double t, int cell) const;
	};

	view current() const;

	// Writes the moments named, and the movie's end at `length`, beside the movie. False where the file could not be
	// written, which is logged.
	bool write_markers(core::file_path movie, double length) const;

private:
	mutable std::mutex _mutex;
	scripted_pointer _pointer;
	pointi _click_point;
	std::vector<std::pair<double, std::string>> _markers;
};

// Draws the ring into the frame, over what is under it.
void draw_click_ring(core::surface& frame, const click_ring& ring);

// An arrow pointer with its tip at `tip`, drawn into the frame: white with a dark edge, smoothed. `cell` is the
// size of the square a pointer's image is made in - 32 pixels at 96 DPI - which the arrow fills three fifths of.
// For a platform that has no pointer image of the system's to draw.
void draw_pointer_arrow(core::surface& frame, pointi tip, int cell);

// Records a window by polling its pixels: `capture` gives the window as it draws itself now, as a surface, and is
// called on the UI thread, once for each frame it is asked for. A platform that cannot record the desktop's pixels
// records the window's own so. Frames are encoded on a worker of the recorder's own, through the movie writer.
std::unique_ptr<screen_recording> start_window_recording(const screen_recording_request& request,
                                                         std::function<core::surface_ptr()> capture);
