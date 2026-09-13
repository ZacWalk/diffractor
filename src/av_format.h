// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: FFmpeg-based media format decoder. Handles video/audio stream parsing, codec management,
// frame extraction, seeking, and format conversion using libavformat and libavcodec, decodes the
// subtitles of a stream or of a sidecar file, and copies an audio or video file's packets into a new
// file of its own format, or an MP4, for Edit's lossless trims, sound removal, turns and repairs, with an MP4's
// index moved before its media when asked.

#pragma once

#include "av_sound.h"
#include "av_subtitle.h"
#include "files.h"

struct SwsContext;
struct AVFormatContext;
struct AVStream;
struct SwrContext;
struct AVCodecContext;
struct AVBufferRef;
struct AVFrame;
struct AVPacket;
struct AVHWFramesContext;

class file_scan_result;

namespace libfiles
{
	struct media_scan_result;
}
class audio_buffer;
class av_frame;
class av_packet;

// What the caller will do with the container once it is open. This decides how much of the file the
// demuxer may read before it answers, so every caller states it rather than inheriting a default.
// Container metadata - including an XMP packet written at the end of the file - is read by the
// demuxer's own header pass and is unaffected by the choice.
enum class media_intent
{
	// Properties only, for the index. Never decodes a picture, seeks, or displays, so the stream
	// probe is held to a byte budget instead of decoding frames to characterise the codec.
	metadata,
	// One frame at a chosen position.
	thumbnail,
	// Continuous decode with seeking and timing.
	playback
};
struct av_pts_correction;
struct audio_info_t;
struct video_info_t;
struct file_load_result;
struct load_diagnostic;

// These cannot be forward-declared: an opaque enum declaration is an MSVC extension, and giving
// them a fixed underlying type here would contradict FFmpeg's own definition.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244) // FFmpeg's C clipping helpers in libavutil/common.h narrow an int implicitly
#endif
extern "C"
{
#include <libavutil/pixfmt.h>
#include <libavutil/samplefmt.h>
#include <libavcodec/codec_id.h>
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif

// Whether FFmpeg can hand this stream to the platform's hardware decoder at all. It offers hardware
// surfaces only for 4:2:0 -- 8-bit for H.264, MPEG-2 and VC-1, and 10-bit as well for HEVC, VP9 and
// AV1 -- so 10-bit or 4:2:2 H.264 and 4:2:2 HEVC from a camera decode in software from the start,
// with threads, instead of meeting a hardware decoder that has no surface to give them. A stream
// whose format the probe did not settle is left for the decoder to answer.
inline bool av_hw_decode_eligible(const AVCodecID codec, const AVPixelFormat format)
{
	const auto any = format == AV_PIX_FMT_NONE;
	const auto eight_bit_420 = format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P;

	switch (codec)
	{
	case AV_CODEC_ID_H264:
	case AV_CODEC_ID_MPEG2VIDEO:
	case AV_CODEC_ID_VC1:
	case AV_CODEC_ID_WMV3: return any || eight_bit_420;
	case AV_CODEC_ID_HEVC:
	case AV_CODEC_ID_VP9:
	case AV_CODEC_ID_AV1: return any || eight_bit_420 || format == AV_PIX_FMT_YUV420P10LE;
	default: return false;
	}
}

// Decoded pictures frame threading may hold beyond the read-ahead queue: each thread keeps one in
// flight, so the thread count is what bounds them.
inline constexpr size_t av_frame_thread_bytes = 192_z * 1024 * 1024;

// Threads for a software video decoder. Slice threading holds no extra pictures, so cores alone bound
// it -- MPEG-2, DV, ProRes and DNxHD thread only this way. Frame threading is bounded by cores and by
// what its pictures cost, so 1080p gets the full eight while 8K keeps two.
constexpr int av_video_decode_threads(const bool frame_threading, const size_t frame_bytes, const unsigned cores)
{
	const auto by_cores = static_cast<int>(std::clamp(cores, 1u, 8u));
	if (!frame_threading || frame_bytes == 0) return by_cores;
	const auto by_memory = static_cast<int>(std::clamp<size_t>(av_frame_thread_bytes / frame_bytes, 2, 8));
	return std::min(by_cores, by_memory);
}

// Whether this hardware device can decode this stream, answered by the platform from the driver's
// decoder profiles, output formats and configurations at this size. Asked before a session commits:
// FFmpeg's own AV1 decoder has no software path to fall back to, and every other decoder falls back
// single-threaded, so a refusal is cheaper found first than discovered while decoding.
bool av_platform_hw_decode_supported(AVBufferRef* device, AVCodecID codec, int bit_depth, int width, int height);

// False once the driver has removed the device - a reset or an update - so a cached device is
// replaced rather than handed to the next session.
bool av_platform_hw_device_usable(AVBufferRef* device);

// Makes the hardware decode device: the render device itself where it carries the video interfaces, so a
// picture is copied once on one device into the texture the renderer draws; otherwise a device of its own on
// the GPU the renderer draws with, since a decoder on another GPU cannot share its pictures with the renderer
// and each would be copied through system memory. Null when no device can be made, and the stream then
// decodes in software.
AVBufferRef* av_platform_create_hw_device(int device_type);

using av_packet_ptr = std::shared_ptr<av_packet>;
using av_frame_ptr = std::shared_ptr<av_frame>;

// docs/faces.md#33-videos: one key frame of a video's picture stream, as the container holds it - its packet, and when
// it is shown on the timeline playback uses - read by one thread for another to decode.
struct av_key_frame
{
	av_packet_ptr packet;
	double time = 0.0;
	// The stream's next picture packet, where the key frame is the first of a picture's two fields - as camcorders
	// store interlaced video in transport streams - and the picture is whole only with its second.
	av_packet_ptr next;

	size_t bytes() const;
};

// What decodes a stream's key frames: the stream's parameters, copied from the decoder that read them, shared by the
// threads that decode them.
struct av_key_frame_codec;
using av_key_frame_codec_ptr = std::shared_ptr<const av_key_frame_codec>;

// One key frame decoded alone: packed 32-bit, fitted within max_dim and never enlarged, carrying the orientation it is
// shown in, made whole where it is interlaced and tone mapped where it is HDR. Null where it does not decode. Any
// thread; each keeps a decoder for the stream it decoded last, as a video's frames come to it in turn.
core::surface_ptr av_decode_key_frame(const av_key_frame_codec& codec, const av_key_frame& frame, sizei max_dim);

struct av_nearest_frame_choice
{
	bool found = false;
	bool reached = false;
	double best_time = 0.0;
	double best_dist = std::numeric_limits<double>::max();

	bool consider(const double time, const double wanted_time, const double tolerance)
	{
		const auto dist = fabs(time - wanted_time);
		const auto improved = dist < best_dist;

		if (improved)
		{
			best_dist = dist;
			best_time = time;
			found = true;
		}

		if (time >= wanted_time || (found && best_dist <= tolerance))
		{
			reached = true;
		}

		return improved;
	}
};

inline bool should_drain_delayed_video_frames_at_eof(const av_nearest_frame_choice& choice)
{
	return !choice.reached;
}

inline bool should_use_kept_sequential_frame(const double kept_time, const double decoded_time,
                                             const double target_time)
{
	return !core::equiv(kept_time, decoded_time) && fabs(kept_time - target_time) <= fabs(decoded_time - target_time);
}

inline bool is_key(const std::string_view l, const std::string_view r)
{
	return core::icmp(l, r) == 0;
}

class file_type;
using file_type_by_extension = core::hash_map<std::string_view, file_type_ref, core::ihash, core::ieq>;
void av_initialise();

// Describes a single FFmpeg codec for documentation generation.
enum class av_codec_media_type
{
	video,
	audio,
	other
};

struct av_codec_doc
{
	std::string name;      // short codec name, e.g. "h264"
	std::string long_name; // human readable name, e.g. "H.264 / AVC / MPEG-4 AVC"
	av_codec_media_type media_type = av_codec_media_type::other;
};

// Enumerates the decoders compiled into the linked FFmpeg build. Used to
// generate the "Formats and Codecs" documentation page.
std::vector<av_codec_doc> av_supported_codecs();

// Extracts the camcorder recording date/time embedded in a raw DV video frame
// (DVCAM / DV-in-AVI). FFmpeg's DV demuxer does not surface this, so the
// BCD-encoded VAUX recording-date (0x62) and recording-time (0x63) packs are
// decoded here. Returns an invalid date when no usable pack is present.
core::date_t dv_extract_rec_datetime(const uint8_t* frame, size_t frame_size);

// Fills in the lock a hardware decode device takes around its pictures, for the renderer to hold while
// it copies one: the platform's, since the device is. Leaves it empty where the device has none.
void av_platform_decode_lock(const AVHWFramesContext* frames, render::video_picture& picture);

// The hardware decoder whose surfaces the renderer can present, answered by the platform layer.
// A hwaccel is installed only for this exact pair, so a decoder can never hand back a surface
// format the pipeline has no way to show. device_type is an AVHWDeviceType, kept as an int so
// this header does not have to pull in libavutil/hwcontext.h; AV_HWDEVICE_TYPE_NONE is zero.
struct av_hw_decode_target
{
	int device_type = 0;
	AVPixelFormat pix_fmt = AV_PIX_FMT_NONE;

	bool is_available() const { return device_type != 0 && pix_fmt != AV_PIX_FMT_NONE; }
};

av_hw_decode_target av_platform_hw_decode_target();

double av_time_from_frame(const av_frame_ptr& f);
int av_seek_gen_from_frame(const av_frame_ptr& f);
bool av_frame_is_eof(const av_frame_ptr& f);
int av_packet_stream_index(const av_packet_ptr& p);
bool av_packet_is_eof(const av_packet_ptr& p);

// The picture the decode thread converted for upload, or null while the frame still holds the
// decoder's own buffers - a hardware surface the renderer shares directly.
core::const_surface_ptr av_frame_surface(const av_frame_ptr& f);
// The frame as the renderers take it. av_frame is complete only in av_format.cpp, so a caller that
// holds one converts it here.
render::video_frame_ptr av_video_frame(const av_frame_ptr& f);

// The matrix a video's YCbCr is converted by, as an ITU-T H.273 code point, and whether it was assumed: the one the
// video states, else the one players assume of an untagged picture - BT.2020's where its primaries or transfer are
// BT.2020's or HDR's, BT.709's for anything larger than standard definition, UHD included, and BT.601's for standard
// definition. The renderer converts by it, and the info pane names it, so the two cannot disagree.
struct av_matrix
{
	int code = 1;
	bool assumed = false;
};

av_matrix av_video_matrix(int matrix, int primaries, int transfer, sizei size);
// The matrix and range a frame's YCbCr is decoded with: its matrix as av_video_matrix finds it.
core::color_space av_frame_color_space(const AVFrame& frame);
// Where a frame's chroma lies, from its AVChromaLocation: left-sited where the stream does not say.
core::chroma_siting av_chroma_siting(int chroma_location);

// Asked by a renderer that cannot share the decoder's hardware surfaces of this layout - the AVPixelFormat
// the hardware frames hold - so from then on the decode thread downloads and converts those rather than the
// thread that presents them. Surfaces of other layouts are still shared.
void av_request_cpu_video_frames(int surface_format);
// Playing time covered by an audio frame's samples; 0 when the frame is not audio.
double av_audio_frame_duration(const av_frame_ptr& f);
bool av_is_frame_empty(const av_frame_ptr& f);

// Bytes a queued item charges against the queue's read-ahead budget.
template <typename T> size_t av_queued_payload_bytes(const std::shared_ptr<T>&)
{
	return 0;
}

size_t av_queued_payload_bytes(const av_packet_ptr& p);

// A decoded frame charges what it actually occupies: its own buffers when the decoder produced
// pixels, or the surface it pins in the hardware pool when it did not.
size_t av_queued_payload_bytes(const av_frame_ptr& f);

// Read-ahead the decoded queues may hold. A count alone made read-ahead cost whatever the
// resolution cost - 16 queued 1920x816 frames measure 63 MB, and 4K is four times that - so the
// budget is stated in bytes and the count is only the ceiling for frames small enough not to
// reach it.
inline constexpr size_t av_read_ahead_max_frames = 16;
inline constexpr size_t av_read_ahead_bytes = 24_z * 1024 * 1024;

// Below this the queue absorbs no decode jitter at all, so the byte budget never takes it lower
// however large a single frame is.
inline constexpr size_t av_read_ahead_min_frames = 3;

// Frames of `frame_bytes` each that the read-ahead budget allows. Sizes the queue and, for
// hardware decoding, the surface pool the queue draws from, so the two cannot disagree.
constexpr size_t av_read_ahead_frames(const size_t frame_bytes)
{
	if (frame_bytes == 0) return av_read_ahead_max_frames;
	return std::clamp(av_read_ahead_bytes / frame_bytes, av_read_ahead_min_frames, av_read_ahead_max_frames);
}

struct av_rational
{
	int num = 0;
	int den = 0;
};

struct video_info_t
{
	sizei display_dimensions;
	sizei render_dimensions;
	sizei aspect_ratio;
	AVPixelFormat format = {};
	bool is_yuv = false;
};

class audio_resampler final : core::no_copy
{
	// The resampler and its output buffer, each freed by its own deleter.
	struct resampler_free
	{
		void operator()(SwrContext* swr) const noexcept;
	};
	struct buffer_free
	{
		void operator()(uint8_t* buffer) const noexcept;
	};

	std::unique_ptr<SwrContext, resampler_free> _aud_resampler;
	audio_info_t _frame_info;
	audio_info_t _output_info;
	audio_info_t _stream_info;
	double _gain = 1.0;

	// Reusable conversion scratch, sized for the output format and grown on demand
	// so the playback path does not allocate per decoded frame.
	std::unique_ptr<uint8_t, buffer_free> _out_buffer;
	int _out_buffer_size = 0;

	bool prepare_output(uint8_t** planes, int samples, const audio_info_t& format);

public:
	audio_resampler(const audio_info_t& info);
	~audio_resampler();

	// Reset after a discontinuity; unlike drain(), this discards filter history.
	void flush();
	// Emits any samples the resampler still has buffered (e.g. rate-conversion tail)
	// into audio_buffer at end of stream so the audio is not cut short.
	void drain(audio_buffer& audio_buffer, int gen);
	void resample(const av_frame_ptr& frame, audio_buffer& audio_buffer);
	void resample(const AVFrame& frame, audio_buffer& audio_buffer, double time, int generation);

	// Software gain (>= 1.0) applied to resampled samples. Used for volume boost
	// above 100%, which the device volume (0.0-1.0) cannot provide. 1.0 = no boost.
	void set_gain(const double gain) { _gain = gain; }
};

class av_scaler final : public render::surface_scaler, core::no_copy
{
	// The scaling context and the frame an interlaced one is made whole in, each freed by its own deleter.
	struct scaler_free
	{
		void operator()(SwsContext* sws) const noexcept;
	};
	struct frame_free
	{
		void operator()(AVFrame* frame) const noexcept;
	};

	std::unique_ptr<SwsContext, scaler_free> _scaler;
	// The 16-bit R'G'B' an HDR picture passes through on its way to the tone-mapping cube, kept between
	// frames: at 4K it is 50 MB, which allocated and cleared for every frame cost as much as the
	// conversion itself.
	std::vector<uint16_t> _hdr_signal;
	// A download that fails fails for every later frame too, so the report is made once rather than
	// once a frame.
	bool _hw_download_failure_logged = false;
	// The pictures presentable_surface made, written over once the queue, the presenter and the renderer
	// have let them go: at a video frame's size a fresh block is fresh pages to fault in and clear, every
	// frame. Only the thread presentable_surface runs on touches it.
	std::vector<core::surface_ptr> _presentation_surfaces;
	// An interlaced frame scale_frame was given, made whole: kept between calls, as the frame it came from is.
	std::unique_ptr<AVFrame, frame_free> _progressive;

	// A surface for the next prepared picture: one held here alone when there is one, else a new one.
	core::surface_ptr reusable_surface();

	// Rows of three 16-bit samples a pixel for a picture of this extent, in _hdr_signal.
	uint16_t* hdr_signal_rows(sizei extent);

	// Converts a software frame at its own size into packed BGRA.
	bool convert_frame(const AVFrame& frame, core::color_space cs, const core::surface_ptr& surface_out, double time,
	                   core::orientation orientation);
	// Converts a PQ or HLG frame into BT.709 SDR BGRA at dimensions_out, through the cube the renderer
	// samples for the same frame.
	bool convert_hdr(const AVFrame& frame, const core::tone_map_lut& lut, const core::surface_ptr& surface_out,
	                 sizei dimensions_out, double time, core::orientation orientation, bool high_quality);

public:
	~av_scaler() override;

	// A hardware frame's pixels in system memory, with the frame's properties copied across, or null. The
	// caller frees it.
	AVFrame* download(const AVFrame& frame);

	bool scale_surface(const core::const_surface_ptr& surface_in, core::surface_ptr& surface_out, sizei dimensions_out,
	                   bool high_quality = true) override;
	bool convert_yuv_surface(const core::surface& surface_in, const core::surface_ptr& surface_out) override;
	bool scale_surface(const render::video_frame& frame, const core::surface_ptr& surface_out) override;
	bool scale_surface(const av_frame_ptr& frame, const core::surface_ptr& surface_out);
	// container_sar carries the demuxer's stream aspect ratio, which is the only place an MP4 pasp
	// box surfaces - FFmpeg never copies it onto the codec parameters or the decoded frame. An interlaced
	// frame is shown as one of its fields made whole: the first, or the second where that is the one wanted,
	// with what moved since previous - the frame before it, where the caller has one.
	bool scale_frame(const AVFrame& frame, core::surface_ptr& surface, sizei max_dim, double time,
	                 core::orientation orientation, av_rational container_sar = {}, bool preserve_alpha = false,
	                 const AVFrame* previous = nullptr, bool second_field = false);

	// The picture exactly as the renderer will upload it, made on the decode thread: NV12 or P010 for a
	// renderer that samples YUV - the planes hardware-decoded frames arrive in - and packed BGRA for
	// anything else. Null when it cannot be made, which leaves the frame for the presenter as before.
	core::surface_ptr presentable_surface(const AVFrame& frame, double time, core::orientation orientation);
};

// Decodes one still image from encoded bytes. This is the path for the formats Diffractor reads but
// has no dedicated decoder for - GIF, BMP, TIFF, TGA, SGI, the portable pixmaps, DPX - all of which
// ffmpeg carries on every platform. Returns null when the bytes are not an image it knows.
//
// TGA, SGI, the portable pixmaps and DPX have no signature worth probing, so a caller that knows the
// file name passes its extension: that is the only thing that can name the format for those.
core::surface_ptr av_decode_still(core::cspan data, sizei max_dim, std::string_view extension_hint = {},
                                  load_diagnostic* diagnostic = nullptr);

template <typename T> class av_queue final : public core::no_copy
{
	// Depth at which a producer stops reading ahead. Deep enough to absorb decode
	// jitter, shallow enough that a seek discards little work - and bounded by
	// av_read_ahead_bytes as well, so the same depth does not cost four times as much
	// at 4K as it does at 1080p.
	static constexpr size_t max_queued = av_read_ahead_max_frames;

	// Hard ceiling, distinct from the read-ahead target above. The read loop demuxes
	// while *either* queue is below max_queued, so a stream whose queue never fills -
	// an attached-picture cover-art "video" track, or an audio track that ends before
	// the video - would otherwise let the other stream buffer the rest of the file.
	// Bounded by both count and bytes: 256 4K keyframes would be hundreds of megabytes.
	static constexpr size_t hard_max_queued = 256;
	static constexpr size_t hard_max_bytes = 32_z * 1024 * 1024;

	mutable core::mutex _mutex;
	_Guarded_by_(_mutex) std::deque<std::shared_ptr<T>> _q;
	_Guarded_by_(_mutex) size_t _bytes = 0;

public:
	av_queue() = default;

	~av_queue() { clear(); }

	void clear()
	{
		core::exclusive_lock lock(_mutex);
		_q.clear();
		_bytes = 0;
	}

	template <typename U> void push(U&& packet)
	{
		core::exclusive_lock lock(_mutex);
		_bytes += av_queued_payload_bytes(packet);
		_q.emplace_back(std::forward<U>(packet));
	}

	double front_time() const
	{
		core::shared_lock lock(_mutex);
		if (_q.empty() || _q.front() == nullptr) return 0.0;
		return av_time_from_frame(_q.front());
	}

	std::shared_ptr<T> front() const
	{
		core::shared_lock lock(_mutex);
		if (_q.empty()) return nullptr;
		return _q.front();
	}

	bool pop(std::shared_ptr<T>& result)
	{
		core::exclusive_lock lock(_mutex);
		if (_q.empty()) return false;
		result = std::move(_q.front());
		_q.pop_front();
		const auto bytes = av_queued_payload_bytes(result);
		_bytes -= std::min(_bytes, bytes);
		return true;
	}

	bool is_empty() const
	{
		core::shared_lock lock(_mutex);
		return _q.empty();
	}

	bool should_receive() const
	{
		core::shared_lock lock(_mutex);
		if (_q.size() >= max_queued) return false;
		return _q.size() < av_read_ahead_min_frames || _bytes < av_read_ahead_bytes;
	}

	bool is_full() const
	{
		core::shared_lock lock(_mutex);
		return _q.size() >= hard_max_queued || _bytes >= hard_max_bytes;
	}
};

using av_packet_queue = av_queue<av_packet>;
using av_frame_queue = av_queue<av_frame>;

enum class av_stream_type
{
	video,
	audio,
	data,
	subtitle
};

// How a video's pictures are scanned, as far as the stream says: progressive, or interlaced with the top or bottom
// field shown first, or interlaced in an order it does not say.
enum class av_scan : uint8_t
{
	unknown,
	progressive,
	interlaced,
	top_field_first,
	bottom_field_first,
};

struct av_stream_info
{
	int index = 0;
	bool is_playing = false;
	av_stream_type type = av_stream_type::data;
	std::string title;
	std::string codec;
	std::string fourcc;
	std::string language;
	std::string pixel_format;
	// The codec profile as FFmpeg names it - "Main 10", "High" - or empty where the stream names none.
	std::string profile;
	// Bits a sample of a video stream carries; zero when the stream does not say.
	int bit_depth = 0;
	// The HDR transfer a video stream is tagged with - "PQ" or "HLG" - or empty for SDR.
	std::string hdr_transfer;
	// A video stream's colour as ITU-T H.273 code points - 2, unspecified, where it states none, and the matrix 0,
	// RGB's own, for an RGB or grey stream, which no matrix converts - whether its range is full, where it says, and
	// its pictures' size, by which av_video_matrix assumes a matrix it does not state.
	int color_primaries = 2;
	int color_transfer = 2;
	int color_matrix = 2;
	std::optional<bool> full_range;
	sizei coded_size;
	av_scan scan = av_scan::unknown;
	int audio_sample_rate = 0;
	int audio_channels = 0;
	prop::audio_sample_t audio_sample_type = prop::audio_sample_t::none;
	bool is_commentary = false;
	bool is_audio_description = false;
	// A subtitle stream that translates only foreign speech, and shows even when subtitles are off.
	bool is_forced = false;
	int rotation = 0;

	metadata_kv_list metadata;
};

// A video stream's colour as the info pane names it - "BT.709", "BT.601 full range", "BT.709 (assumed)" where the
// stream states no matrix - or empty for an RGB or grey stream, or an untagged one of no known size.
std::string av_colour_text(const av_stream_info& stream);
// "interlaced, top field first", "interlaced, bottom field first" or "interlaced"; empty for a stream that is
// progressive or does not say.
std::string av_scan_text(const av_stream_info& stream);

enum class metadata_standard
{
	media,
	exif,
	iptc,
	xmp,
	raw,
	ffmpeg,
	icc,
	// How the container itself is put together: segments, tables, and the encoder traces they leave.
	structure
};

// One embedded block as found in the file. `bytes` and `parsed` let the pane report what the block
// is and whether it was understood, so an unreadable block is distinguishable from an absent one.
struct metadata_block
{
	metadata_standard standard = metadata_standard::media;
	metadata_kv_list values;
	uint64_t bytes = 0;
	bool parsed = true;
	std::string raw;

	metadata_block() = default;

	metadata_block(const metadata_standard s, metadata_kv_list v) noexcept : standard(s), values(std::move(v)) {}

	metadata_block(const metadata_standard s, metadata_kv_list v, const uint64_t b, const bool p,
	               std::string r = {}) noexcept :
		standard(s), values(std::move(v)), bytes(b), parsed(p), raw(std::move(r))
	{
	}
};

class av_media_info
{
public:
	std::vector<av_stream_info> streams;
	std::vector<metadata_block> metadata;
	// What Windows' Explorer shows first of a photo's text, which the panel sets beside the item's own where they
	// differ.
	prop::windows_text windows;
	df::image_ptr cover_art;

	core::cached pixel_format = {};
	core::cached video_codec = {};
	core::cached audio_codec = {};
	int audio_sample_rate = 0;
	int audio_channels = 0;

	int64_t bitrate = 0;
	double start = 0;
	double end = 0;
	// Frames per second as the container reports it, guessed where the stream does not say. Zero
	// when there is no video stream.
	double video_frame_rate = 0;

	sizei display_dimensions;
	sizei render_dimensions;

	core::orientation display_orientation = core::orientation::top_left;
	prop::audio_sample_t audio_sample_type = prop::audio_sample_t::none;

	bool has_audio = false;
	bool has_video = false;
	bool has_multiple_audio_streams = false;
};

// Turns a decoder's timestamps into a usable, strictly increasing presentation time.
// FFmpeg already resolves PTS against DTS and publishes the answer as
// AVFrame::best_effort_timestamp, so this only adds what it does not do: synthesising a
// timestamp when the stream supplies none, and repairing one that fails to advance.
struct av_pts_correction
{
	int64_t last_output;    /// Last timestamp returned (keeps the output monotonic)
	int64_t frame_interval; /// Smallest positive step seen (synthesis fallback)

	av_pts_correction();
	void clear();
	// best_effort, pts and dts are AVFrame::best_effort_timestamp, ::pts and ::pkt_dts;
	// duration is AVFrame::duration (0 if unknown). Result is in stream time-base units.
	int64_t guess(int64_t best_effort, int64_t pts, int64_t dts, int64_t duration = 0);
};

class av_format_decoder final : public core::no_copy
{
	// FFmpeg's state for the open file, each part freed by its own deleter as it goes: the format context with the
	// I/O context the decoder reads the file through, a codec context, the hardware device. close() lets them go in
	// the order they depend on one another.
	struct format_close
	{
		void operator()(AVFormatContext* fc) const noexcept;
	};
	struct codec_free
	{
		void operator()(AVCodecContext* c) const noexcept;
	};
	struct buffer_unref
	{
		void operator()(AVBufferRef* b) const noexcept;
	};
	using codec_context_ptr = std::unique_ptr<AVCodecContext, codec_free>;

	std::unique_ptr<AVFormatContext, format_close> _format_context;
	core::file_path _path;
	mutable bool _eof = false;

	av_pts_correction _pts_vid;
	av_pts_correction _pts_aud;
	platform::file_ptr _file;
	// For playback, the container as libfiles read it: info() describes the streams and tags by it.
	std::shared_ptr<const libfiles::media_scan_result> _media_scan;

public:
	av_format_decoder() = default;
	~av_format_decoder() { close(); }

	std::unique_ptr<audio_resampler> make_audio_resampler() const;

	const core::file_path path() const { return _path; }

	bool open(core::file_path path, media_intent intent);
	bool open(const platform::file_ptr& file, core::file_path path, media_intent intent);
	void init_streams(int video_track, int audio_track, bool can_use_hw, bool video_only, bool can_use_threads);

	av_packet_ptr read_packet() const;

	// Lands on the key frame at or before `wanted`. Every caller decodes forward from there -
	// settling onto the sought frame, resuming where the user left off, or picking the frame
	// nearest a preview position - so a seek must never skip past what was asked for.
	bool seek(double wanted) const;
	void close();
	// with_tags false leaves the container's tags and packet to a libfiles scan that read them.
	void extract_metadata(file_scan_result& sr, bool with_tags = true) const;

	int64_t bitrate() const;

	const df::image_ptr& cover_art() const { return _cover_art; }

	// Opens one of the file's subtitle streams beside the playing ones, after init_streams, so the demuxer
	// reads it rather than skipping it. False when the stream is no subtitle or no decoder will take it.
	bool open_subtitle_stream(int stream_index);
	int subtitle_stream_id() const { return _subtitle_stream_index; }
	const subtitle_script& subtitle_script_info() const { return _subtitle_script; }
	// One packet of the subtitle stream as events on the presentation timeline. An event with neither
	// text nor pictures marks the moment an image subtitle is cleared.
	std::vector<subtitle_event> decode_subtitle(const av_packet_ptr& packet, int gen);
	void flush_subtitles();

private:
	codec_context_ptr _subtitle_context;
	int _subtitle_stream_index = -1;
	av_rational _subtitle_base;
	subtitle_script _subtitle_script;
	sizei _subtitle_canvas;
	bool _subtitle_forced = false;

public:

private:
	mutable std::unique_ptr<av_scaler> _scaler;
	// Used only by the video decode thread to prepare pictures for upload. A scaler holds conversion
	// state, and _scaler is also reached from the read thread when a frame is captured.
	std::unique_ptr<av_scaler> _presentation_scaler;

	codec_context_ptr _video_context;
	codec_context_ptr _audio_context;

	std::unique_ptr<AVBufferRef, buffer_unref> _hw_device_ctx;

	// True while this decoder holds a reference on the process-wide hardware-decode crash
	// guard (set when a HW decode context is opened, released on close). Ensures the guard
	// is decremented exactly once per increment even if close() runs more than once.
	bool _hw_decode_guard_held = false;

	bool _has_video = false;
	bool _has_audio = false;
	bool _has_multiple_audio_streams = false;

	int _video_stream_index = -1; // _pVideoStream->index
	int _audio_stream_index = -1; // _pVideoStream->index
	int64_t _bitrate = 0;

	std::vector<av_stream_info> _streams;
	df::image_ptr _cover_art;

	double _start_time = 0;
	double _end_time = 0;
	// What the container's transform, or the latest frame's, shows the picture as: turn and mirror together.
	std::atomic<core::orientation> _orientation = core::orientation::top_left;

	// Where extract_frame_at last left the decoder, so the next call can tell a step forward from a
	// jump. Negative means the position is unknown and the next call must seek. Any seek clears it,
	// so a decoder shared with another extraction path cannot walk on from somewhere it no longer is.
	mutable double _sequential_time = -1;
	mutable av_frame_ptr _sequential_prev;
	mutable av_frame_ptr _sequential_next;

	av_rational _video_base;
	av_rational _audio_base;
	av_rational _video_stream_aspect_ratio;

	int64_t _video_start_time = 0;
	int64_t _audio_start_time = 0;

	// The instant the presentation timeline starts, in AV_TIME_BASE units. Every playing
	// stream measures its timestamps from this one instant, so the offset between audio and
	// video survives; subtracting each stream's own start_time silently removed it.
	int64_t _time_origin = 0;

	// The cancel token of an audio walk in progress, for its duration only, so a read blocked on a slow
	// volume gives up once its caller has moved on. A picture extraction never sets it: its caller
	// always gets the first frame it can, cancelled or not. Closing the application stops every read.
	const core::cancel_token* _io_abandon = nullptr;

	bool io_should_stop() const;
	static int read_io(void* opaque, uint8_t* buf, int buf_size);
	static int64_t seek_io(void* opaque, int64_t offset, int whence);
	static int interrupt_io(void* opaque);

	// Sets a stream's AVDiscard for a scope, and puts the previous one back.
	class stream_discard_scope final : core::no_copy
	{
		AVStream* _stream = nullptr;
		int _previous = 0;

	public:
		stream_discard_scope(AVStream* stream, int discard);
		~stream_discard_scope();
	};

	stream_discard_scope discard_video_while_reading_audio() const;

	void update_orientation(const AVFrame* frame);
	core::orientation calc_orientation() const;

	// A null packet drains the decoder, which is how the last pictures of a stream come out.
	bool decode_frame(core::surface_ptr& dest_surface, AVCodecContext* ctx, const AVPacket* packet, sizei max_dim);

	// Pulls every frame the decoder currently has ready onto the output queue,
	// timestamping each from the stream's time base. Shared by the normal decode
	// path and the end-of-stream drain so both stay in step.
	void receive_available_frames(AVCodecContext* ctx, av_pts_correction& pts, av_rational base, int64_t start,
	                              int seek_gen, av_frame_queue& frames);

	// Converts a decoded picture into the surface the renderer uploads, on the decode thread, so that
	// presenting it does no conversion. A hardware frame the renderer can share is left as it is.
	void prepare_for_presentation(av_frame& frame);

	// An interlaced frame holds two pictures a field period apart. Each is made whole and prepared, the first in
	// frame itself and the second in the frame returned, timed a field period after it, for the caller to queue
	// after frame. Null for a progressive frame, or one that cannot be made progressive, which the caller
	// prepares as it is.
	av_frame_ptr prepare_fields(av_frame& frame, av_rational base);
	// A field period, in seconds: half the frame's duration, or of the stream's frame period.
	double field_period(const AVFrame& frame, av_rational base) const;
	// The frame before the one being prepared, kept for prepare_fields to see what moved; let go at a seek, at
	// the end of the stream and wherever the stream turns progressive, which leaves the next field nothing to
	// compare.
	av_frame_ptr _field_history;
	int _field_history_gen = -1;

	// Decode forward from the current (freshly seeked) position to the frame
	// nearest wanted_time, scaling that frame into dest_surface. Shared by thumbnail
	// and scrubber-preview extraction so both land on the pointed-at frame rather
	// than the key frame at the start of its GOP. Stops early at the first frame within
	// `tolerance` seconds of the target, and answers with the nearest frame reached so far
	// once `abandon` fires.
	bool decode_nearest_frame(core::surface_ptr& dest_surface, sizei max_dim, double wanted_time, double tolerance,
	                          core::cancel_token abandon);
	void clear_sequential_frame_bracket() const;
	bool scale_sequential_frame(core::surface_ptr& dest_surface, sizei max_dim, const av_frame& frame) const;

	friend class av_player;
	friend class av_session;

public:
	bool has_audio() const { return _has_audio; }

	bool has_video() const { return _has_video; }

	int video_stream_id() const { return _video_stream_index; }

	int audio_stream_id() const { return _audio_stream_index; }

	video_info_t video_information() const;
	core::orientation orientation() const { return calc_orientation(); }
	double video_frame_rate() const;
	// The mean rate over the stream: its frames divided by its length. A phone's variable-rate video can
	// declare a rate several times the one its frames come at. Zero when the container does not say.
	double video_average_frame_rate() const;
	audio_info_t audio_info() const;

	bool extract_seek_frame(core::surface_ptr& dest_surface, sizei max_dim, double pos_numerator = 10,
	                        double pos_denominator = 100, core::cancel_token abandon = {});
	// tolerance_fraction says how near the requested position the frame has to be, as a fraction of
	// the duration. Zero decodes to the exact frame; a caller that only needs a sense of the content
	// asks for slack and gets an answer a whole GOP sooner.
	bool extract_thumbnail(core::surface_ptr& dest_surface, sizei max_dim, double pos_numerator = 10,
	                       double pos_denominator = 100, bool exact_frame = true, double tolerance_fraction = 0.0,
	                       core::cancel_token abandon = {});
	// The frame nearest `wanted_time`, decoding forward from wherever this decoder already sits and
	// seeking only when the target is behind it or far enough ahead that walking there costs more.
	// A caller stepping through a clip in order therefore keeps one decoder open across frames
	// instead of reopening the file for each, which is the difference between a preview and a
	// slideshow.
	bool extract_frame_at(core::surface_ptr& dest_surface, sizei max_dim, double wanted_time,
	                      double tolerance_seconds = 0.0, core::cancel_token abandon = {});
	// docs/faces.md#33-videos: the picture stream's first key frame at or after `wanted` on the timeline, read for a
	// decoder on another thread. Seeks to it, or with `in_order` reads on from where the demuxer stands, for a file
	// that cannot seek. Empty past the last key frame, or where none can be read. After init_streams.
	std::optional<av_key_frame> read_key_frame(double wanted, bool in_order = false);
	// What decodes those key frames on another thread; null without a picture stream to read them from.
	av_key_frame_codec_ptr key_frame_codec() const;
	// Peak amplitude per bucket over the whole audio stream, 0-255, for showing where the sound is.
	// Empty when the file carries no audio. This decodes the stream once from wherever it is
	// positioned, so it belongs on a worker and on a decoder nothing else is using.
	std::vector<uint8_t> extract_audio_peaks(int buckets, core::cancel_token abandon = {});
	// The whole audio stream as interleaved 16-bit stereo at `sample_rate`. A buffer is what lets a
	// caller play a clip by position rather than by packet clock, and that simplicity is what it is
	// bought with: 48 kHz stereo costs 192 KB a second, so the read stops at `max_seconds`.
	// Empty when the file carries no audio. Decodes the whole stream, so it belongs on a worker.
	std::vector<int16_t> extract_audio_pcm(int sample_rate, double max_seconds, core::cancel_token abandon = {});
	// Decodes only the retained presentation interval. Samples are placed by timestamp, so a stream
	// offset becomes silence rather than shifting the soundtrack against the picture.
	std::vector<int16_t> extract_audio_pcm_range(int sample_rate, double start_seconds, double duration_seconds,
	                                             core::cancel_token abandon = {});
	file_load_result render_frame(const av_frame_ptr& frame_in) const;
	void receive_frames(av_packet_queue& packets, av_frame_queue& frames);

	av_media_info info() const;

	double start_time() const { return _start_time; }
	double end_time() const { return _end_time; }
	double to_video_seconds(int64_t vt) const;
};

// Every event in a subtitle file - a sidecar beside its video - with its script and canvas, timed from the
// start of the file. Read whole into memory, so only files up to a size a subtitle file has; run on a
// worker. Empty when the file holds no subtitle FFmpeg can decode.
struct subtitle_file
{
	subtitle_script script;
	sizei canvas;
	std::vector<subtitle_event> events;
};

subtitle_file decode_subtitle_file(core::file_path path);

// A subtitle file's text in UTF-8: one already in it, or with a byte-order mark FFmpeg reads, is left alone;
// any other is read as Windows-1252, which most older SRT files were saved in.
std::string subtitle_text_as_utf8(std::string_view bytes);

// Edit's lossless audio and video edits. The file's own packets are copied into a new file - of the same format, or an
// MP4 - by FFmpeg's muxer for it, so nothing is decoded or encoded; docs/design.md owns what Edit offers.
struct av_edits
{
	// Seconds on the timeline the player shows, which starts at 0. An end of 0 keeps the rest.
	double start = 0.0;
	double end = 0.0;
	bool remove_audio = false;
	// Clockwise quarter turns added to the turn the file already declares.
	int quarter_turns = 0;
	// How the copy is written, which changes nothing it shows. An MP4 or a QuickTime file is written with its index
	// before its media, so it can play while it is still downloading; one that had it there keeps it there either way.
	bool index_first = false;
	// A damaged file is copied as far as it can be read, and what cannot be is left out rather than failing the copy.
	bool repair = false;

	bool is_trimmed() const { return start > 0.0 || end > 0.0; }
	bool is_turned() const { return quarter_turns % 4 != 0; }
	bool has_changes() const { return is_trimmed() || remove_audio || is_turned(); }
	bool operator==(const av_edits&) const = default;
};

// What a lossless edit can do to one file, copied in one format, and what its copy would leave out.
struct av_edit_plan
{
	// FFmpeg could open the file and read what it holds. A file it cannot is neither edited nor repaired by a copy.
	bool readable = false;
	bool can_edit = false;
	bool has_video = false;
	bool has_audio = false;
	// The MP4 and QuickTime family, whose track turn every player honours.
	bool can_rotate = false;
	// The container hides what a copy keeps before a trimmed start, with an MP4 edit list; elsewhere the
	// copy starts at the key frame before it.
	bool exact_start = false;
	// The MP4 and QuickTime family, whose index - the movie box - can be written before the media.
	bool can_index_first = false;
	double duration = 0.0;
	// The streams this format's writer cannot hold, and so the copy leaves out, named for the panel.
	std::vector<std::string> dropped;
};

// The extension a copy of a video or a sound file is saved under in a format other than its own: MP4, which Save As
// offers every file Edit copies, and the format a file whose own has no writer here is saved in.
constexpr std::string_view av_mp4_extension = "mp4";

// The FFmpeg muxer that writes a file of this extension back, or empty for a format Edit does not rewrite.
std::string_view av_edit_muxer(std::string_view extension);

// What Save As offers a copy in a format: the format's own name, not translated, and every extension it is written
// under, this one first. Empty for a format Edit does not write.
struct av_edit_format
{
	std::string_view name;
	std::vector<std::string_view> extensions;
};
av_edit_format av_edit_format_of(std::string_view extension);
// Opens the file to see what a lossless edit can do to it, copied into a file of `extension`: its own format, or
// MP4. With none, its own where Edit writes it back, and MP4 where Edit does not. Reads the file, so on a worker.
av_edit_plan av_plan_edits(core::file_path path, std::string_view extension = {});

enum class av_remux_status
{
	done,
	cancelled,
	failed
};

// What a repairing copy left out of a damaged file. A copy made in full leaves nothing out.
struct av_remux_repairs
{
	// Damaged parts skipped: reads that failed, and packets whose timing the copy could not hold.
	int skipped = 0;
	// Where the copy ends, in seconds on the timeline, when the file could be read no further; negative when it was
	// read to its end.
	double ended_at = -1.0;

	bool any() const { return skipped > 0 || ended_at >= 0.0; }
};

struct av_remux_result
{
	av_remux_status status = av_remux_status::failed;
	// FFmpeg's or the file layer's own words, for the log.
	std::string error;
	av_remux_repairs repairs;
};

// Writes `edits` of `source` to `destination`, a new file in the format its extension names: the source's own, or an
// MP4, which starts where the source's timeline does. A trim keeps every picture from a key frame of its own at or
// before its start; a format with an edit list starts playing at the start itself. Nothing is written to `source`,
// and a failed or cancelled copy leaves `destination` incomplete for the caller to remove. A repairing copy takes a
// read the source fails for damage, and a packet the copy cannot hold for one to leave out, and says what it left
// out; any other copy fails on either.
av_remux_result av_remux(core::file_path source, core::file_path destination, const av_edits& edits,
                         const core::cancel_token& cancel);

// Whether an MP4's or a QuickTime file's index - its movie box - comes before its media, as in a file made to
// play while it downloads. False for any other file.
bool av_index_first(core::file_path path);

enum class av_index_move
{
	unchanged,
	moved,
	cancelled,
	failed
};

// Writes `path`, an MP4 or a QuickTime file whose index follows its media, to `moved` with the index moved before
// the media and the media's offsets in it moved to match; nothing else changes. Unchanged, with nothing written, for
// a file whose index is already first, any other file, or one whose offsets would no longer fit. The caller removes
// `moved` when it is not used.
av_index_move av_move_index_first(core::file_path path, core::file_path moved, const core::cancel_token& cancel);

// Test seam: whether the copy's read at this position of its source fails, which the file layer reports by
// reading nothing, so a test can fail one part-way through a file.
extern std::function<bool(uint64_t position)> test_remux_read_fails;
