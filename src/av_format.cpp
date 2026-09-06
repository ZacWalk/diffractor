// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Media decoding through FFmpeg and the native tracker bridge. Provides frame scaling,
// audio resampling, metadata extraction for the files libfiles cannot describe, hardware acceleration
// support, decode-thread preparation of pictures for upload, and the HDR-to-SDR tone mapping cube.
// A played file's streams and tags are described by libfiles' reading of its container. Subtitles are
// decoded here, a stream's as the read thread meets its packets and a sidecar's whole, into av_subtitle's
// events. Edit's lossless audio and video edits copy a file's packets into a new file of its own format
// through FFmpeg's muxer for it, reading on past damage when repairing, and an MP4's index can be moved
// before its media.

#include "pch.h"
#include "av_format.h"
#include "av_deinterlace.h"
#include "av_player.h"
#include "av_pcm.h"
#include "av_tracker.h"
#include "metadata.h"
#include "files.h"
#include "libfiles/hdr.h"
#include "libfiles/media.h"

// Both of these are MSVC dialect repairs. excpt.h has no equivalent elsewhere, and __restrict__ is
// a real keyword on GCC and Clang: defining it away there would strip the qualifier FFmpeg's
// headers rely on rather than supply one MSVC lacks.
#ifdef _MSC_VER
#include <excpt.h>
// NOLINTNEXTLINE(bugprone-reserved-identifier): the GCC spelling FFmpeg's headers use
#define __restrict__
#endif

// NOLINTNEXTLINE(bugprone-reserved-identifier): FFmpeg's headers require it of C++
#define __STDC_CONSTANT_MACROS
#define FF_API_PIX_FMT 0

extern "C"
{
#include "libavformat/avformat.h"
#include "libavutil/display.h"
#include "libavutil/opt.h"
#include "libavutil/imgutils.h"
#include "libavutil/mastering_display_metadata.h"
#include "libavutil/pixdesc.h"
#include "libswscale/swscale.h"
#include "libswresample/swresample.h"
#include "libavcodec/avcodec.h"
#include "libavutil/frame.h"
#include "libavutil/hwcontext.h"
#include "libavutil/intreadwrite.h"
#include "libavutil/timecode.h"
}

core_assert_movable(av_stream_info);

////////////////////////////////////////////////
////////////////////////////////////////////////
////////////////////////////////////////////////
////////////////////////////////////////////////

static void av_log(void*, [[maybe_unused]] const int level, [[maybe_unused]] const char* format,
                   [[maybe_unused]] va_list argList)
{
#ifdef _DEBUG
	if (level <= AV_LOG_WARNING)
	{
		if (strstr(format, "%td") == nullptr && strstr(format, "%ti") == nullptr) // Don't handle '%td'
		{
			va_list copy;
			va_copy(copy, argList);
			const auto length = std::vsnprintf(nullptr, 0, format, copy);
			va_end(copy);
			if (length > 0)
			{
				std::string result(static_cast<size_t>(length) + 1u, '\0');
				std::vsnprintf(result.data(), result.size(), format, argList);
				core::debug_output(result);
			}
		}
	}
#endif
}

void av_initialise()
{
	av_log_set_level(AV_LOG_WARNING);
	av_log_set_callback(av_log);
}

std::vector<av_codec_doc> av_supported_codecs()
{
	std::vector<av_codec_doc> result;

	const AVCodec* codec = nullptr;
	void* iter = nullptr;

	while ((codec = av_codec_iterate(&iter)) != nullptr)
	{
		if (!av_codec_is_decoder(codec))
		{
			continue;
		}

		auto media_type = av_codec_media_type::other;

		switch (codec->type)
		{
		case AVMEDIA_TYPE_VIDEO: media_type = av_codec_media_type::video; break;
		case AVMEDIA_TYPE_AUDIO: media_type = av_codec_media_type::audio; break;
		default: continue; // only document video and audio codecs
		}

		result.emplace_back(
			av_codec_doc{codec->name ? codec->name : "", codec->long_name ? codec->long_name : "", media_type});
	}

	return result;
}

static double calc_duration(int64_t t, const AVRational& base, const int64_t start)
{
	if (t == AV_NOPTS_VALUE) t = 0;
	if (start != AV_NOPTS_VALUE) t -= start;
	// Scale in double: a 64-bit timestamp times a large time-base numerator overflows.
	return static_cast<double>(t) * base.num / base.den;
}

static double calc_duration(int64_t t, const int64_t& start)
{
	if (t == AV_NOPTS_VALUE) t = 0;
	if (start != AV_NOPTS_VALUE) t -= start;
	return t / static_cast<double>(AV_TIME_BASE);
}

static int hex_char_to_int(const char byte)
{
	if (byte >= '0' && byte <= '9') return byte - '0';
	if (byte >= 'a' && byte <= 'f') return byte - 'a' + 10;
	if (byte >= 'A' && byte <= 'F') return byte - 'A' + 10;
	return 0;
}

static std::vector<uint8_t> unescape_xmp(const char* sz)
{
	std::string result;

	const auto len = strlen(sz);
	result.reserve(len);

	for (auto i = 0u; i < len; i++)
	{
		auto c = sz[i];
		if (c == '\\')
		{
			if (i + 3 < len && sz[i + 1] == 'x')
			{
				c = static_cast<char>(hex_char_to_int(sz[i + 2]) << 4 | hex_char_to_int(sz[i + 3]));
				i += 3;
			}
		}
		result += c;
	}

	return {result.data(), result.data() + result.size()};
}

static int64_t codec_working_bytes_per_pixel(const AVCodecID codec_id)
{
	switch (codec_id)
	{
	case AV_CODEC_ID_MJPEG:
	case AV_CODEC_ID_MJPEGB:
	case AV_CODEC_ID_LJPEG:
		// Progressive 4:4:4 JPEG/MJPEG can hold full sample planes plus coefficient and
		// non-zero-count arrays before the BGRA destination exists. Ten bytes per pixel is a
		// conservative admission bound for that finite working set.
		return 10;
	default: return 4;
	}
}

static int64_t codec_pixel_ceiling(const AVCodecID codec_id)
{
	if (render::max_decode_bytes <= 0) return 0;
	return std::max<int64_t>(1, render::max_decode_bytes / codec_working_bytes_per_pixel(codec_id));
}

static void set_probe_decode_ceiling(AVDictionary** const opts, const AVCodecID codec_id)
{
	const auto max_pixels = codec_pixel_ceiling(codec_id);
	if (max_pixels > 0) av_dict_set_int(opts, "max_pixels", max_pixels, 0);
}

static AVDictionary** alloc_stream_probe_options(const AVFormatContext* const fc)
{
	if (!fc || fc->nb_streams == 0 || render::max_decode_bytes <= 0) return nullptr;

	auto** result = static_cast<AVDictionary**>(av_calloc(fc->nb_streams, sizeof(AVDictionary*)));
	if (!result) return nullptr;

	for (unsigned i = 0; i < fc->nb_streams; ++i)
	{
		const auto* const stream = fc->streams[i];
		if (stream && stream->codecpar) set_probe_decode_ceiling(&result[i], stream->codecpar->codec_id);
	}

	return result;
}

static void free_stream_probe_options(AVDictionary*** const opts, const unsigned count)
{
	if (!opts || !*opts) return;
	for (unsigned i = 0; i < count; ++i) av_dict_free(&(*opts)[i]);
	av_freep(opts);
}

static bool reject_over_budget_codec_working(load_diagnostic* const diagnostic, const AVCodecID codec_id,
                                             const sizei source_dimensions, const std::string_view format)
{
	if (diagnostic) diagnostic->source_dimensions = source_dimensions;

	const auto bytes = static_cast<int64_t>(source_dimensions.cx) * source_dimensions.cy *
	                   codec_working_bytes_per_pixel(codec_id);
	if (bytes <= render::max_decode_bytes) return false;

	if (diagnostic) diagnostic->over_budget = true;

	core::log(__FUNCTION__,
	          std::format("{} {} x {} needs {} of codec working storage, over the {} budget", format,
	                      source_dimensions.cx, source_dimensions.cy, platform::format_size(core::file_size(bytes)),
	                      platform::format_size(core::file_size(render::max_decode_bytes))));
	return true;
}

static bool frame_palette_uses_alpha(const AVFrame& frame)
{
	if (!frame.data[0] || !frame.data[1] || frame.width <= 0 || frame.height <= 0) return false;

	std::array<bool, 256> used{};

	for (auto y = 0; y < frame.height; ++y)
	{
		const auto* const line = frame.data[0] + static_cast<ptrdiff_t>(y) * frame.linesize[0];

		for (auto x = 0; x < frame.width; ++x)
		{
			used[line[x]] = true;
		}
	}

	const auto* const palette = std::bit_cast<const uint32_t*>(frame.data[1]);

	for (auto index = 0u; index < used.size(); ++index)
	{
		if (used[index] && ((palette[index] >> 24) & 0xff) != 0xff) return true;
	}

	return false;
}

static bool frame_packed_alpha_is_used(const AVFrame& frame, const AVPixFmtDescriptor& desc)
{
	if (desc.nb_components < 4 || frame.width <= 0 || frame.height <= 0) return false;

	const auto alpha = desc.comp[desc.nb_components - 1];
	if (alpha.depth != 8 || alpha.plane < 0 || alpha.plane >= 4 || !frame.data[alpha.plane]) return true;

	auto all_zero = true;
	auto all_opaque = true;

	for (auto y = 0; y < frame.height; ++y)
	{
		const auto* const line = frame.data[alpha.plane] + static_cast<ptrdiff_t>(y) * frame.linesize[alpha.plane];

		for (auto x = 0; x < frame.width; ++x)
		{
			const auto a = line[x * alpha.step + alpha.offset];
			all_zero &= a == 0;
			all_opaque &= a == 0xff;

			if (!all_zero && !all_opaque) return true;
		}
	}

	return false;
}

static bool av_frame_uses_alpha(const AVFrame& frame)
{
	const auto fmt = static_cast<AVPixelFormat>(frame.format);
	const auto* const desc = av_pix_fmt_desc_get(fmt);
	if (!desc || !(desc->flags & AV_PIX_FMT_FLAG_ALPHA)) return false;
	if (fmt == AV_PIX_FMT_PAL8) return frame_palette_uses_alpha(frame);
	return frame_packed_alpha_is_used(frame, *desc);
}

static std::string normalize_still_extension_hint(const std::string_view extension_hint)
{
	if (extension_hint.empty() || extension_hint.front() == '.') return std::string(extension_hint);
	return std::format(".{}", extension_hint);
}

static bool tga_declares_alpha(const core::cspan data, const std::string_view extension_hint)
{
	if (core::icmp(extension_hint, ".tga") != 0 || data.size < 18) return true;
	if (data.data[16] != 32) return true;
	return (data.data[17] & 0x0f) != 0;
}

static sizei hinted_tga_dimensions(const core::cspan data, const std::string_view extension_hint)
{
	if (core::icmp(extension_hint, ".tga") != 0 || data.size < 18) return {};
	return {static_cast<int>(data.data[12] | (data.data[13] << 8)),
	        static_cast<int>(data.data[14] | (data.data[15] << 8))};
}

static sizei hinted_bmp_dimensions(const core::cspan data, const std::string_view extension_hint)
{
	if (core::icmp(extension_hint, ".bmp") != 0 || data.size < 26 || data.data[0] != 'B' || data.data[1] != 'M')
	{
		return {};
	}

	const auto width = static_cast<int32_t>(data.data[18] | (data.data[19] << 8) | (data.data[20] << 16) |
	                                        (data.data[21] << 24));
	const auto height = static_cast<int32_t>(data.data[22] | (data.data[23] << 8) | (data.data[24] << 16) |
	                                         (data.data[25] << 24));
	return {std::abs(width), std::abs(height)};
}

static bool reject_hinted_over_budget_still(load_diagnostic* const diagnostic, const core::cspan data,
                                            const std::string_view extension_hint)
{
	if (const auto tga_dimensions = hinted_tga_dimensions(data, extension_hint); !tga_dimensions.is_empty())
	{
		return reject_over_budget_source(diagnostic, tga_dimensions, "ffmpeg");
	}

	if (const auto bmp_dimensions = hinted_bmp_dimensions(data, extension_hint); !bmp_dimensions.is_empty())
	{
		return reject_over_budget_source(diagnostic, bmp_dimensions, "ffmpeg");
	}

	return false;
}

// A display matrix's clockwise turn, normalised onto [0,360), and whether it mirrors the picture before
// turning it. Shared by the container-level (stream) and frame-level side data so both map onto the same
// set of orientations, and read as libfiles reads a container's transform, so the player shows a file as
// its scan does: a transform that mirrors has a negative determinant, and undoing the mirror leaves the turn.
struct display_turn
{
	double rotation = 0.0;
	bool mirrored = false;
};

static display_turn turn_from_display_matrix(const uint8_t* const data, const size_t size)
{
	if (!data || size < 9 * sizeof(int32_t))
	{
		return {};
	}

	int32_t matrix[9];
	std::memcpy(matrix, data, sizeof(matrix));

	display_turn result;
	result.mirrored = static_cast<double>(matrix[0]) * matrix[4] - static_cast<double>(matrix[1]) * matrix[3] < 0.0;

	if (result.mirrored)
	{
		const auto negated = [](const int32_t v)
		{
			return v == INT32_MIN ? INT32_MAX : -v;
		};
		matrix[0] = negated(matrix[0]);
		matrix[1] = negated(matrix[1]);
	}

	const auto theta = -av_display_rotation_get(matrix);
	result.rotation = theta - 360.0 * floor(theta / 360.0 + 0.9 / 360.0);
	return result;
}

static display_turn get_display_turn(const AVStream* const st)
{
	const AVPacketSideData* side_data = av_packet_side_data_get(st->codecpar->coded_side_data,
	                                                            st->codecpar->nb_coded_side_data,
	                                                            AV_PKT_DATA_DISPLAYMATRIX);

	return side_data ? turn_from_display_matrix(side_data->data, side_data->size) : display_turn{};
}

// Locates a DV VAUX recording-date (0x62) or recording-time (0x63) pack within a
// raw DV frame. These packs live in the three VAUX DIF blocks (block index 3, 4
// and 5) of each DIF sequence and are duplicated at two pack slots within each
// block. The offsets mirror those written by the DV muxer (libavformat/dvenc.c
// dv_inject_metadata). Returns a pointer to the 5-byte pack, or null.
static const uint8_t* dv_find_vaux_pack(const uint8_t* frame, const size_t frame_size, const uint8_t pack_id,
                                        const int off_a, const int off_b)
{
	constexpr int dif_sequence_size = 12000; // 150 DIF blocks * 80 bytes
	constexpr int vaux_blocks[] = {80 * 3, 80 * 4, 80 * 5};

	for (int seq = 0; seq < 12; ++seq)
	{
		const int seq_base = seq * dif_sequence_size;
		if (static_cast<size_t>(seq_base) >= frame_size) break;

		for (const int block : vaux_blocks)
		{
			for (const int pack : {off_a, off_b})
			{
				const int offs = seq_base + block + pack;
				if (offs >= 0 && static_cast<size_t>(offs) + 5 <= frame_size && frame[offs] == pack_id)
				{
					return &frame[offs];
				}
			}
		}
	}

	return nullptr;
}

core::date_t dv_extract_rec_datetime(const uint8_t* frame, const size_t frame_size)
{
	if (!frame) return {};

	const auto* const date_pack = dv_find_vaux_pack(frame, frame_size, 0x62, 13, 58);
	if (!date_pack) return {};

	// Date pack: PC2 = day, PC3 = month, PC4 = two-digit year (all BCD).
	const int day = ((date_pack[2] >> 4) & 0x03) * 10 + (date_pack[2] & 0x0f);
	const int month = ((date_pack[3] >> 4) & 0x01) * 10 + (date_pack[3] & 0x0f);
	const int year2 = ((date_pack[4] >> 4) & 0x0f) * 10 + (date_pack[4] & 0x0f);

	if (day < 1 || day > 31 || month < 1 || month > 12 || year2 > 99) return {};

	const int year = year2 < 75 ? 2000 + year2 : 1900 + year2;

	// Time pack: PC2 = seconds, PC3 = minutes, PC4 = hours (all BCD). Optional.
	int hour = 0, minute = 0, second = 0;
	const auto* const time_pack = dv_find_vaux_pack(frame, frame_size, 0x63, 18, 63);

	if (time_pack)
	{
		second = ((time_pack[2] >> 4) & 0x07) * 10 + (time_pack[2] & 0x0f);
		minute = ((time_pack[3] >> 4) & 0x07) * 10 + (time_pack[3] & 0x0f);
		hour = ((time_pack[4] >> 4) & 0x03) * 10 + (time_pack[4] & 0x0f);

		if (hour > 23 || minute > 59 || second > 59)
		{
			hour = minute = second = 0;
		}
	}

	return {year, month, day, hour, minute, second};
}

// The ID3 picture type FFmpeg names in an attached picture's comment, which it writes for FLAC and ASF pictures as
// well; -1 for a picture whose container does not type it, as MP4's does not.
static int attached_picture_type(const AVStream* stream)
{
	static constexpr std::string_view types[] = {
		// clang-format off
		"Other", "32x32 pixels 'file icon'", "Other file icon", "Cover (front)", "Cover (back)", "Leaflet page",
		"Media (e.g. label side of CD)", "Lead artist/lead performer/soloist", "Artist/performer", "Conductor",
		"Band/Orchestra", "Composer", "Lyricist/text writer", "Recording Location", "During recording",
		"During performance", "Movie/video screen capture", "A bright coloured fish", "Illustration",
		"Band/artist logotype", "Publisher/Studio logotype",
		// clang-format on
	};

	const auto* const comment = stream->metadata ? av_dict_get(stream->metadata, "comment", nullptr, 0) : nullptr;
	if (!comment || !comment->value) return -1;
	const auto found = std::ranges::find(types, std::string_view(comment->value));
	return found == std::ranges::end(types) ? -1 : static_cast<int>(found - std::ranges::begin(types));
}

// The attached pictures that can be a file's cover art, its front cover first and then the rest in the file's
// order; none when every picture it carries is something else, so that nothing stands in for a cover it lacks.
static std::vector<const AVStream*> cover_art_streams(const AVFormatContext* fc)
{
	std::vector<const AVStream*> result;

	for (auto i = 0u; fc && i < fc->nb_streams; ++i)
	{
		const auto* const stream = fc->streams[i];
		if (!stream || (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) == 0) continue;

		const auto type = attached_picture_type(stream);
		if (type == id3_front_cover) result.insert(result.begin(), stream);
		else if (type < 0 || is_cover_art_picture_type(type)) result.emplace_back(stream);
	}

	return result;
}

// The first of them whose picture decodes.
static df::image_ptr load_cover_art(const AVFormatContext* fc)
{
	for (const auto* const stream : cover_art_streams(fc))
	{
		const auto& packet = stream->attached_pic;
		if (auto decoded = load_image_file({packet.data, static_cast<size_t>(packet.size)})) return decoded;
	}

	return {};
}

// Reads the first full DV video frame from the demuxer and extracts its embedded
// recording date/time. Used for DVCAM / DV-in-AVI files, whose creation date is
// stored inside the DV frames rather than the container.
static core::date_t read_dv_rec_datetime(AVFormatContext* fc, const int video_stream_index)
{
	if (!fc || video_stream_index < 0 || video_stream_index >= static_cast<int>(fc->nb_streams)) return {};

	// The date is read whether or not the picture is being decoded, and a stream nothing decodes is
	// discarded, so the demuxer would otherwise never hand a DV frame back.
	auto* const stream = fc->streams[video_stream_index];
	const auto previous_discard = stream->discard;
	stream->discard = AVDISCARD_DEFAULT;

	// Rewind so we read the first recorded frame (a thumbnail extraction may have
	// left the demuxer positioned mid-stream).
	av_seek_frame(fc, -1, 0, AVSEEK_FLAG_BACKWARD);

	core::date_t result;
	auto* pkt = av_packet_alloc();

	for (int tries = 0; tries < 64 && av_read_frame(fc, pkt) >= 0; ++tries)
	{
		// A full SD DV frame is 120000 (NTSC) / 144000 (PAL) bytes; require at
		// least one DIF sequence so the VAUX pack offsets are in range.
		if (pkt->stream_index == video_stream_index && pkt->data && pkt->size >= 12000)
		{
			result = dv_extract_rec_datetime(pkt->data, static_cast<size_t>(pkt->size));
			av_packet_unref(pkt);
			if (result.is_valid()) break;
			continue;
		}

		av_packet_unref(pkt);
	}

	av_packet_free(&pkt);
	stream->discard = previous_discard;
	return result;
}

static void populate_properties(const AVFormatContext* ctx, file_scan_result& result, const bool with_tags)
{
	if (ctx)
	{
		result.nb_streams = ctx->nb_streams;
		result.duration = calc_duration(ctx->duration, AV_NOPTS_VALUE);

		// FFmpeg's mov demuxer reads the iTunes 'rtng' atom - the content advisory flag, 0 none,
		// 1 explicit, 2 clean - under the shared "rating" key, where an explicit-content marker would
		// read as a one-star rating.
		const auto is_mov = ctx->iformat && std::string_view(ctx->iformat->name).starts_with("mov");
		const AVDictionaryEntry* tag = nullptr;

		while (with_tags && (tag = av_dict_get(ctx->metadata, "", tag, AV_DICT_IGNORE_SUFFIX)))
		{
			if (core::icmp(tag->key, "xmp") == 0 || core::icmp(tag->key, "id3v2_priv.XMP") == 0)
			{
				result.metadata.xmp = unescape_xmp(tag->value);
			}
			else if (is_mov && core::icmp(tag->key, "rating") == 0)
			{
				result.ffmpeg_metadata.emplace_back(std::string_view{"itunes_advisory"}, core::utf8_cast(tag->value));
			}
			else
			{
				result.ffmpeg_metadata.emplace_back(tag->key, core::utf8_cast(tag->value));
			}
		}
	}
}

static AVSampleFormat to_AVSampleFormat(const prop::audio_sample_t sample_fmt)
{
	switch (sample_fmt)
	{
	case prop::audio_sample_t::none: return AV_SAMPLE_FMT_NONE;
	case prop::audio_sample_t::unsigned_8bit: return AV_SAMPLE_FMT_U8;
	case prop::audio_sample_t::signed_16bit: return AV_SAMPLE_FMT_S16;
	case prop::audio_sample_t::signed_32bit: return AV_SAMPLE_FMT_S32;
	case prop::audio_sample_t::signed_64bit: return AV_SAMPLE_FMT_S64;
	case prop::audio_sample_t::signed_float: return AV_SAMPLE_FMT_FLT;
	case prop::audio_sample_t::signed_double: return AV_SAMPLE_FMT_DBL;
	case prop::audio_sample_t::unsigned_planar_8bit: return AV_SAMPLE_FMT_U8P;
	case prop::audio_sample_t::signed_planar_16bit: return AV_SAMPLE_FMT_S16P;
	case prop::audio_sample_t::signed_planar_32bit: return AV_SAMPLE_FMT_S32P;
	case prop::audio_sample_t::signed_planar_64bit: return AV_SAMPLE_FMT_S64P;
	case prop::audio_sample_t::planar_float: return AV_SAMPLE_FMT_FLTP;
	case prop::audio_sample_t::planar_double: return AV_SAMPLE_FMT_DBLP;
	default:;
	}

	return AV_SAMPLE_FMT_NONE;
}

static prop::audio_sample_t to_sample_type(const AVSampleFormat format)
{
	switch (format)
	{
	case AV_SAMPLE_FMT_U8: return prop::audio_sample_t::unsigned_8bit;
	case AV_SAMPLE_FMT_S16: return prop::audio_sample_t::signed_16bit;
	case AV_SAMPLE_FMT_S32: return prop::audio_sample_t::signed_32bit;
	case AV_SAMPLE_FMT_FLT: return prop::audio_sample_t::signed_float;
	case AV_SAMPLE_FMT_DBL: return prop::audio_sample_t::signed_double;
	case AV_SAMPLE_FMT_U8P: return prop::audio_sample_t::unsigned_planar_8bit;
	case AV_SAMPLE_FMT_S16P: return prop::audio_sample_t::signed_planar_16bit;
	case AV_SAMPLE_FMT_S32P: return prop::audio_sample_t::signed_planar_32bit;
	case AV_SAMPLE_FMT_FLTP: return prop::audio_sample_t::planar_float;
	case AV_SAMPLE_FMT_DBLP: return prop::audio_sample_t::planar_double;
	case AV_SAMPLE_FMT_S64: return prop::audio_sample_t::signed_64bit;
	case AV_SAMPLE_FMT_S64P: return prop::audio_sample_t::signed_planar_64bit;
	default:
	case AV_SAMPLE_FMT_NONE: break;
	}

	return prop::audio_sample_t::none;
}

// The orientation a turn shows the picture with, numbered as EXIF numbers it: a quarter turn exactly, as a
// container states one, after the mirror when there is one; any other angle is shown unturned.
static core::orientation calc_orientation_impl(const display_turn& turn)
{
	const auto rr = core::round(turn.rotation);
	const auto quarter = rr == 90 || rr == 180 || rr == 270 ? rr : 0;
	return static_cast<core::orientation>(libfiles::orientation_from_turn(quarter, turn.mirrored));
}

// The codec in Diffractor's terms: FFmpeg's codec name, but "mpeg2" for "mpeg2video", "dv" for
// "dvvideo" and "pcm" for every linear PCM layout, whose depth is the sample type - the names libfiles
// gives the codecs it reads, so a file reads alike whichever described it.
static core::cached short_codec_name(const AVCodecParameters* const codec)
{
	if (!codec || codec->codec_id == AV_CODEC_ID_NONE) return {};

	switch (codec->codec_id)
	{
	case AV_CODEC_ID_MPEG1VIDEO: return "mpeg1"_c;
	case AV_CODEC_ID_MPEG2VIDEO: return "mpeg2"_c;
	case AV_CODEC_ID_DVVIDEO: return "dv"_c;
	case AV_CODEC_ID_PCM_ALAW: return "alaw"_c;
	case AV_CODEC_ID_PCM_MULAW: return "mulaw"_c;
	default: break;
	}

	const std::string_view name = avcodec_get_name(codec->codec_id);
	if (name.starts_with("pcm_")) return "pcm"_c;
	return core::cache(name);
}

// A pixel format as chroma and depth, as libfiles names a stream's: "yuv420", "yuv422 10bit", "gray",
// "rgb". Empty when unset or unknown.
static core::cached own_pixel_format(const int format)
{
	const auto* const desc = format == AV_PIX_FMT_NONE ? nullptr
	                                                   : av_pix_fmt_desc_get(static_cast<AVPixelFormat>(format));
	if (!desc) return {};

	const auto alpha = (desc->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
	std::string name;

	if (desc->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BAYER))
	{
		name = alpha ? "rgba" : "rgb";
	}
	else if (desc->nb_components <= 2)
	{
		name = alpha ? "graya" : "gray";
	}
	else
	{
		const auto w = desc->log2_chroma_w;
		const auto h = desc->log2_chroma_h;
		const auto* const chroma = w == 1 && h == 1   ? "420"
		                           : w == 1 && h == 0 ? "422"
		                           : w == 0 && h == 0 ? "444"
		                           : w == 2 && h == 0 ? "411"
		                           : w == 2 && h == 2 ? "410"
		                           : w == 0 && h == 1 ? "440"
		                                              : nullptr;
		if (!chroma) return {};
		name = std::format("{}{}", alpha ? "yuva" : "yuv", chroma);
	}

	if (desc->comp[0].depth > 8) name += std::format(" {}bit", desc->comp[0].depth);
	return core::cache(name);
}

// The audio sample type as the stream codes it: a depth for linear PCM and lossless codecs, none for a
// lossy one, whose samples have no depth until a decoder gives them one.
static prop::audio_sample_t coded_sample_type(const AVCodecParameters* const codec)
{
	const auto* const desc = codec ? avcodec_descriptor_get(codec->codec_id) : nullptr;
	if (!desc || (desc->props & AV_CODEC_PROP_LOSSLESS) == 0 || (desc->props & AV_CODEC_PROP_LOSSY) != 0)
	{
		return prop::audio_sample_t::none;
	}

	auto bits = codec->bits_per_raw_sample;
	if (bits <= 0) bits = av_get_bits_per_sample(codec->codec_id);
	if (bits <= 0) bits = codec->bits_per_coded_sample;

	const auto id = codec->codec_id;
	const auto is_float = id == AV_CODEC_ID_PCM_F16LE || id == AV_CODEC_ID_PCM_F24LE || id == AV_CODEC_ID_PCM_F32BE ||
	                      id == AV_CODEC_ID_PCM_F32LE || id == AV_CODEC_ID_PCM_F64BE || id == AV_CODEC_ID_PCM_F64LE;
	return coded_sample_type(static_cast<unsigned>(std::max(bits, 0)), is_float);
}

static void populate_audio_properties(const AVStream* const s, file_scan_result& result)
{
	auto* codec = s->codecpar;

	if (codec && codec->codec_type == AVMEDIA_TYPE_AUDIO)
	{
		if (const auto name = short_codec_name(codec); !core::is_empty(name)) result.audio_codec = name;

		result.audio_sample_rate = codec->sample_rate;
		result.audio_channels = codec->ch_layout.nb_channels;
		result.audio_sample_type = coded_sample_type(codec);
	}
}

static void populate_video_properties(const AVStream* const s, file_scan_result& result)
{
	const auto* codec = s->codecpar;

	if (codec && codec->codec_type == AVMEDIA_TYPE_VIDEO)
	{
		if (const auto name = short_codec_name(codec); !core::is_empty(name)) result.video_codec = name;

		result.width = codec->width;
		result.height = codec->height;

		// Apply the pixel (sample) aspect ratio so anamorphic / non-square-pixel
		// video reports its display dimensions rather than the stored frame size,
		// matching the aspect used during playback (#78).
		auto sar = codec->sample_aspect_ratio;

		if (sar.num == 0 || sar.den == 0 || sar.num == sar.den)
		{
			sar = s->sample_aspect_ratio;
		}

		if (sar.num > 0 && sar.den > 0 && sar.num != sar.den && codec->width > 0 && codec->height > 0)
		{
			const auto w = static_cast<int64_t>(codec->width);
			result.height = static_cast<uint32_t>(
				core::mul_div(w, static_cast<int64_t>(sar.den) * codec->height, static_cast<int64_t>(sar.num) * w));
		}

		if (const auto name = own_pixel_format(codec->format); !core::is_empty(name))
		{
			result.pixel_format = name;
		}

		// The depth and alpha the pixel format codes, as libfiles reads a stream's.
		if (const auto* const desc = codec->format == AV_PIX_FMT_NONE
		                                 ? nullptr
		                                 : av_pix_fmt_desc_get(static_cast<AVPixelFormat>(codec->format)))
		{
			result.picture.bit_depth = static_cast<uint8_t>(std::clamp(desc->comp[0].depth, 0, 255));
			result.picture.alpha = (desc->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
		}

		// FFmpeg's colour enumerations are H.273's code points, as libfiles reports them.
		if (codec->color_primaries > AVCOL_PRI_RESERVED0 && codec->color_primaries <= 0xFF)
			result.colour_primaries = static_cast<uint8_t>(codec->color_primaries);
		if (codec->color_trc > AVCOL_TRC_RESERVED0 && codec->color_trc <= 0xFF)
			result.colour_transfer = static_cast<uint8_t>(codec->color_trc);

		const auto rate = s->avg_frame_rate.num > 0 && s->avg_frame_rate.den > 0 ? s->avg_frame_rate : s->r_frame_rate;
		if (rate.num > 0 && rate.den > 0) result.frame_rate = av_q2d(rate);

		result.orientation = calc_orientation_impl(get_display_turn(s));
	}
}

int try_avcodec_send_packet(AVCodecContext* avctx, const AVPacket* avpkt)
{
	// A fault here (typically in a hardware decoder / GPU driver) is deliberately NOT caught:
	// it propagates to the global unhandled-exception handler so the app writes a minidump,
	// reports the crash, and is relaunched by Application Restart. The persisted hardware-decode
	// crash guard (see init_streams / apply_gpu_crash_guard) then disables HW video decoding on
	// the next launch. Swallowing the fault here would instead leave playback silently broken.
	return avcodec_send_packet(avctx, avpkt);
}

// Number of live decoders currently using hardware video decode. The crash guard flag is
// written on the 0->1 transition and cleared on the 1->0 transition so concurrent decoders
// (playback plus any preview) keep it set for as long as any hardware decode is in progress.
static std::atomic<int> g_hw_decode_sessions{0};

// The layout of a hardware frame's surfaces; AV_PIX_FMT_NONE for a frame in system memory.
static int hw_surface_format(const AVFrame& frame)
{
	const auto* const frames = frame.hw_frames_ctx ? std::bit_cast<const AVHWFramesContext*>(frame.hw_frames_ctx->data)
	                                               : nullptr;
	return frames ? frames->sw_format : AV_PIX_FMT_NONE;
}

////////////////////////////////////////////////
////////////////////////////////////////////////
////////////////////////////////////////////////
////////////////////////////////////////////////

class av_frame final : public render::video_frame
{
public:
	double time = 0.0;
	int gen = 0;
	core::orientation orientation = core::orientation::top_left;
	bool eof = false;

	// Allocated by FFmpeg rather than held by value: the struct's size is the library's to change,
	// and only av_frame_alloc is sized to the library actually linked.
	AVFrame* frm = nullptr;

	// The picture converted for upload on the decode thread, so presenting it is an upload and nothing
	// more. Once this exists frm is released, so the queue holds the picture only once.
	core::const_surface_ptr surface;

	// For an HDR picture the renderer shares straight from the decoder: the mapping to SDR its shader
	// applies, made here on the decode thread because making it is far too slow for a paint.
	core::tone_map_lut_ptr tone_map;

	bool operator<(const av_frame& other) const { return gen == other.gen ? time < other.time : gen < other.gen; }

	av_frame() : frm(av_frame_alloc())
	{
		if (!frm) throw std::bad_alloc();
	}

	// NOLINTNEXTLINE(performance-noexcept-move-constructor): it allocates a frame, which can throw
	av_frame(av_frame&& other) : av_frame()
	{
		av_frame_move_ref(frm, other.frm);
		copy_properties(other);
	}

	av_frame(const av_frame& other) : av_frame()
	{
		av_frame_ref(frm, other.frm);
		copy_properties(other);
	}

	av_frame& operator=(const av_frame& other)
	{
		if (this != &other)
		{
			av_frame_unref(frm);
			av_frame_ref(frm, other.frm);
			copy_properties(other);
		}
		return *this;
	}

	av_frame& operator=(av_frame&& other) noexcept
	{
		if (this != &other)
		{
			av_frame_unref(frm);
			av_frame_move_ref(frm, other.frm);
			copy_properties(other);
		}
		return *this;
	}

	~av_frame() { av_frame_free(&frm); }

	bool is_empty() const
	{
		if (surface) return surface->empty();
		return frm->width == 0 || frm->height == 0 || frm->data[0] == nullptr;
	}

	core::const_surface_ptr prepared_surface() const override { return surface; }

	render::video_picture picture() const override;

	void request_cpu_frames() const override { av_request_cpu_video_frames(hw_surface_format(*frm)); }

private:
	void copy_properties(const av_frame& other)
	{
		gen = other.gen;
		time = other.time;
		orientation = other.orientation;
		eof = other.eof;
		surface = other.surface;
		tone_map = other.tone_map;
	}
};

class av_packet
{
public:
	AVPacket* pkt = nullptr;
	int seek_ver = 0;
	bool eof = false;

	av_packet() : pkt(av_packet_alloc())
	{
		if (!pkt) throw std::bad_alloc();
	}

	// NOLINTNEXTLINE(performance-noexcept-move-constructor): it allocates a packet, which can throw
	av_packet(av_packet&& other) : av_packet()
	{
		av_packet_move_ref(pkt, other.pkt);
		seek_ver = other.seek_ver;
		eof = other.eof;
	}

	av_packet(const av_packet& other) : av_packet()
	{
		copy(other.pkt);
		seek_ver = other.seek_ver;
		eof = other.eof;
	}

	av_packet& operator=(const av_packet& other)
	{
		if (this != &other)
		{
			av_packet copied(other);
			*this = std::move(copied);
		}
		return *this;
	}

	av_packet& operator=(av_packet&& other) noexcept
	{
		if (this != &other)
		{
			av_packet_unref(pkt);
			av_packet_move_ref(pkt, other.pkt);
			seek_ver = other.seek_ver;
			eof = other.eof;
		}
		return *this;
	}

	~av_packet() noexcept { av_packet_free(&pkt); }

	void copy(const AVPacket* src_avpkt) const
	{
		if (src_avpkt == pkt) return;
		av_packet_unref(pkt);
		const auto result = av_packet_ref(pkt, src_avpkt);
		if (result < 0) throw app_exception(std::format("Cannot reference audio/video packet: {}", result));
	}

	void move(AVPacket* src_avpkt) const { av_packet_move_ref(pkt, src_avpkt); }

	bool is_empty() const { return pkt->data == nullptr; };
};

size_t av_queued_payload_bytes(const av_packet_ptr& p)
{
	return p && p->pkt && p->pkt->size > 0 ? static_cast<size_t>(p->pkt->size) : 0;
}

size_t av_queued_payload_bytes(const av_frame_ptr& f)
{
	if (!f) return 0;
	if (f->surface) return f->surface->size();

	const auto& frm = *f->frm;

	// A hardware frame's own buffer is a handle, not pixels. What it costs is the pool surface it
	// keeps checked out, and that pool is allocated in full when the stream opens, so charging the
	// surface is what makes one read-ahead budget size both the queue and the pool.
	if (frm.hw_frames_ctx)
	{
		const auto* const ctx = std::bit_cast<const AVHWFramesContext*>(frm.hw_frames_ctx->data);
		const auto bytes = av_image_get_buffer_size(ctx->sw_format, ctx->width, ctx->height, 1);
		return bytes > 0 ? static_cast<size_t>(bytes) : 0;
	}

	size_t result = 0;

	for (const auto* const buf : frm.buf)
	{
		if (buf) result += buf->size;
	}

	for (auto i = 0; i < frm.nb_extended_buf; ++i)
	{
		if (frm.extended_buf[i]) result += frm.extended_buf[i]->size;
	}

	return result;
}

av_pts_correction::av_pts_correction()
{
	clear();
}

void av_pts_correction::clear()
{
	last_output = AV_NOPTS_VALUE;
	frame_interval = 0;
}

int64_t av_pts_correction::guess(const int64_t best_effort, const int64_t pts, const int64_t dts,
                                 const int64_t duration)
{
	// Step 1 - take FFmpeg's own answer. avcodec_receive_frame runs guess_correct_pts over
	// (pts, pkt_dts) and publishes the result as best_effort_timestamp, using fault counters
	// that avcodec_flush_buffers resets with the decoder. Running a second, separately reset
	// copy of that heuristic here could only diverge from the decoder's view.
	int64_t result = best_effort;

	if (result == AV_NOPTS_VALUE) result = pts;
	if (result == AV_NOPTS_VALUE) result = dts;

	// Step 2 - guarantee a usable, strictly increasing result. Some codecs and
	// containers (raw video, MJPEG sequences, damaged MPEG-TS) supply no usable
	// timestamp or one that fails to advance. Emitting a stale/duplicate value
	// makes the presenter treat the frame as "not newer" and stall, so instead we
	// extend the timeline by one frame interval - preferring the decoder-reported
	// duration and otherwise the cadence learned from earlier frames.
	if (result != AV_NOPTS_VALUE && last_output != AV_NOPTS_VALUE && result > last_output)
	{
		// Smallest positive step seen, not the most recent one: a gap in a damaged stream
		// would otherwise become the synthetic step and run the timeline away from the media.
		const auto observed = result - last_output;
		frame_interval = frame_interval > 0 ? std::min(frame_interval, observed) : observed;
	}

	const auto step = duration > 0 ? duration : (frame_interval > 0 ? frame_interval : 1);

	if (result == AV_NOPTS_VALUE)
	{
		result = last_output == AV_NOPTS_VALUE ? 0 : last_output + step;
	}
	else if (last_output != AV_NOPTS_VALUE && result <= last_output)
	{
		result = last_output + step;
	}

	last_output = result;
	return result;
}

///////////////////////////////////////////////////
////////////////////////////////////////////////
////////////////////////////////////////////////
////////////////////////////////////////////////

// An unspecified matrix (very common) is guessed as players guess it: BT.2020 only for a picture whose
// transfer or primaries are BT.2020's, else BT.709 for anything HD - UHD included, since untagged 4K is
// ordinary SDR video far more often than BT.2020 - and BT.601 for SD. A reserved one says no more.
av_matrix av_video_matrix(const int matrix, const int primaries, const int transfer, const sizei size)
{
	if (matrix != AVCOL_SPC_UNSPECIFIED && matrix != AVCOL_SPC_RESERVED) return {matrix, false};

	const auto bt2020 = primaries == AVCOL_PRI_BT2020 || transfer == AVCOL_TRC_SMPTE2084 ||
	                    transfer == AVCOL_TRC_ARIB_STD_B67 || transfer == AVCOL_TRC_BT2020_10 ||
	                    transfer == AVCOL_TRC_BT2020_12;

	if (bt2020) return {AVCOL_SPC_BT2020_NCL, true};
	if (size.cx >= 1280 || size.cy > 576) return {AVCOL_SPC_BT709, true};
	return {AVCOL_SPC_BT470BG, true};
}

// Maps an AVFrame's signalled colour space + range onto the app's color_space enum.
core::color_space av_frame_color_space(const AVFrame& frm)
{
	const bool full_range = frm.color_range == AVCOL_RANGE_JPEG;

	switch (av_video_matrix(frm.colorspace, frm.color_primaries, frm.color_trc, {frm.width, frm.height}).code)
	{
	case AVCOL_SPC_BT709: return full_range ? core::color_space::rec709_full : core::color_space::rec709_limited;
	case AVCOL_SPC_BT2020_NCL:
	case AVCOL_SPC_BT2020_CL: return full_range ? core::color_space::rec2020_full : core::color_space::rec2020_limited;
	case AVCOL_SPC_BT470BG:
	case AVCOL_SPC_SMPTE170M:
	case AVCOL_SPC_SMPTE240M:
	default: return full_range ? core::color_space::rec601_full : core::color_space::rec601_limited;
	}
}

namespace
{
	std::string_view matrix_name(const int code)
	{
		switch (code)
		{
		case AVCOL_SPC_BT709: return "BT.709";
		case AVCOL_SPC_FCC: return "FCC";
		case AVCOL_SPC_BT470BG:
		case AVCOL_SPC_SMPTE170M: return "BT.601";
		case AVCOL_SPC_SMPTE240M: return "SMPTE 240M";
		case AVCOL_SPC_YCGCO: return "YCgCo";
		case AVCOL_SPC_BT2020_NCL: return "BT.2020";
		case AVCOL_SPC_BT2020_CL: return "BT.2020 constant luminance";
		case AVCOL_SPC_ICTCP: return "ICtCp";
		default: return {};
		}
	}
}

std::string av_colour_text(const av_stream_info& stream)
{
	if (stream.type != av_stream_type::video || stream.color_matrix == AVCOL_SPC_RGB) return {};

	const auto matrix = av_video_matrix(stream.color_matrix, stream.color_primaries, stream.color_transfer,
	                                    stream.coded_size);
	// The renderer assumes by the size of the pictures it is given, which a stream that says nothing of its own
	// leaves to them.
	if (matrix.assumed && stream.coded_size.is_empty()) return {};

	const auto name = matrix_name(matrix.code);
	auto text = name.empty() ? std::format("matrix {}", matrix.code) : std::string(name);
	if (stream.full_range.value_or(false)) text += " full range";
	if (matrix.assumed) text += " (assumed)";
	return text;
}

std::string av_scan_text(const av_stream_info& stream)
{
	switch (stream.scan)
	{
	case av_scan::interlaced: return "interlaced";
	case av_scan::top_field_first: return "interlaced, top field first";
	case av_scan::bottom_field_first: return "interlaced, bottom field first";
	case av_scan::unknown:
	case av_scan::progressive:
	default: return {};
	}
}

render::video_picture av_frame::picture() const
{
	render::video_picture result;
	result.width = frm->width;
	result.height = frm->height;
	result.orientation = orientation;
	result.color_space = av_frame_color_space(*frm);
	result.chroma_siting = av_chroma_siting(frm->chroma_location);
	result.tone_map = tone_map;

	if (frm->format == AV_PIX_FMT_D3D11)
	{
		result.texture = frm->data[0];
		result.index = std::bit_cast<uintptr_t>(frm->data[1]);
		av_platform_decode_lock(std::bit_cast<const AVHWFramesContext*>(frm->hw_frames_ctx->data), result);
	}

	return result;
}

double av_time_from_frame(const av_frame_ptr& f)
{
	return f ? f->time : 0.0;
}

int av_seek_gen_from_frame(const av_frame_ptr& f)
{
	return f ? f->gen : -1;
}

bool av_frame_is_eof(const av_frame_ptr& f)
{
	return f ? f->eof : false;
}

int av_packet_stream_index(const av_packet_ptr& p)
{
	return p && p->pkt ? p->pkt->stream_index : -1;
}

bool av_packet_is_eof(const av_packet_ptr& p)
{
	return p ? p->eof : false;
}

double av_audio_frame_duration(const av_frame_ptr& f)
{
	if (!f || f->frm->sample_rate <= 0) return 0.0;
	return static_cast<double>(f->frm->nb_samples) / f->frm->sample_rate;
}

bool av_is_frame_empty(const av_frame_ptr& f)
{
	return f ? f->is_empty() : false;
}

static bool is_yuv_format(const AVPixelFormat f)
{
	return f == AV_PIX_FMT_YUV420P || f == AV_PIX_FMT_YUVJ420P;
}

video_info_t av_format_decoder::video_information() const
{
	video_info_t result;

	if (_video_context)
	{
		auto ar = _video_context->sample_aspect_ratio;

		if (ar.num == 0 || ar.den == 0 || ar.den == ar.num)
		{
			ar = {_video_stream_aspect_ratio.num, _video_stream_aspect_ratio.den};
		}

		if (ar.num != 0 && ar.den != 0)
		{
			result.aspect_ratio = {ar.num, ar.den};
		}

		if (ar.num == 0 || ar.den == 0 || ar.den == ar.num)
		{
			result.display_dimensions = {_video_context->width, _video_context->height};
		}
		else
		{
			const auto width = static_cast<int64_t>(_video_context->width);
			const auto height = core::mul_div(width, ar.den * static_cast<int64_t>(_video_context->height),
			                                  ar.num * width);
			result.display_dimensions = {static_cast<int>(width), static_cast<int>(height)};
		}

		result.render_dimensions = {_video_context->width, _video_context->height};
		result.format = _video_context->pix_fmt;
		result.is_yuv = is_yuv_format(_video_context->pix_fmt);
	}

	return result;
}

double av_format_decoder::video_frame_rate() const
{
	if (!_format_context || _video_stream_index < 0) return 0;

	// The codec context often carries nothing, and a stream that declares no rate still has one that
	// can be inferred from its timestamps, which is what av_guess_frame_rate is for.
	const auto guessed = av_guess_frame_rate(_format_context.get(), _format_context->streams[_video_stream_index],
	                                         nullptr);

	return guessed.num > 0 && guessed.den > 0 ? av_q2d(guessed) : 0.0;
}

double av_format_decoder::video_average_frame_rate() const
{
	if (!_format_context || _video_stream_index < 0) return 0;

	const auto average = _format_context->streams[_video_stream_index]->avg_frame_rate;
	return average.num > 0 && average.den > 0 ? av_q2d(average) : 0.0;
}

// An empty, owning AVChannelLayout. The deleter uninitialises the layout (it can
// own a heap allocation for custom orders) before releasing it.
static channel_layout_ptr make_channel_layout()
{
	return {new AVChannelLayout{}, [](AVChannelLayout* layout)
	{
		av_channel_layout_uninit(layout);
		delete layout;
	}};
}

channel_layout_ptr av_get_def_channel_layout(const int num_channels)
{
	auto dst = make_channel_layout();
	av_channel_layout_default(dst.get(), num_channels);
	return dst;
}

// A frame holds the endpoint's own count of channels whatever its speaker mask names: WAVEFORMATEXTENSIBLE
// ignores speakers named past that count and leaves channels beyond the ones named unplaced. So the
// mask places the channels where it names as many speakers, its first ones where it names more, and
// the default layout places them where it names fewer. Audio mixed for the mask's count instead would
// fill more of the endpoint's buffer than it hands out.
channel_layout_ptr av_get_channel_layout(uint64_t mask, const int channels)
{
	while (mask && std::popcount(mask) > channels) mask &= ~std::bit_floor(mask);

	auto dst = make_channel_layout();

	if (mask == 0 || std::popcount(mask) != channels || av_channel_layout_from_mask(dst.get(), mask) < 0)
	{
		av_channel_layout_default(dst.get(), channels);
	}

	return dst;
}

audio_info_t av_audio_info(const platform::audio_output_format& format)
{
	audio_info_t result;
	result.sample_rate = format.sample_rate;

	switch (format.sample_format)
	{
	case platform::audio_sample_format::float32: result.sample_fmt = prop::audio_sample_t::signed_float; break;
	case platform::audio_sample_format::int16: result.sample_fmt = prop::audio_sample_t::signed_16bit; break;
	case platform::audio_sample_format::int32: result.sample_fmt = prop::audio_sample_t::signed_32bit; break;
	case platform::audio_sample_format::none: result.sample_fmt = prop::audio_sample_t::none; break;
	}

	result.channel_layout = av_get_channel_layout(format.channel_mask, static_cast<int>(format.channels));
	return result;
}

static channel_layout_ptr av_copy_to_ptr(const AVChannelLayout& src)
{
	auto dst = make_channel_layout();
	if (av_channel_layout_copy(dst.get(), &src) < 0) return {};
	return dst;
}

audio_info_t av_format_decoder::audio_info() const
{
	audio_info_t result;

	if (_audio_context)
	{
		result.channel_layout = av_copy_to_ptr(_audio_context->ch_layout);
		result.sample_rate = _audio_context->sample_rate;
		result.sample_fmt = to_sample_type(_audio_context->sample_fmt);
	}

	return result;
};

bool av_format_decoder::io_should_stop() const
{
	return platform::is_closing() || (_io_abandon && _io_abandon->is_cancelled());
}

av_format_decoder::stream_discard_scope::stream_discard_scope(AVStream* stream, const int discard) : _stream(stream)
{
	if (_stream)
	{
		_previous = _stream->discard;
		_stream->discard = static_cast<AVDiscard>(discard);
	}
}

av_format_decoder::stream_discard_scope::~stream_discard_scope()
{
	if (_stream) _stream->discard = static_cast<AVDiscard>(_previous);
}

// The audio walks read the whole stream. With the video track discarded beside them, MP4 and MOV
// skip every video byte rather than reading it only to throw it away.
av_format_decoder::stream_discard_scope av_format_decoder::discard_video_while_reading_audio() const
{
	auto* const stream = _format_context && _video_stream_index >= 0 ? _format_context->streams[_video_stream_index]
	                                                                 : nullptr;
	return {stream, AVDISCARD_ALL};
}

int av_format_decoder::read_io(void* opaque, uint8_t* buf, const int buf_size)
{
	core::assert_true(buf_size != 0);

	auto* const decoder = static_cast<av_format_decoder*>(opaque);
	if (decoder->io_should_stop()) return AVERROR_EXIT;

	const auto read = static_cast<int>(decoder->_file->read(buf, buf_size));
	if (read < 1) return AVERROR_EOF;
	return read;
}

// FFmpeg checks this between the steps of its own long loops - the stream probe above all - where a
// read callback alone would only stop it one buffer at a time.
int av_format_decoder::interrupt_io(void* opaque)
{
	return static_cast<const av_format_decoder*>(opaque)->io_should_stop() ? 1 : 0;
}

int64_t av_format_decoder::seek_io(void* opaque, const int64_t offset, const int whence)
{
	const auto* const h = static_cast<const av_format_decoder*>(opaque)->_file.get();
	int64_t result = 0;
	const auto seek_whence = whence & ~AVSEEK_FORCE;

	if (AVSEEK_SIZE == seek_whence)
	{
		result = static_cast<int64_t>(h->size());
	}
	else if (seek_whence == SEEK_SET)
	{
		result = static_cast<int64_t>(h->seek(offset, platform::file::whence::begin));
	}
	else if (seek_whence == SEEK_CUR)
	{
		result = static_cast<int64_t>(h->seek(offset, platform::file::whence::current));
	}
	else if (seek_whence == SEEK_END)
	{
		result = static_cast<int64_t>(h->seek(offset, platform::file::whence::end));
	}
	else
	{
		core::assert_true(false);
	}

	return result;
}

static int get_stream_type(const AVFormatContext* ctx, const int stream_num)
{
	if (stream_num >= 0 && stream_num < static_cast<int>(ctx->nb_streams))
	{
		const auto* const stream = ctx->streams[stream_num];

		if (stream && stream->codecpar)
		{
			return stream->codecpar->codec_type;
		}
	}

	return AVMEDIA_TYPE_UNKNOWN;
}

bool av_format_decoder::seek(const double wanted) const
{
	auto success = false;
	clear_sequential_frame_bracket();

	auto* const fc = _format_context.get();

	if (fc)
	{
		core::trace(std::format("av_format_decoder::seek {}", wanted));

		const auto to_ts = [](const double t)
		{
			return static_cast<int64_t>(t * AV_TIME_BASE);
		};

		// avformat_seek_file takes absolute container timestamps, but `wanted` is on the
		// presentation timeline, which starts at _time_origin. Files whose first PTS is not
		// zero - MPEG-TS especially - were therefore seeked short by their whole start offset.
		// The key frame may lie before the presentation's start: an edit-listed MP4 trimmed within a
		// group of pictures keeps the frames before its start, decoded from a key frame at a negative
		// time and hidden, and a window starting at the start would skip on to the next key frame.
		const auto target = to_ts(wanted) + _time_origin;
		const auto file_min = std::numeric_limits<int64_t>::min();
		const auto file_max = std::max(target, to_ts(_end_time) + _time_origin);

		// avformat_seek_file clears AVSEEK_FLAG_BACKWARD and derives the direction from the
		// window instead: it only searches backwards when the target sits nearer max_ts than
		// min_ts. A window centred on the target therefore always resolved to a forward seek,
		// landing on the key frame *after* the request and skipping up to a whole GOP. Asking
		// for a window that ends at the target is the only way to express "at or before".
		auto ret = avformat_seek_file(fc, -1, file_min, target, target, 0);

		if (ret < 0)
		{
			// No key frame at or before the target; take the first one that does exist rather
			// than leaving the demuxer where it was.
			ret = avformat_seek_file(fc, -1, file_min, target, file_max, 0);
		}

		_eof = ret == AVERROR_EOF;
		success = ret >= 0;

		if (_eof)
		{
			core::trace("av_format_decoder:seek end of stream");
		}

		if (success)
		{
			// Breaks MP3 seeking
			// avformat_flush(fc);
		}
	}
	return success;
}

void av_format_decoder::clear_sequential_frame_bracket() const
{
	_sequential_time = -1;
	_sequential_prev.reset();
	_sequential_next.reset();
}

bool av_format_decoder::scale_sequential_frame(core::surface_ptr& dest_surface, const sizei max_dim,
                                               const av_frame& frame) const
{
	if (!_scaler)
	{
		_scaler = std::make_unique<av_scaler>();
	}

	return _scaler->scale_frame(*frame.frm, dest_surface, max_dim, frame.time, frame.orientation,
	                            _video_stream_aspect_ratio);
}

av_packet_ptr av_format_decoder::read_packet() const
{
	auto* const fc = _format_context.get();

	if (!fc || _eof)
	{
		return {};
	}

	// Read straight into the wrapper's packet: demuxing into a second AVPacket and
	// moving the reference costs an alloc/free pair on the hottest playback path.
	auto result = std::make_shared<av_packet>();
	const auto ret = av_read_frame(fc, result->pkt);

	if (ret == AVERROR_EOF)
	{
		_eof = true;
		result->eof = true;
		core::trace("av_format_decoder:read_packet end of stream");
		return result;
	}

	if (ret != 0)
	{
		return {};
	}

	return result;
}

void av_format_decoder::extract_metadata(file_scan_result& sr, const bool with_tags) const
{
	const auto* const fc = _format_context.get();

	if (fc)
	{
		populate_properties(fc, sr, with_tags);
		const AVStream* audio_stream = nullptr;
		const AVStream* video_stream = nullptr;

		if (!sr.cover_art) sr.cover_art = load_cover_art(fc);

		for (int i = 0; i < static_cast<int>(fc->nb_streams); ++i)
		{
			const auto* const stream = fc->streams[i];

			if (stream)
			{
				const auto is_cover_art = (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;

				if (stream->codecpar)
				{
					const auto ct = stream->codecpar->codec_type;
					// An attached-picture (cover art) stream reports as AVMEDIA_TYPE_VIDEO but is a
					// still image, not a real video track. Never treat it as the video stream, or an
					// audio file with embedded cover art would report the image's dimensions/codec as
					// video properties. Cover art is extracted separately above.
					if (ct == AVMEDIA_TYPE_VIDEO && !is_cover_art && !video_stream) video_stream = stream;
					if (ct == AVMEDIA_TYPE_AUDIO && !audio_stream) audio_stream = stream;
				}
			}
		}

		if (audio_stream) populate_audio_properties(audio_stream, sr);
		if (video_stream) populate_video_properties(video_stream, sr);

		// DVCAM / DV-in-AVI files store their recording date/time inside the DV
		// frames rather than the container, so extract it from the first frame.
		if (video_stream && video_stream->codecpar && video_stream->codecpar->codec_id == AV_CODEC_ID_DVVIDEO)
		{
			const auto dv_date = read_dv_rec_datetime(_format_context.get(), video_stream->index);

			if (dv_date.is_valid())
			{
				// DV times are local wall-clock; store so created() round-trips it.
				sr.created_utc = platform::local_to_utc(dv_date);
			}
		}

		const auto bit_rate = fc->bit_rate;

		if (bit_rate > 0)
		{
			sr.bitrate = core::cache(prop::format_bit_rate(bit_rate));
		}

		if (fc->duration != AV_NOPTS_VALUE)
		{
			sr.duration = core::round(calc_duration(fc->duration, AV_NOPTS_VALUE));
		}

		// _orientation is only established by init_streams, and a decoded frame may then correct it.
		// Until then it holds its default, which means "not yet known" rather than "upright", so
		// letting it through erased the container rotation populate_video_properties had just read
		// from the display matrix. Every scan that does not decode a frame - indexing, and the
		// rescan that follows a rating, label or tag write - therefore recorded a rotated video as
		// upright, and the item's tile flipped from portrait to landscape after the first write (#252).
		if (_video_context)
		{
			sr.orientation = calc_orientation();
		}
	}

	if (is_rendered_audio_stream(_file))
	{
		const auto native = info();
		sr.audio_codec = native.audio_codec;
		sr.bitrate = {};
		if (with_tags)
		{
			for (const auto& block : native.metadata)
			{
				if (block.standard == metadata_standard::ffmpeg || block.standard == metadata_standard::media)
					sr.ffmpeg_metadata.insert(sr.ffmpeg_metadata.end(), block.values.begin(), block.values.end());
			}
		}
	}
}

int64_t av_format_decoder::bitrate() const
{
	const auto* const fc = _format_context.get();

	if (fc)
	{
		return fc->bit_rate;
	}

	return 0;
}

void av_format_decoder::format_close::operator()(AVFormatContext* fc) const noexcept
{
	// The I/O context is the decoder's own (open), which avformat_close_input leaves alone, and freeing it does not
	// release its read buffer: both go here, or every file opened leaks its 256K buffer.
	auto* pb = fc->pb;
	avformat_close_input(&fc);

	if (pb)
	{
		av_freep(&pb->buffer);
		avio_context_free(&pb);
	}
}

void av_format_decoder::codec_free::operator()(AVCodecContext* c) const noexcept
{
	avcodec_free_context(&c);
}

void av_format_decoder::buffer_unref::operator()(AVBufferRef* b) const noexcept
{
	av_buffer_unref(&b);
}

void av_format_decoder::close()
{
	// The codec contexts are about to be freed, so there is nothing to gain from
	// draining them first - and draining a hardware decoder is far from free.
	_video_context.reset();
	_audio_context.reset();
	_subtitle_context.reset();
	_subtitle_stream_index = -1;
	_subtitle_base = {};
	_subtitle_script = {};
	_subtitle_canvas = {};
	_subtitle_forced = false;
	_hw_device_ctx.reset();

	// Release this decoder's hold on the hardware-decode crash guard. Clearing on the
	// 1->0 transition marks a clean end to HW decode so a later unrelated crash is not
	// misattributed to video decoding.
	if (_hw_decode_guard_held)
	{
		_hw_decode_guard_held = false;
		if (g_hw_decode_sessions.fetch_sub(1) == 1)
		{
			platform::set_crash_guard(platform::crash_guard::hw_video_decode, false);
		}
	}

	_pts_vid.clear();
	_pts_aud.clear();
	clear_sequential_frame_bracket();
	_field_history.reset();
	_field_history_gen = -1;

	// Taken from the member first, so the I/O callbacks the close may still call find no file open.
	_format_context.reset();

	_scaler.reset();
	_file.reset();
	_media_scan.reset();
	_path.clear();
	_eof = false;
	_has_video = false;
	_has_audio = false;
	_has_multiple_audio_streams = false;
	_video_stream_index = -1;
	_audio_stream_index = -1;
	_bitrate = 0;
	_streams.clear();
	_cover_art.reset();
	_start_time = 0;
	_end_time = 0;
	_orientation = core::orientation::top_left;
	_video_base = {};
	_audio_base = {};
	_video_stream_aspect_ratio = {};
	_video_start_time = 0;
	_audio_start_time = 0;
	_time_origin = 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Subtitles: one of the file's own streams, decoded as its packets are read, or a sidecar, decoded whole.

// The script a decoder's text is styled by: FFmpeg gives every text subtitle decoder an ASS header, so SRT and
// WebVTT read through the same styles as ASS.
static subtitle_script script_of(const AVCodecContext* const c)
{
	if (c && c->subtitle_header && c->subtitle_header_size > 0)
	{
		return parse_ass_header(
			{reinterpret_cast<const char*>(c->subtitle_header), static_cast<size_t>(c->subtitle_header_size)});
	}

	return {};
}

static AVCodecContext* open_subtitle_decoder(const AVStream* const stream)
{
	if (!stream || !stream->codecpar || stream->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE) return nullptr;

	const auto* const codec = avcodec_find_decoder(stream->codecpar->codec_id);
	if (!codec) return nullptr;

	auto* c = avcodec_alloc_context3(codec);
	if (!c) return nullptr;

	if (avcodec_parameters_to_context(c, stream->codecpar) < 0)
	{
		avcodec_free_context(&c);
		return nullptr;
	}

	c->pkt_timebase = stream->time_base;
	// Older subtitle files are often in a legacy code page, which FFmpeg would refuse whole as invalid UTF-8.
	// Its text is taken as it is and converted after decoding, by subtitle_text_as_utf8.
	c->sub_charenc_mode = FF_SUB_CHARENC_MODE_IGNORE;

	if (avcodec_open2(c, codec, nullptr) != 0)
	{
		avcodec_free_context(&c);
		return nullptr;
	}

	return c;
}

static bool is_valid_utf8(const std::string_view s)
{
	for (size_t i = 0; i < s.size();)
	{
		const auto c = static_cast<uint8_t>(s[i]);
		const auto length = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
		if (length == 0 || (length > 1 && c < 0xC2) || i + length > s.size()) return false;

		for (auto k = 1; k < length; ++k)
		{
			if ((static_cast<uint8_t>(s[i + k]) & 0xC0) != 0x80) return false;
		}

		i += length;
	}

	return true;
}

std::string subtitle_text_as_utf8(const std::string_view bytes)
{
	const auto has_bom = bytes.starts_with("\xEF\xBB\xBF") || bytes.starts_with("\xFF\xFE") ||
	                     bytes.starts_with("\xFE\xFF");
	if (has_bom || is_valid_utf8(bytes)) return std::string(bytes);

	// Windows-1252's 0x80-0x9F; the rest of its upper half is Latin-1.
	static constexpr char16_t high[32] = {
		// clang-format off
		0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D,
		0x017D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A,
		0x0153, 0x9D, 0x017E, 0x0178,
		// clang-format on
	};

	std::string result;
	result.reserve(bytes.size() + bytes.size() / 8);

	for (const auto ch : bytes)
	{
		const auto c = static_cast<uint8_t>(ch);
		const char32_t cp = c < 0x80 ? c : c < 0xA0 ? high[c - 0x80] : c;
		core::char32_to_utf8(std::back_inserter(result), static_cast<uint32_t>(cp));
	}

	return result;
}

// One decoded subtitle as events: text with the styles its script names, or pictures with their palettes.
// Times are seconds from `origin`, in AV_TIME_BASE units, as the presentation's are. An event with neither
// text nor pictures marks the moment an image subtitle is cleared.
static std::vector<subtitle_event> to_subtitle_events(const AVSubtitle& sub, const int64_t packet_pts,
                                                      const double packet_duration, const int64_t origin,
                                                      const subtitle_script& script, const sizei canvas,
                                                      const bool forced_stream, const int gen)
{
	std::vector<subtitle_event> result;
	const auto pts = sub.pts != AV_NOPTS_VALUE ? sub.pts : packet_pts;
	if (pts == AV_NOPTS_VALUE) return result;

	const auto base = static_cast<double>(pts - origin) / AV_TIME_BASE;
	const auto start = base + sub.start_display_time / 1000.0;
	auto end = sub.end_display_time != 0 && sub.end_display_time != UINT32_MAX ? base + sub.end_display_time / 1000.0
	                                                                           : 0.0;
	if (end <= start && packet_duration > 0) end = base + packet_duration;

	if (sub.num_rects == 0)
	{
		subtitle_event clear;
		clear.start = start;
		clear.end = start;
		clear.gen = gen;
		result.push_back(std::move(clear));
		return result;
	}

	subtitle_event pictures;

	for (unsigned i = 0; i < sub.num_rects; ++i)
	{
		const auto* const rect = sub.rects[i];
		if (!rect) continue;

		const auto forced = forced_stream || (rect->flags & AV_SUBTITLE_FLAG_FORCED) != 0;

		if (rect->type == SUBTITLE_BITMAP && rect->w > 0 && rect->h > 0 && rect->w <= 8192 && rect->h <= 8192 &&
		    rect->data[0] && rect->data[1] && rect->linesize[0] >= rect->w)
		{
			subtitle_image image;
			image.rect = recti(rect->x, rect->y, rect->x + rect->w, rect->y + rect->h);
			image.indices.resize(static_cast<size_t>(rect->w) * rect->h);

			for (auto y = 0; y < rect->h; ++y)
			{
				std::memcpy(image.indices.data() + static_cast<size_t>(y) * rect->w,
				            rect->data[0] + static_cast<ptrdiff_t>(y) * rect->linesize[0], rect->w);
			}

			const auto* const palette = reinterpret_cast<const uint32_t*>(rect->data[1]);
			image.palette.assign(palette, palette + std::clamp(rect->nb_colors, 0, 256));
			pictures.images.push_back(std::move(image));
			pictures.forced = pictures.forced || forced;
		}
		else if ((rect->type == SUBTITLE_ASS && rect->ass) || (rect->type == SUBTITLE_TEXT && rect->text))
		{
			subtitle_text text;

			if (rect->type == SUBTITLE_ASS)
			{
				const auto fields = split_ass_event(rect->ass);
				text = parse_ass_dialogue(fields.text, script.style(fields.style));
				// An event's own margins replace its style's when it states them.
				if (fields.margin_l > 0) text.margin_l = fields.margin_l;
				if (fields.margin_r > 0) text.margin_r = fields.margin_r;
				if (fields.margin_v > 0) text.margin_v = fields.margin_v;
			}
			else
			{
				text = parse_ass_dialogue({}, script.style({}));
				render::text_run run;
				run.text = rect->text;
				text.runs.push_back(std::move(run));
			}

			for (auto& run : text.runs) run.text = subtitle_text_as_utf8(run.text);
			if (text.runs.empty()) continue;

			subtitle_event e;
			e.start = start;
			e.end = end > start ? end : start + 5.0;
			e.gen = gen;
			e.forced = forced;
			e.text = std::move(text);
			result.push_back(std::move(e));
		}
	}

	if (!pictures.images.empty())
	{
		// A picture stays until the stream clears it, when it does not say for how long.
		pictures.start = start;
		pictures.end = end > start ? end : start + 3600.0;
		pictures.gen = gen;
		pictures.canvas = canvas;
		result.push_back(std::move(pictures));
	}

	return result;
}

bool av_format_decoder::open_subtitle_stream(const int stream_index)
{
	_subtitle_context.reset();
	_subtitle_stream_index = -1;

	auto* const fc = _format_context.get();
	if (!fc || stream_index < 0 || stream_index >= static_cast<int>(fc->nb_streams)) return false;

	auto* const stream = fc->streams[stream_index];
	_subtitle_context.reset(open_subtitle_decoder(stream));
	if (!_subtitle_context) return false;

	_subtitle_stream_index = stream_index;
	_subtitle_base = {stream->time_base.num, stream->time_base.den};
	_subtitle_script = script_of(_subtitle_context.get());
	_subtitle_canvas = {_subtitle_context->width, _subtitle_context->height};
	_subtitle_forced = (stream->disposition & AV_DISPOSITION_FORCED) != 0;
	stream->discard = AVDISCARD_DEFAULT;

	for (auto& st : _streams)
	{
		if (st.index == stream_index) st.is_playing = true;
	}

	return true;
}

std::vector<subtitle_event> av_format_decoder::decode_subtitle(const av_packet_ptr& packet, const int gen)
{
	if (!_subtitle_context || !packet || !packet->pkt || packet->pkt->stream_index != _subtitle_stream_index) return {};

	AVSubtitle sub{};
	auto got = 0;
	if (avcodec_decode_subtitle2(_subtitle_context.get(), &sub, &got, packet->pkt) < 0 || !got) return {};

	// A picture stream's canvas is often unknown as it opens - PGS states it in each picture, which Matroska does
	// not record - so it is taken from the decoder as each picture decodes.
	if (_subtitle_context->width > 0 && _subtitle_context->height > 0)
	{
		_subtitle_canvas = {_subtitle_context->width, _subtitle_context->height};
	}

	const AVRational time_base{_subtitle_base.num, _subtitle_base.den};
	const auto pts = packet->pkt->pts != AV_NOPTS_VALUE && time_base.den != 0
	                     ? av_rescale_q(packet->pkt->pts, time_base, AV_TIME_BASE_Q)
	                     : AV_NOPTS_VALUE;
	const auto duration = packet->pkt->duration > 0 && time_base.den != 0 ? packet->pkt->duration * av_q2d(time_base)
	                                                                      : 0.0;

	auto result = to_subtitle_events(sub, pts, duration, _time_origin, _subtitle_script, _subtitle_canvas,
	                                 _subtitle_forced, gen);
	avsubtitle_free(&sub);
	return result;
}

void av_format_decoder::flush_subtitles()
{
	if (_subtitle_context) avcodec_flush_buffers(_subtitle_context.get());
}

subtitle_file decode_subtitle_file(const core::file_path path)
{
	subtitle_file result;

	// A sidecar holds a film's subtitles at most; a Blu-ray's PGS for one runs to a few tens of megabytes.
	constexpr int64_t max_bytes = 128ll * 1024 * 1024;
	const auto file = open_file(path, platform::file_open_mode::read);
	if (!file || file->size() == 0 || file->size() > max_bytes) return result;

	AVFormatContext* fc = nullptr;
	const auto url = path.str();

	if (avformat_open_input(&fc, url.c_str(), nullptr, nullptr) < 0) return result;

	const core::scope_exit close_input([&fc] { avformat_close_input(&fc); });

	if (avformat_find_stream_info(fc, nullptr) < 0) return result;

	const auto index = av_find_best_stream(fc, AVMEDIA_TYPE_SUBTITLE, -1, -1, nullptr, 0);
	if (index < 0) return result;

	auto* context = open_subtitle_decoder(fc->streams[index]);
	if (!context) return result;

	const core::scope_exit free_context([&context] { avcodec_free_context(&context); });

	result.script = script_of(context);
	sizei canvas{context->width, context->height};

	const auto* const stream = fc->streams[index];
	const auto forced = (stream->disposition & AV_DISPOSITION_FORCED) != 0;
	auto* packet = av_packet_alloc();
	const core::scope_exit free_packet([&packet] { av_packet_free(&packet); });

	// Enough for any film's dialogue; a file claiming more is not one.
	constexpr size_t max_events = 100000;

	while (packet && av_read_frame(fc, packet) >= 0 && result.events.size() < max_events)
	{
		if (packet->stream_index == index)
		{
			AVSubtitle sub{};
			auto got = 0;

			if (avcodec_decode_subtitle2(context, &sub, &got, packet) >= 0 && got)
			{
				// As in a stream, a picture's canvas can be stated only as it decodes.
				if (context->width > 0 && context->height > 0) canvas = {context->width, context->height};

				const auto pts = packet->pts != AV_NOPTS_VALUE
				                     ? av_rescale_q(packet->pts, stream->time_base, AV_TIME_BASE_Q)
				                     : AV_NOPTS_VALUE;
				const auto duration = packet->duration > 0 ? packet->duration * av_q2d(stream->time_base) : 0.0;

				for (auto& e : to_subtitle_events(sub, pts, duration, 0, result.script, canvas, forced, 0))
				{
					result.events.emplace_back(std::move(e));
				}

				avsubtitle_free(&sub);
			}
		}

		av_packet_unref(packet);
	}

	end_replaced_pictures(result.events);
	result.canvas = canvas;
	return result;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////

std::unique_ptr<audio_resampler> av_format_decoder::make_audio_resampler() const
{
	return std::make_unique<audio_resampler>(audio_info());
}

// True when the container header alone already named every playable stream and sized every picture,
// so the demuxer has a real header rather than a raw or transport stream that must be discovered by
// reading it. Only video and audio are judged: MOV and MP4 timecode (tmcd) and Apple metadata (mebx)
// tracks legitimately reach the app with no codec id at all, and camera and phone footage almost
// always carries one, so counting them as an incomplete header disqualified most real video.
static bool has_header_codec_parameters(const AVFormatContext* fc)
{
	if (!fc || fc->nb_streams == 0) return false;
	if (fc->ctx_flags & AVFMTCTX_NOHEADER) return false;

	auto described_streams = 0;

	for (unsigned i = 0; i < fc->nb_streams; ++i)
	{
		const auto* const stream = fc->streams[i];
		if (!stream) return false;

		const auto* const codec = stream->codecpar;
		if (!codec) return false;

		if (codec->codec_type == AVMEDIA_TYPE_VIDEO)
		{
			if (codec->codec_id == AV_CODEC_ID_NONE || codec->width <= 0 || codec->height <= 0) return false;
			++described_streams;
		}
		else if (codec->codec_type == AVMEDIA_TYPE_AUDIO)
		{
			if (codec->codec_id == AV_CODEC_ID_NONE || codec->sample_rate <= 0 || codec->ch_layout.nb_channels <= 0)
			{
				return false;
			}

			++described_streams;
		}
	}

	return described_streams > 0;
}

// True when probing found at least one stream the app could actually show, play or list. FFmpeg
// falls back to matching a demuxer on the file extension alone, so any file carrying a media
// extension - a TypeScript index.ts picked up by the MPEG-TS demuxer, say - opens cleanly and then
// describes nothing. Judged after avformat_find_stream_info, when a raw or transport stream that
// had to be discovered by reading has had its chance to name its streams.
static bool has_presentable_stream(const AVFormatContext* fc)
{
	if (!fc) return false;

	for (unsigned i = 0; i < fc->nb_streams; ++i)
	{
		const auto* const stream = fc->streams[i];
		if (!stream) continue;

		const auto* const codec = stream->codecpar;
		if (!codec || codec->codec_id == AV_CODEC_ID_NONE) continue;

		switch (codec->codec_type)
		{
		case AVMEDIA_TYPE_VIDEO:
			if (codec->width > 0 && codec->height > 0) return true;
			break;
		case AVMEDIA_TYPE_AUDIO:
			if (codec->sample_rate > 0 && codec->ch_layout.nb_channels > 0) return true;
			break;
		case AVMEDIA_TYPE_SUBTITLE: return true;
		default: break;
		}
	}

	return false;
}

bool av_format_decoder::open(const core::file_path path, const media_intent intent)
{
	const auto file = open_file(path, platform::file_open_mode::read);

	if (!file)
	{
		return false;
	}

	core::trace(std::format("av_format_decoder::open {}", path.name()));

	return open(file, path, intent);
}

bool av_format_decoder::open(const platform::file_ptr& file, const core::file_path path, const media_intent intent)
{
	close();

	if (!is_rendered_audio_stream(file) && is_tracker_extension(path.extension()))
	{
		return open(open_rendered_audio_stream(std::make_shared<tracker_tune_render>(path, file)), path, intent);
	}

	// The AVIOContext assumes the stream starts at zero, and a handed-over handle has already been
	// read - by the write that produced it, or by the scan that inspected it.
	file->seek(0, platform::file::whence::begin);

	// An extension shared with a text format is settled by the header before ffmpeg probes it, so a
	// TypeScript .ts is refused outright rather than part-opening as a stream with nothing in it.
	if (!is_rendered_audio_stream(file) && files::has_media_header_rule(path.extension()))
	{
		uint8_t header[files::media_header_probe_bytes];
		const auto header_read = file->read(header, sizeof(header));
		file->seek(0, platform::file::whence::begin);

		if (!files::media_header_matches(path.extension(), {header, static_cast<size_t>(header_read)}))
		{
			core::trace(std::format("av_format_decoder::open header mismatch {}", path.name()));
			return false;
		}
	}

	// Played media is described by libfiles' reading of the container; FFmpeg only decodes it. Read
	// first, since FFmpeg's I/O reads the handle from where it stands, and scan_media_file leaves it at 0.
	// A native tune's WAV is made as it is read; its render describes the original tune.
	if (intent == media_intent::playback && !is_rendered_audio_stream(file))
	{
		_media_scan = scan_media_file(file, libfiles::scan_intent::inspect, false).scan;
		if (_media_scan && !_media_scan->success) _media_scan.reset();
	}

	static constexpr int io_buffer_size = core::two_fifty_six_k;
	auto* io_buffer = static_cast<uint8_t*>(av_mallocz(io_buffer_size + 16));
	auto* fc = io_buffer ? avformat_alloc_context() : nullptr;

	// The I/O callbacks reach the file through the decoder, so they can also see whether to stop.
	_file = file;
	auto* pb = fc ? avio_alloc_context(io_buffer, io_buffer_size, 0, this, read_io, nullptr, seek_io) : nullptr;

	if (!pb)
	{
		// close() frees fc->pb itself, which is correct only while fc->pb is the context allocated
		// here. Handing avformat_open_input a null pb would let FFmpeg open the file and own the
		// AVIOContext, and the teardown would then free it twice.
		if (fc) avformat_free_context(fc);
		av_freep(&io_buffer);
		_file.reset();
		core::log(__FUNCTION__, "could not allocate the format context");
		return false;
	}

	fc->pb = pb;
	fc->flags |= AVFMT_FLAG_GENPTS;
	fc->interrupt_callback = {interrupt_io, this};

	AVDictionary* opts = nullptr;
	av_dict_set_int(&opts, "export_xmp", 1, 0);

	// Native music is rendered as it is read. Small packets keep channel controls close to what is heard.
	if (is_rendered_audio_stream(file)) av_dict_set_int(&opts, "max_size", rendered_audio_packet_bytes, 0);

	if (avformat_open_input(&fc, platform::utf8_to_a(path.str()).c_str(), nullptr, &opts) != 0)
	{
		// avformat_open_input frees fc on failure and sets it to NULL,
		// but pb and its buffer are not freed. We saved pb above.
		av_dict_free(&opts);
		av_freep(&pb->buffer);
		avio_context_free(&pb);
		_file.reset();
		return false;
	}

	av_dict_free(&opts);

	_format_context.reset(fc);
	_path = path;

	// avformat_find_stream_info keeps entropy-decoding H.264 until it has guessed the reorder delay -
	// 7 frames, up to 20 - and nothing a metadata scan reports uses that answer. Two separate bounds
	// hold it back, both applied AFTER open_input so container metadata is already gathered and
	// demuxers that consume probesize in their own header read (mpeg-ts) are untouched.
	const auto opts_stream_count = fc->nb_streams;
	AVDictionary** stream_opts = alloc_stream_probe_options(fc);

	if (intent == media_intent::metadata)
	{
		// The probe decoder is the only entropy decoding a metadata scan performs - and FFmpeg probes
		// only the files libfiles could not describe whole - and H.264 is the one codec the probe keeps
		// decoding after the stream is already characterised. AVDISCARD_NONKEY (the option value "nokey";
		// a value FFmpeg cannot parse fails the probe decoder's open) decodes only the key
		// frames, which is where FFmpeg's H.264 decoder applies the SPS, so width, height, pixel format
		// and frame rate still land; discarding every frame would leave the pixel format unknown. This
		// bounds decoding, not reading, so unlike the read bound below it needs no guarantee about the
		// header - a stream the demuxer has to discover is still discovered. find_stream_info takes one
		// dictionary per stream and hands it to that stream's probe decoder at avcodec_open2.
		if (stream_opts)
		{
			for (unsigned i = 0; i < opts_stream_count; ++i)
			{
				const auto* const stream = fc->streams[i];

				if (stream && stream->codecpar && stream->codecpar->codec_id == AV_CODEC_ID_H264)
				{
					av_dict_set(&stream_opts[i], "skip_frame", "nokey", 0);
				}
			}
		}

		// The read bound is the narrower of the two: it truncates the probe, so it is only safe for a
		// container that already named its streams. Anything that must be discovered by reading still
		// gets the full probe. Probe cost is roughly linear in bytes read, so probesize is the budget.
		if (has_header_codec_parameters(fc))
		{
			fc->probesize = core::two_fifty_six_k * 2;
			fc->max_analyze_duration = AV_TIME_BASE;
		}
	}

	avformat_find_stream_info(fc, stream_opts);

	free_stream_probe_options(&stream_opts, opts_stream_count);

	if (!has_presentable_stream(fc))
	{
		core::log(__FUNCTION__, std::format("no media stream in {}", path.name()));
		close();
		return false;
	}

	// Read the bit rate only after probing: many containers (and every stream that
	// needs its rate estimating) report 0 until avformat_find_stream_info has run.
	_bitrate = fc->bit_rate;
	if (!_cover_art) _cover_art = load_cover_art(fc);

	auto audio_stream_count = 0;

	for (int i = 0; i < static_cast<int>(fc->nb_streams); ++i)
	{
		const auto* const stream = fc->streams[i];

		if (stream)
		{
			const AVDictionaryEntry* tag = nullptr;
			av_stream_info s;
			s.index = i;

			auto* const codec = stream->codecpar;

			while (stream->metadata && (tag = av_dict_get(stream->metadata, "", tag, AV_DICT_IGNORE_SUFFIX)))
			{
				if (is_key(tag->key, "title")) s.title = core::utf8_cast(tag->value);
				if (is_key(tag->key, "codec")) s.codec = core::utf8_cast(tag->value);
				if (is_key(tag->key, "FourCC")) s.fourcc = core::utf8_cast(tag->value);
				if (is_key(tag->key, "language")) s.language = core::utf8_cast(tag->value);
				s.metadata.emplace_back(tag->key, core::utf8_cast(tag->value));
			}

			s.is_commentary = (stream->disposition & AV_DISPOSITION_COMMENT) != 0;
			s.is_audio_description = (stream->disposition & AV_DISPOSITION_VISUAL_IMPAIRED) != 0;
			s.is_forced = (stream->disposition & AV_DISPOSITION_FORCED) != 0;
			s.rotation = core::round(get_display_turn(stream).rotation);

			if (codec)
			{
				if (s.fourcc.empty() && stream->codecpar->codec_tag)
				{
					char name[AV_FOURCC_MAX_STRING_SIZE];
					s.fourcc = core::utf8_cast(av_fourcc_make_string(name, stream->codecpar->codec_tag));
				}

				if (codec->codec_type == AVMEDIA_TYPE_VIDEO)
				{
					s.pixel_format = std::string(own_pixel_format(codec->format).sv());

					if (const auto* const profile = avcodec_profile_name(codec->codec_id, codec->profile))
					{
						s.profile = core::utf8_cast(profile);
					}

					if (const auto* const desc = codec->format == AV_PIX_FMT_NONE
					                                 ? nullptr
					                                 : av_pix_fmt_desc_get(static_cast<AVPixelFormat>(codec->format)))
					{
						s.bit_depth = desc->comp[0].depth;
						// RGB and grey, which no matrix converts.
						if ((desc->flags & AV_PIX_FMT_FLAG_RGB) != 0 || desc->nb_components < 3)
							s.color_matrix = AVCOL_SPC_RGB;
					}

					if (codec->color_trc == AVCOL_TRC_SMPTE2084) s.hdr_transfer = "PQ";
					else if (codec->color_trc == AVCOL_TRC_ARIB_STD_B67) s.hdr_transfer = "HLG";

					s.color_primaries = codec->color_primaries;
					s.color_transfer = codec->color_trc;
					if (s.color_matrix != AVCOL_SPC_RGB) s.color_matrix = codec->color_space;
					if (codec->color_range != AVCOL_RANGE_UNSPECIFIED)
						s.full_range = codec->color_range == AVCOL_RANGE_JPEG;
					s.coded_size = {codec->width, codec->height};

					// The order a field is shown in, not coded in.
					switch (codec->field_order)
					{
					case AV_FIELD_PROGRESSIVE: s.scan = av_scan::progressive; break;
					case AV_FIELD_TT:
					case AV_FIELD_BT: s.scan = av_scan::top_field_first; break;
					case AV_FIELD_BB:
					case AV_FIELD_TB: s.scan = av_scan::bottom_field_first; break;
					case AV_FIELD_UNKNOWN:
					default: break;
					}
				}

				if (codec->codec_type == AVMEDIA_TYPE_AUDIO)
				{
					s.audio_sample_rate = codec->sample_rate;
					s.audio_channels = codec->ch_layout.nb_channels;
					s.audio_sample_type = coded_sample_type(codec);
				}
				const auto codec_name = std::string(core::utf8_cast(avcodec_get_name(codec->codec_id)));
				if (s.codec.empty()) s.codec = std::string(short_codec_name(codec).sv());
				s.metadata.emplace_back("codec"_c, codec_name);

				if (codec->codec_tag)
				{
					char name[AV_FOURCC_MAX_STRING_SIZE];
					s.metadata.emplace_back("fourcc"_c, std::string(core::utf8_cast(
															av_fourcc_make_string(name, codec->codec_tag))));
				}

				switch (codec->codec_type)
				{
				case AVMEDIA_TYPE_SUBTITLE: s.type = av_stream_type::subtitle; break;
				case AVMEDIA_TYPE_VIDEO: s.type = av_stream_type::video; break;
				case AVMEDIA_TYPE_AUDIO:
					s.type = av_stream_type::audio;
					audio_stream_count += 1;
					break;
				case AVMEDIA_TYPE_UNKNOWN:
				case AVMEDIA_TYPE_DATA:
				case AVMEDIA_TYPE_ATTACHMENT:
				case AVMEDIA_TYPE_NB:
				default: s.type = av_stream_type::data; break;
				}
			}

			_streams.emplace_back(s);
		}
	}

	_has_multiple_audio_streams = audio_stream_count > 1;

	return true;
}

static AVPixelFormat get_hw_format(AVCodecContext* /*ctx*/, const AVPixelFormat* pix_fmts)
{
	const auto wanted = av_platform_hw_decode_target().pix_fmt;
	const AVPixelFormat* p = pix_fmts;

	for (; *p != AV_PIX_FMT_NONE; p++)
	{
		if (*p == wanted) return *p;
	}

	// FFmpeg asks again without the hardware format when the driver refuses the stream at
	// initialisation, and lists a software format last whenever one exists. Answering NONE gave up
	// on a stream the decoder could still decode, and the picture simply never arrived.
	const auto software = p > pix_fmts ? *(p - 1) : AV_PIX_FMT_NONE;
	const auto* const desc = av_pix_fmt_desc_get(software);

	if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL))
	{
		core::log(__FUNCTION__, std::format("hardware decode refused - decoding {} in software", desc->name));
		return software;
	}

	core::log(__FUNCTION__, "Failed to get hardware surface format");
	return AV_PIX_FMT_NONE;
}

static const AVCodecHWConfig* find_hw_config(const AVCodec* codec, const av_hw_decode_target& target)
{
	// Advertised configs are not ordered, and a non-matching one must not end the search.
	for (int i = 0;; i++)
	{
		const auto* const config = avcodec_get_hw_config(codec, i);
		if (!config) return nullptr;

		if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && config->pix_fmt == target.pix_fmt &&
		    static_cast<int>(config->device_type) == target.device_type)
		{
			return config;
		}
	}
}

// One decode device for the process. A device per video cost its creation on every open, and where the
// device is not the renderer's own the cross-device handoff is keyed on it, so each clip also rebuilt the
// shared texture chain. FFmpeg serialises decoders on the device's own lock, and only the playing session
// decodes in hardware. A device the driver has removed is replaced rather than handed out. The platform
// makes it the render device where it can, else a device on the renderer's GPU, which is what lets the
// pictures reach the renderer at all. It lives for the process: nothing else releases a GPU device at exit,
// and the system reclaims it.
static AVBufferRef* acquire_hw_decode_device(const int device_type)
{
	static mutex mutex;
	static AVBufferRef* shared = nullptr;

	core::exclusive_lock lock(mutex);

	if (shared && !av_platform_hw_device_usable(shared))
	{
		core::log(__FUNCTION__, "hardware decode device was removed - creating another");
		av_buffer_unref(&shared);
	}

	if (!shared) shared = av_platform_create_hw_device(device_type);
	if (!shared) return nullptr;

	return av_buffer_ref(shared);
}

struct hw_decode_choice
{
	const AVCodec* codec = nullptr;
	AVBufferRef* device = nullptr;
};

// Settled before the codec context exists, because the decoder itself can differ: FFmpeg's own AV1
// decoder only drives a hardware accelerator, while software AV1 is libdav1d, which has none.
static hw_decode_choice choose_hw_decode(const AVCodecParameters* par, const AVCodec* software_codec)
{
	const auto target = av_platform_hw_decode_target();
	if (!par || !target.is_available()) return {};

	const auto format = static_cast<AVPixelFormat>(par->format);
	if (!av_hw_decode_eligible(par->codec_id, format)) return {};

	const auto* const codec = par->codec_id == AV_CODEC_ID_AV1 ? avcodec_find_decoder_by_name("av1") : software_codec;
	if (!codec || !find_hw_config(codec, target)) return {};

	auto* device = acquire_hw_decode_device(target.device_type);
	if (!device) return {};

	const auto* const desc = av_pix_fmt_desc_get(format);
	const auto bit_depth = desc ? desc->comp[0].depth : 8;

	if (!av_platform_hw_decode_supported(device, par->codec_id, bit_depth, par->width, par->height))
	{
		core::log(__FUNCTION__, std::format("no {} {}-bit hardware decoder at {} x {} - decoding in software",
		                                    avcodec_get_name(par->codec_id), bit_depth, par->width, par->height));
		av_buffer_unref(&device);
		return {};
	}

	return {codec, device};
}

// One decoded picture in the stream's own format, which is what a frame-threading decoder holds per
// thread.
static size_t decoded_frame_bytes(const AVCodecParameters* par)
{
	if (!par || par->width <= 0 || par->height <= 0) return 0;

	const auto format = static_cast<AVPixelFormat>(par->format);
	const auto bytes = format == AV_PIX_FMT_NONE ? 0 : av_image_get_buffer_size(format, par->width, par->height, 1);
	if (bytes > 0) return static_cast<size_t>(bytes);

	return static_cast<size_t>(par->width) * static_cast<size_t>(par->height) * 3 / 2;
}

// Surfaces this app checks out of the pool beyond the read-ahead queue: the frame on screen, the
// two update_for_present holds while it settles onto a sought position, and one for a frame the
// decoder emits after the queue has stopped asking for more.
static constexpr size_t hw_frames_held_outside_queue = 4;

// What one hardware surface costs in the decoder's pool. Deliberately computed from the coded
// size rather than the aligned one the pool actually rounds up to: under-reading the cost buys one
// more surface, and an over-read would buy one fewer than the queue is about to hold.
static size_t hw_surface_bytes(const AVCodecParameters* par)
{
	if (!par || par->width <= 0 || par->height <= 0) return 0;

	const auto* const desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(par->format));
	const size_t bytes_per_sample = desc && desc->comp[0].depth > 8 ? 2 : 1;

	// NV12, or P010 when the stream is deeper than 8 bits: one full luma plane and a half-height
	// interleaved chroma plane.
	return static_cast<size_t>(par->width) * static_cast<size_t>(par->height) * 3 * bytes_per_sample / 2;
}

void av_format_decoder::init_streams(int video_track, int audio_track, const bool can_use_hw, const bool video_only,
                                     const bool can_use_threads)
{
	auto* const fc = _format_context.get();

#ifdef _DEBUG
#endif

	const AVStream* video_stream = nullptr;
	const AVStream* audio_stream = nullptr;

	// validate stream selection
	if (get_stream_type(fc, video_track) != AVMEDIA_TYPE_VIDEO) video_track = -1;
	if (get_stream_type(fc, audio_track) != AVMEDIA_TYPE_AUDIO) audio_track = -1;

	const AVCodec* video_codec = nullptr;
	auto video_stream_index = av_find_best_stream(fc, AVMEDIA_TYPE_VIDEO, video_track, -1, &video_codec, 0);

	// A picture attached beside the sound is shown only when it can be the cover - the front cover before any
	// other - so a file whose only picture is a drawing of its waveform shows its sound alone.
	if (video_stream_index >= 0 && video_track < 0 &&
	    (fc->streams[video_stream_index]->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0)
	{
		const auto art = cover_art_streams(fc);
		video_stream_index = art.empty() ? -1 : art.front()->index;
		video_codec = art.empty() ? nullptr : avcodec_find_decoder(art.front()->codecpar->codec_id);
	}

	if (video_stream_index >= 0)
	{
		video_stream = fc->streams[video_stream_index];

		// Same ceiling av_decode_still applies, for the same reason: a container is free to declare
		// an implausible frame size, and the index walk opens every av file it finds. Refused before
		// anything is allocated for it, including the hardware device context below.
		if (video_stream && video_stream->codecpar &&
		    reject_over_budget_source(nullptr, {video_stream->codecpar->width, video_stream->codecpar->height},
		                              "ffmpeg video"))
		{
			video_stream = nullptr;
		}

		if (video_stream && video_stream->codecpar && video_codec)
		{
			const auto* const par = video_stream->codecpar;
			const auto is_cover_art = (video_stream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
			auto hw = can_use_hw && !is_cover_art ? choose_hw_decode(par, video_codec) : hw_decode_choice{};
			if (hw.device) video_codec = hw.codec;

			auto* vc = avcodec_alloc_context3(video_codec);

			if (!vc)
			{
				av_buffer_unref(&hw.device);
			}
			else
			{
				avcodec_parameters_to_context(vc, par);
				vc->workaround_bugs = FF_BUG_AUTODETECT;

				if (hw.device)
				{
					_hw_device_ctx.reset(hw.device);
					vc->get_format = get_hw_format;

					// The whole pool is one texture array created when the stream opens, so every
					// surface is paid for whether or not it is used. FFmpeg already provisions the
					// decoder's own reference frames; these are the extra surfaces this app checks
					// out - the read-ahead queue, the frame on screen, and the ones
					// update_for_present holds while it settles - so they follow the same byte
					// budget the queue does.
					vc->extra_hw_frames = static_cast<int>(av_read_ahead_frames(hw_surface_bytes(par)) +
					                                       hw_frames_held_outside_queue);

					// Frame threading costs one more pool surface per thread and buys almost nothing
					// once the GPU is doing the decoding.
					vc->thread_count = 1;
					vc->hw_device_ctx = av_buffer_ref(_hw_device_ctx.get());
				}
				else
				{
					const auto caps = video_codec->capabilities;
					const auto threads = (caps & (AV_CODEC_CAP_FRAME_THREADS | AV_CODEC_CAP_SLICE_THREADS |
					                              AV_CODEC_CAP_OTHER_THREADS)) != 0;

					vc->thread_count = threads && can_use_threads && !is_cover_art
					                       ? av_video_decode_threads((caps & AV_CODEC_CAP_FRAME_THREADS) != 0,
					                                                 decoded_frame_bytes(par),
					                                                 std::thread::hardware_concurrency())
					                       : 1;
					vc->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
				}

				// Decoding-side timing inputs. Without pkt_timebase FFmpeg cannot express a
				// frame duration or a priming-sample adjustment, and leaves both unset.
				vc->pkt_timebase = video_stream->time_base;
				vc->framerate = av_guess_frame_rate(fc, fc->streams[video_stream_index], nullptr);

				// codecpar can understate what the bitstream then asks for, so the ceiling the check
				// above applied is restated where the decoder itself enforces it.
				if (const auto max_pixels = codec_pixel_ceiling(video_codec->id); max_pixels > 0)
				{
					vc->max_pixels = max_pixels;
				}

				if (avcodec_open2(vc, video_codec, nullptr) == 0)
				{
					_has_video = true;
					_video_base = {video_stream->time_base.num, video_stream->time_base.den};
					_video_stream_index = video_stream_index;
					_video_context.reset(vc);
					_video_stream_aspect_ratio = {video_stream->sample_aspect_ratio.num,
					                              video_stream->sample_aspect_ratio.den};
					_orientation = calc_orientation_impl(get_display_turn(video_stream));
				}
				else
				{
					// Publishing the index would route every packet of this stream into a queue
					// nothing drains; publishing the context would hand receive_frames a context
					// that was never opened.
					avcodec_free_context(&vc);
					video_stream = nullptr;
				}

				// Hardware decode is now live for this decoder. Raise the process-wide crash
				// guard so a fault during HW decode is detected on the next launch and only HW
				// video decoding is disabled (GPU rendering is left on).
				if (_has_video && _hw_device_ctx && !_hw_decode_guard_held)
				{
					_hw_decode_guard_held = true;
					if (g_hw_decode_sessions.fetch_add(1) == 0)
					{
						platform::set_crash_guard(platform::crash_guard::hw_video_decode, true);
					}
					core::log(__FUNCTION__, "hardware video decode active");
				}
			}
		}
	}

	if (!video_only)
	{
		const AVCodec* aud_decoder = nullptr;
		const auto aud_stream = av_find_best_stream(fc, AVMEDIA_TYPE_AUDIO, audio_track, video_stream_index,
		                                            &aud_decoder, 0);

		if (aud_stream >= 0)
		{
			audio_stream = fc->streams[aud_stream];

			if (audio_stream && audio_stream->codecpar && aud_decoder)
			{
				auto* ac = avcodec_alloc_context3(aud_decoder);

				if (ac)
				{
					avcodec_parameters_to_context(ac, audio_stream->codecpar);
					ac->workaround_bugs = FF_BUG_AUTODETECT;
					ac->request_sample_fmt = AV_SAMPLE_FMT_S16;
					// Required for FFmpeg to shift the timestamps of gapless formats (AAC, MP3,
					// Opus) by their encoder delay. Without it the decoder still drops the priming
					// samples but leaves the PTS where it was, so the audio timeline starts early
					// by that delay and every video frame is matched against it.
					ac->pkt_timebase = audio_stream->time_base;

					if (avcodec_open2(ac, aud_decoder, nullptr) == 0)
					{
						_has_audio = true;
						_audio_base = {audio_stream->time_base.num, audio_stream->time_base.den};
						_audio_stream_index = aud_stream;
						_audio_context.reset(ac);
					}
					else
					{
						avcodec_free_context(&ac);
						audio_stream = nullptr;
					}
				}
			}
		}
	}

	for (auto&& st : _streams)
	{
		st.is_playing = st.index == _audio_stream_index || st.index == _video_stream_index;
	}

	// A stream nothing decodes is skipped by the demuxer rather than read and thrown away: MP4 and MOV
	// never read a discarded track, so a picture-only preview does not read the soundtrack beside it.
	for (unsigned i = 0; fc && i < fc->nb_streams; ++i)
	{
		const auto index = static_cast<int>(i);

		if (fc->streams[i] && index != _video_stream_index && index != _audio_stream_index)
		{
			fc->streams[i]->discard = AVDISCARD_ALL;
		}
	}

	// One origin for the whole presentation: the earliest start among the streams actually
	// being played, expressed once and then rescaled into each stream's own time base. Taking
	// each stream's own start_time (as this used to) pulled both to zero independently and so
	// discarded the offset between them - the container-level A/V delay that MPEG-TS and
	// edit-listed MP4 rely on. The earliest playing stream, rather than fc->start_time, keeps
	// the result non-negative even when the container's own figure covers streams we ignore.
	auto origin = std::numeric_limits<int64_t>::max();

	if (video_stream && video_stream->start_time != AV_NOPTS_VALUE)
	{
		origin = std::min(origin, av_rescale_q(video_stream->start_time, video_stream->time_base, AV_TIME_BASE_Q));
	}

	if (audio_stream && audio_stream->start_time != AV_NOPTS_VALUE)
	{
		origin = std::min(origin, av_rescale_q(audio_stream->start_time, audio_stream->time_base, AV_TIME_BASE_Q));
	}

	if (origin == std::numeric_limits<int64_t>::max())
	{
		origin = fc && fc->start_time != AV_NOPTS_VALUE ? fc->start_time : 0;
	}

	// A start before zero is what an edit list keeps out of sight: the frames a trimmed MP4 holds before
	// its start, from the key frame they are decoded from, or the priming at the head of AAC. The demuxer
	// marks those packets discarded, so the timeline starts where the container's presentation does.
	origin = std::max<int64_t>(origin, 0);

	_time_origin = origin;
	_video_start_time = video_stream ? av_rescale_q(origin, AV_TIME_BASE_Q, video_stream->time_base) : 0;
	_audio_start_time = audio_stream ? av_rescale_q(origin, AV_TIME_BASE_Q, audio_stream->time_base) : 0;

	double end_time_context = 0;
	double end_time_video = 0;
	double end_time_audio = 0;

	if (fc && fc->duration != AV_NOPTS_VALUE)
	{
		end_time_context = calc_duration(fc->duration, AV_NOPTS_VALUE);
	}

	if (video_stream && video_stream->duration != AV_NOPTS_VALUE)
	{
		end_time_video = calc_duration(video_stream->duration, video_stream->time_base, AV_NOPTS_VALUE);
	}

	if (audio_stream && audio_stream->duration != AV_NOPTS_VALUE)
	{
		end_time_audio = calc_duration(audio_stream->duration, audio_stream->time_base, AV_NOPTS_VALUE);
	}

	_start_time = 0.0; // std::min(start_time_context, start_time_video, start_time_audio);
	_end_time = _start_time + std::max(std::max(end_time_context, end_time_video), end_time_audio);
}

av_media_info av_format_decoder::info() const
{
	const auto vid_info = video_information();

	av_media_info result;
	result.streams = _streams;
	result.has_multiple_audio_streams = _has_multiple_audio_streams;
	result.has_audio = _has_audio;
	result.has_video = _has_video;
	result.bitrate = _bitrate;
	result.start = _start_time;
	result.end = _end_time;
	result.cover_art = _cover_art;
	result.render_dimensions = vid_info.render_dimensions;
	result.display_dimensions = vid_info.display_dimensions;
	result.display_orientation = calc_orientation();
	result.video_frame_rate = video_frame_rate();

	const auto* ctx = _format_context.get();

	if (ctx)
	{
		metadata_kv_list kv;
		const AVDictionaryEntry* tag = nullptr;

		while ((tag = av_dict_get(ctx->metadata, "", tag, AV_DICT_IGNORE_SUFFIX)))
		{
			if (core::icmp(tag->key, "id3v2_priv.XMP") == 0 || core::icmp(tag->key, "xmp") == 0)
			{
				const auto packet = unescape_xmp(tag->value);
				bool parsed = false;
				auto xmp_kv = metadata_xmp::to_info(packet, parsed);

				// The packet is the block's real content, so it stays reachable whether or not the
				// toolkit could make a tree from it.
				constexpr size_t max_raw_bytes = 256 * 1024;
				std::string raw;
				raw.assign(std::bit_cast<const char*>(packet.data()), std::min(packet.size(), max_raw_bytes));

				result.metadata.emplace_back(metadata_standard::xmp, std::move(xmp_kv), packet.size(), parsed,
				                             std::move(raw));
			}
			else
			{
				kv.emplace_back(tag->key, core::utf8_cast(tag->value));
			}
		}

		result.metadata.emplace_back(metadata_standard::ffmpeg, kv);

		auto video_properties_set = false;
		for (uint32_t i = 0; i < ctx->nb_streams; ++i)
		{
			const auto* const stream = ctx->streams[i];
			const auto* const codec = stream->codecpar;

			if (!codec)
			{
				continue;
			}

			if (codec->codec_type == AVMEDIA_TYPE_VIDEO && (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) == 0 &&
			    !video_properties_set)
			{
				video_properties_set = true;
				if (const auto name = short_codec_name(codec); !core::is_empty(name)) result.video_codec = name;
				if (const auto fmt = own_pixel_format(codec->format); !core::is_empty(fmt)) result.pixel_format = fmt;
			}
			else if (codec->codec_type == AVMEDIA_TYPE_AUDIO)
			{
				if (const auto name = short_codec_name(codec); !core::is_empty(name)) result.audio_codec = name;

				result.audio_sample_rate = codec->sample_rate;
				result.audio_channels = codec->ch_layout.nb_channels;
				result.audio_sample_type = coded_sample_type(codec);
			}
		}

		// What libfiles read of the container describes the rows FFmpeg opened, matched by the container's
		// stream numbers, and its tags, packet and structure replace FFmpeg's.
		if (_media_scan)
		{
			std::vector<uint64_t> stream_ids;
			stream_ids.reserve(result.streams.size());

			for (const auto& row : result.streams)
			{
				const auto* const st = row.index >= 0 && row.index < static_cast<int>(ctx->nb_streams)
				                           ? ctx->streams[row.index]
				                           : nullptr;
				stream_ids.push_back(st ? static_cast<uint64_t>(st->id) : UINT64_MAX);
			}

			overlay_media_scan(*_media_scan, result, stream_ids);
		}
	}

	describe_rendered_audio_stream(_file, result);
	return result;
}

core::orientation av_format_decoder::calc_orientation() const
{
	return _orientation;
}

void av_format_decoder::update_orientation(const AVFrame* const frame)
{
	if (!frame)
	{
		return;
	}

	const AVFrameSideData* side_data = av_frame_get_side_data(frame, AV_FRAME_DATA_DISPLAYMATRIX);

	if (side_data)
	{
		// Adopt the frame's turn and mirror outright. Subtracting the whole-turn part of the
		// angle (as this used to) left the orientation at the container value and silently
		// dropped a rotation signalled only per frame.
		_orientation = calc_orientation_impl(turn_from_display_matrix(side_data->data, side_data->size));
	}
}

bool av_format_decoder::decode_frame(core::surface_ptr& dest_surface, AVCodecContext* ctx, const AVPacket* packet,
                                     const sizei max_dim)
{
	if (try_avcodec_send_packet(ctx, packet) != 0) return false;

	// av_frame_alloc rather than a local AVFrame: the struct's size is FFmpeg's to change, and only the
	// allocator is sized to the library actually linked.
	auto* frame = av_frame_alloc();
	if (!frame) return false;
	const core::scope_exit free_frame([&frame] { av_frame_free(&frame); });

	if (avcodec_receive_frame(ctx, frame) != 0) return false;

	const auto pts = _pts_vid.guess(frame->best_effort_timestamp, frame->pts, frame->pkt_dts, frame->duration);
	auto time = to_video_seconds(pts);

	if (frame->repeat_pict)
	{
		time += 1 / 25.0;
	}

	if (!_scaler) _scaler = std::make_unique<av_scaler>();
	return _scaler->scale_frame(*frame, dest_surface, max_dim, time, calc_orientation(), _video_stream_aspect_ratio);
}

bool av_format_decoder::decode_nearest_frame(core::surface_ptr& dest_surface, const sizei max_dim,
                                             const double wanted_time, const double tolerance,
                                             core::cancel_token abandon)
{
	if (!_has_video)
	{
		return false;
	}

	auto* const ctx = _video_context.get();

	if (!_scaler)
	{
		_scaler = std::make_unique<av_scaler>();
	}

	// A seek lands on the key frame at or before the target, so every frame between the two is
	// decoded on the way. Only a reference to the nearest one is kept: scaling each improving frame
	// in turn cost a bicubic pass and a fresh surface per frame of the GOP, and all but the last
	// were thrown away.
	av_frame best;
	// The frame decoded before best, and the last one decoded: what an interlaced best is compared with to see
	// what moved.
	av_frame best_previous;
	av_frame last;
	av_nearest_frame_choice choice;

	const auto accept_frame = [&](av_frame& frame)
	{
		const auto pts = _pts_vid.guess(frame.frm->best_effort_timestamp, frame.frm->pts, frame.frm->pkt_dts,
		                                frame.frm->duration);
		const auto time = to_video_seconds(pts);

		frame.time = time;
		frame.orientation = calc_orientation();

		if (time <= wanted_time || !_sequential_prev)
		{
			_sequential_prev = std::make_shared<av_frame>(frame);
		}

		if (time >= wanted_time)
		{
			_sequential_next = std::make_shared<av_frame>(frame);
		}

		// Frames arrive in presentation order, so the distance to the target shrinks until we
		// pass it; the last improvement is the nearest frame.
		if (choice.consider(time, wanted_time, tolerance))
		{
			av_frame_unref(best.frm);
			av_frame_ref(best.frm, frame.frm);
			av_frame_unref(best_previous.frm);
			if (last.frm->data[0]) av_frame_ref(best_previous.frm, last.frm);
		}

		av_frame_unref(last.frm);
		av_frame_ref(last.frm, frame.frm);
	};

	const auto drain_delayed_frames = [&]()
	{
		if (try_avcodec_send_packet(ctx, nullptr) != 0)
		{
			return;
		}

		av_frame frame;

		while (!choice.reached && avcodec_receive_frame(ctx, frame.frm) == 0)
		{
			accept_frame(frame);
			av_frame_unref(frame.frm);
		}

		avcodec_flush_buffers(ctx);
	};

	// The walk normally stops the moment it passes wanted_time; this only bounds a stream that
	// never gets there (a truncated or corrupt file). It therefore has to be wide enough to
	// span a whole GOP of interleaved video and audio packets - a ten second GOP alone is well
	// over a thousand - or the caller silently gets a frame short of the position it asked for.
	constexpr int max_packets = 8192;

	for (int i = 0; i < max_packets && !choice.reached && !platform::is_closing(); i++)
	{
		const auto packet = read_packet();

		if (!packet || packet->eof)
		{
			if (packet && packet->eof && should_drain_delayed_video_frames_at_eof(choice))
			{
				drain_delayed_frames();
			}
			break;
		}

		if (packet->pkt->stream_index != _video_stream_index)
		{
			continue;
		}

		if (try_avcodec_send_packet(ctx, packet->pkt) != 0)
		{
			continue;
		}

		av_frame frame;

		while (!choice.reached && avcodec_receive_frame(ctx, frame.frm) == 0)
		{
			accept_frame(frame);
			av_frame_unref(frame.frm);
		}

		// The caller always needs something to show, so the first frame decoded is never given up -
		// only the refinement toward the exact one is. A pointer that has already moved on makes that
		// refinement worthless.
		if (choice.found && abandon.is_cancelled())
		{
			break;
		}
	}

	if (!choice.found) return false;

	// An interlaced frame's second field is half a frame later than the frame's own time, and is the picture
	// wanted where the time asked for lies nearer it.
	const auto* const previous = best_previous.frm->data[0] ? best_previous.frm : nullptr;
	const auto second_field = av_is_interlaced(*best.frm) &&
	                          wanted_time - choice.best_time >= field_period(*best.frm, _video_base) / 2.0;

	return _scaler->scale_frame(*best.frm, dest_surface, max_dim, choice.best_time, calc_orientation(),
	                            _video_stream_aspect_ratio, false, previous, second_field);
}

bool av_format_decoder::extract_seek_frame(core::surface_ptr& dest_surface, const sizei max_dim,
                                           const double pos_numerator, const double pos_denominator,
                                           core::cancel_token abandon)
{
	if (!_has_video)
	{
		return false;
	}

	auto* const ctx = _video_context.get();
	const auto start = start_time();
	const auto len = end_time() - start;

	// Use the same target time the live scrubber seeks to (media start + a
	// fraction of the duration) and then decode forward to the frame nearest that
	// time. Showing only the first (key) frame after the seek - as extract_thumbnail
	// used to - leaves the preview up to a whole GOP away from the pointed-at
	// position, which is not the frame the player jumps to.
	const auto x = std::clamp(pos_numerator, 0.0, pos_denominator);
	const auto wanted_time = start + floor(x * len / std::max(1.0, pos_denominator));

	seek(wanted_time);

	// The preview decoder is reused across hovers without going through the normal
	// flush path, so drop any buffered frames and reset the timestamp estimator -
	// otherwise a backward hover is pulled forward by guess()'s monotonic guard.
	avcodec_flush_buffers(ctx);
	_pts_vid.clear();

	return decode_nearest_frame(dest_surface, max_dim, wanted_time, 0.0, abandon);
}

bool av_format_decoder::extract_thumbnail(core::surface_ptr& dest_surface, const sizei max_dim,
                                          const double pos_numerator, const double pos_denominator,
                                          const bool exact_frame, const double tolerance_fraction,
                                          core::cancel_token abandon)
{
	auto success = false;

	if (_has_video)
	{
		auto* const ctx = _video_context.get();
		const auto duration = end_time() - start_time();
		const auto time_wanted = duration * pos_numerator / pos_denominator;

		if (duration > 0)
		{
			// The preview decoder is reused across hovers, so it only sits at the start of the stream
			// when it has just been opened. Without a seek, a hover near the start answers from
			// wherever the previous hover left the decoder - and every frame from there is already
			// past the requested time, so the walk returns the first one it sees.
			auto seek_success = seek(time_wanted);

			if (seek_success)
			{
				// A container-level seek does not flush the decoder, so drop any
				// frames buffered before the seek and reset the timestamp estimator -
				// otherwise the thumbnail can come from a stale pre-seek frame (matches
				// the flush in extract_seek_frame).
				avcodec_flush_buffers(ctx);
				_pts_vid.clear();
			}
			else
			{
				// Decoding forward is only meaningful from a known position, so a stream that cannot
				// seek answers from the start and nowhere else.
				seek_success = time_wanted <= 2.0;
			}

			if (seek_success)
			{
				if (exact_frame)
				{
					success = decode_nearest_frame(dest_surface, max_dim, time_wanted,
					                               duration * std::max(0.0, tolerance_fraction), abandon);
				}
				else
				{
					for (int i = 0; i < 1024 && !success && !platform::is_closing(); i++)
					{
						const auto packet = read_packet();

						if (!packet || packet->eof)
						{
							// A decoder that holds pictures back for reordering or threading keeps the
							// only picture of a short clip until it is drained, and stopping here at
							// the end of the stream left that clip with no thumbnail at all.
							if (packet && packet->eof)
							{
								success = decode_frame(dest_surface, ctx, nullptr, max_dim);
								avcodec_flush_buffers(ctx);
							}

							break;
						}

						if (packet->pkt->stream_index == _video_stream_index)
						{
							success = decode_frame(dest_surface, ctx, packet->pkt, max_dim);
						}
					}
				}
			}
		}
	}

	return success;
}

bool av_format_decoder::extract_frame_at(core::surface_ptr& dest_surface, const sizei max_dim, const double wanted_time,
                                         const double tolerance_seconds, core::cancel_token abandon)
{
	if (!_has_video || !_video_context)
	{
		return false;
	}

	const auto start = start_time();
	const auto target = std::clamp(wanted_time, start, std::max(start, end_time()));

	if (_sequential_prev && fabs(_sequential_prev->time - target) <= tolerance_seconds)
	{
		_sequential_time = _sequential_prev->time;
		return scale_sequential_frame(dest_surface, max_dim, *_sequential_prev);
	}

	if (_sequential_next && fabs(_sequential_next->time - target) <= tolerance_seconds)
	{
		_sequential_time = _sequential_next->time;
		return scale_sequential_frame(dest_surface, max_dim, *_sequential_next);
	}

	if (_sequential_prev && _sequential_next && _sequential_prev->time <= target && target <= _sequential_next->time)
	{
		const auto& nearest = fabs(_sequential_prev->time - target) <= fabs(_sequential_next->time - target)
		                          ? _sequential_prev
		                          : _sequential_next;
		_sequential_time = nearest->time;
		return scale_sequential_frame(dest_surface, max_dim, *nearest);
	}

	if (_sequential_prev && target < _sequential_prev->time)
	{
		clear_sequential_frame_bracket();
	}
	else if (_sequential_next && target > _sequential_next->time)
	{
		_sequential_prev = _sequential_next;
		_sequential_next.reset();
		_sequential_time = _sequential_prev->time;
	}

	// Walking forward is the whole point, but only while walking is the cheaper answer. Past this
	// much unread stream a seek reaches the target sooner than decoding every frame between.
	constexpr double max_forward_walk_seconds = 3.0;

	if (_eof || _sequential_time < 0 || target < _sequential_time ||
	    target > _sequential_time + max_forward_walk_seconds)
	{
		// A container-level seek does not flush the decoder, so buffered pre-seek frames are dropped
		// and the timestamp estimator reset - the same pairing every other seeking caller here uses.
		if (!seek(target) && target > start + 2.0)
		{
			return false;
		}

		avcodec_flush_buffers(_video_context.get());
		_pts_vid.clear();
		clear_sequential_frame_bracket();
	}

	core::surface_ptr decoded;

	if (!decode_nearest_frame(decoded, max_dim, target, std::max(0.0, tolerance_seconds), abandon))
	{
		// A walk that ran out of stream past the last frame holds the nearest frame there is, and a
		// seek to the same time lands on it too. A container whose sound outlasts its picture asks
		// exactly this at its end, and failing it failed every Movie render holding such a clip.
		if (_eof && _sequential_prev && _sequential_prev->time <= target)
		{
			_sequential_time = _sequential_prev->time;
			return scale_sequential_frame(dest_surface, max_dim, *_sequential_prev);
		}

		// The decoder is now somewhere unknown - at end of stream, or wherever a failed walk left
		// it - so the next call must seek rather than assume it can step on from here.
		_sequential_time = -1;
		return false;
	}

	if (_sequential_prev && should_use_kept_sequential_frame(_sequential_prev->time, decoded->time(), target))
	{
		_sequential_time = _sequential_prev->time;
		return scale_sequential_frame(dest_surface, max_dim, *_sequential_prev);
	}

	_sequential_time = decoded->time();
	dest_surface = std::move(decoded);
	return true;
}

// docs/faces.md#33-videos: what decodes one stream's key frames, copied from the decoder that read them.
struct av_key_frame_codec final : core::no_copy
{
	AVCodecParameters* parameters = avcodec_parameters_alloc();
	const AVCodec* decoder = nullptr;
	AVRational time_base{0, 1};
	av_rational sar;
	core::orientation orientation = core::orientation::top_left;
	// Which stream a thread's decoder was made for, never reused: two copies at one address are not one stream.
	uint64_t id = 0;

	~av_key_frame_codec() { avcodec_parameters_free(&parameters); }
};

size_t av_key_frame::bytes() const
{
	return av_queued_payload_bytes(packet) + (next ? av_queued_payload_bytes(next) : 0);
}

std::optional<av_key_frame> av_format_decoder::read_key_frame(const double wanted, const bool in_order)
{
	auto* const fc = _format_context.get();
	if (!fc || !_video_context || _video_stream_index < 0) return {};
	auto* const stream = fc->streams[_video_stream_index];
	if ((stream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0) return {};

	if (!in_order)
	{
		clear_sequential_frame_bracket();

		// A window that starts at the target finds the first key frame at or after it, never one before.
		const auto target = static_cast<int64_t>(wanted * AV_TIME_BASE) + _time_origin;
		if (avformat_seek_file(fc, -1, target, target, std::numeric_limits<int64_t>::max(), 0) < 0) return {};
		_eof = false;
	}

	// A demuxer that seeks by bytes can land short of the frame asked for, so packets are read on to it - within
	// bounds, so a stream whose key frames are mislabelled is not read to its end.
	constexpr auto max_packets = 4096;
	constexpr int64_t max_bytes = 256ll * 1024 * 1024;
	// Timestamps rescaled between time bases can land a hair either side of the time they were sought by.
	constexpr auto rounding = 0.001;
	int64_t read = 0;

	const auto is_picture = [this](const AVPacket& pkt)
	{
		return pkt.stream_index == _video_stream_index && (pkt.flags & AV_PKT_FLAG_DISCARD) == 0;
	};

	for (auto i = 0; i < max_packets && read < max_bytes && !io_should_stop(); ++i)
	{
		auto packet = read_packet();
		if (!packet || packet->eof) return {};

		const auto* const pkt = packet->pkt;
		read += pkt->size;
		if (!is_picture(*pkt) || (pkt->flags & AV_PKT_FLAG_KEY) == 0) continue;

		const auto ts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
		if (ts == AV_NOPTS_VALUE) continue;

		const auto time = to_video_seconds(ts);
		if (time < wanted - rounding) continue;

		av_key_frame result{std::move(packet), time};

		// The parser has just read the key frame, so it still says how its picture is coded: a field is decoded with
		// the next, its pair.
		if (const auto* const parser = av_stream_get_parser(stream);
		    parser && (parser->picture_structure == AV_PICTURE_STRUCTURE_TOP_FIELD ||
		               parser->picture_structure == AV_PICTURE_STRUCTURE_BOTTOM_FIELD))
		{
			for (auto j = 0; j < max_packets && !io_should_stop(); ++j)
			{
				auto after = read_packet();
				if (!after || after->eof) break;
				if (!is_picture(*after->pkt)) continue;
				result.next = std::move(after);
				break;
			}
		}

		return result;
	}

	return {};
}

av_key_frame_codec_ptr av_format_decoder::key_frame_codec() const
{
	if (!_format_context || !_video_context || _video_stream_index < 0) return {};

	const auto* const stream = _format_context->streams[_video_stream_index];
	auto result = std::make_shared<av_key_frame_codec>();
	if (!result->parameters || avcodec_parameters_copy(result->parameters, stream->codecpar) < 0) return {};

	static std::atomic<uint64_t> ids = 0;
	result->decoder = _video_context->codec;
	result->time_base = stream->time_base;
	result->sar = _video_stream_aspect_ratio;
	result->orientation = _orientation.load();
	result->id = ++ids;
	return result;
}

core::surface_ptr av_decode_key_frame(const av_key_frame_codec& codec, const av_key_frame& frame, const sizei max_dim)
{
	if (!frame.packet || !codec.decoder || !codec.parameters) return {};

	struct decoding final : core::no_copy
	{
		uint64_t id = 0;
		AVCodecContext* context = nullptr;
		av_scaler scaler;

		~decoding() { avcodec_free_context(&context); }
	};

	thread_local decoding d;

	if (d.id != codec.id || !d.context)
	{
		avcodec_free_context(&d.context);
		d.id = 0;

		auto* context = avcodec_alloc_context3(codec.decoder);
		if (!context) return {};

		avcodec_parameters_to_context(context, codec.parameters);
		context->workaround_bugs = FF_BUG_AUTODETECT;
		// One picture at a time: the scan's workers are its parallelism.
		context->thread_count = 1;
		// A key frame is decoded alone, so the I-frame opening an open group of pictures is shown although nothing
		// before it was decoded.
		context->flags2 |= AV_CODEC_FLAG2_SHOW_ALL;
		context->pkt_timebase = codec.time_base;
		if (const auto max_pixels = codec_pixel_ceiling(codec.decoder->id); max_pixels > 0)
			context->max_pixels = max_pixels;

		if (avcodec_open2(context, codec.decoder, nullptr) != 0)
		{
			avcodec_free_context(&context);
			return {};
		}

		d.context = context;
		d.id = codec.id;
	}
	else
	{
		avcodec_flush_buffers(d.context);
	}

	auto* decoded = av_frame_alloc();
	auto* candidate = av_frame_alloc();
	const core::scope_exit free_frames([&decoded, &candidate]
	{
		av_frame_free(&decoded);
		av_frame_free(&candidate);
	});
	if (!decoded || !candidate) return {};

	// The picture shown at the key frame's time, never one a later packet made: an open group of pictures shows
	// pictures decoded after its key frame before it.
	const auto key_pts = frame.packet->pkt->pts;
	auto found = false;
	auto found_key = false;
	const auto take = [&]
	{
		while (!found_key && avcodec_receive_frame(d.context, candidate) == 0)
		{
			const auto is_key = key_pts == AV_NOPTS_VALUE || candidate->pts == key_pts;
			if (!found || is_key)
			{
				av_frame_unref(decoded);
				av_frame_move_ref(decoded, candidate);
				found = true;
				found_key = is_key;
			}
			else
			{
				av_frame_unref(candidate);
			}
		}
	};

	if (try_avcodec_send_packet(d.context, frame.packet->pkt) < 0) return {};
	if (frame.next)
	{
		take();
		if (!found_key && try_avcodec_send_packet(d.context, frame.next->pkt) == AVERROR(EAGAIN))
		{
			take();
			try_avcodec_send_packet(d.context, frame.next->pkt);
		}
	}
	// Drained at once: a decoder that reorders holds its first picture back until it is told no more are coming.
	avcodec_send_packet(d.context, nullptr);
	take();
	if (!found) return {};

	auto orientation = codec.orientation;
	if (const auto* const side = av_frame_get_side_data(decoded, AV_FRAME_DATA_DISPLAYMATRIX))
		orientation = calc_orientation_impl(turn_from_display_matrix(side->data, side->size));

	// Fitted within the bound, never enlarged past the frame's own size: a larger picture holds nothing more to find.
	const auto edge = std::max(decoded->width, decoded->height);
	const sizei bound{std::min(max_dim.cx, edge), std::min(max_dim.cy, edge)};
	core::surface_ptr surface;
	if (!d.scaler.scale_frame(*decoded, surface, bound, frame.time, orientation, codec.sar)) return {};
	return surface;
}

// One sample as a signed value in -1..1. Only the formats FFmpeg's decoders actually emit are
// handled; anything else answers silence rather than reading the buffer as the wrong type.
static double read_audio_sample(const uint8_t* base, const AVSampleFormat packed, const int index)
{
	switch (packed)
	{
	case AV_SAMPLE_FMT_U8: return (static_cast<int>(base[index]) - 128) / 128.0;
	case AV_SAMPLE_FMT_S16: return std::bit_cast<const int16_t*>(base)[index] / 32768.0;
	case AV_SAMPLE_FMT_S32: return std::bit_cast<const int32_t*>(base)[index] / 2147483648.0;
	case AV_SAMPLE_FMT_FLT: return std::bit_cast<const float*>(base)[index];
	case AV_SAMPLE_FMT_DBL: return std::bit_cast<const double*>(base)[index];
	default: return 0.0;
	}
}

// Confined to the test's calling thread; lets a test give one decoded audio frame the decode error a
// damaged packet produces.
thread_local std::function<int(int)> test_audio_receive_status;

static int receive_audio_frame(AVCodecContext* const context, AVFrame* const frame)
{
	const auto status = avcodec_receive_frame(context, frame);
	return test_audio_receive_status ? test_audio_receive_status(status) : status;
}

static audio_info_t frame_audio_info(const AVFrame& frame, const audio_info_t& fallback)
{
	audio_info_t result;
	result.channel_layout = av_channel_layout_check(&frame.ch_layout) ? av_copy_to_ptr(frame.ch_layout)
	                                                                  : fallback.channel_layout;
	result.sample_fmt = frame.format < 0 ? fallback.sample_fmt
	                                     : to_sample_type(static_cast<AVSampleFormat>(frame.format));
	result.sample_rate = frame.sample_rate == 0 ? fallback.sample_rate : frame.sample_rate;
	return result;
}

// Peak, not mean: a level indicator exists so speech stands out at a glance, and averaging over a
// bucket flattens exactly the thing being looked for.
static void accumulate_audio_peaks(const AVFrame& frame, std::vector<uint8_t>& peaks, const double samples_per_bucket,
                                   int64_t& sample_index)
{
	const auto samples = frame.nb_samples;
	if (samples <= 0 || peaks.empty() || samples_per_bucket <= 0) return;

	const auto fmt = static_cast<AVSampleFormat>(frame.format);
	const auto packed = av_get_packed_sample_fmt(fmt);
	const auto channels = std::max(1, frame.ch_layout.nb_channels);

	// One channel is read, not all of them: this is a level indicator, and reading the first keeps
	// the walk linear in the stream's length rather than in its channel count.
	const auto* const base = frame.extended_data ? frame.extended_data[0] : frame.data[0];
	const auto stride = av_sample_fmt_is_planar(fmt) ? 1 : channels;

	if (base)
	{
		for (int i = 0; i < samples; ++i)
		{
			const auto bucket = static_cast<size_t>((sample_index + i) / samples_per_bucket);
			if (bucket >= peaks.size()) break;

			const auto level = std::clamp(std::abs(read_audio_sample(base, packed, i * stride)), 0.0, 1.0);
			peaks[bucket] = std::max(peaks[bucket], static_cast<uint8_t>(std::lround(level * 255.0)));
		}
	}

	sample_index += samples;
}

std::vector<uint8_t> av_format_decoder::extract_audio_peaks(const int buckets, core::cancel_token abandon)
{
	if (!_has_audio || !_audio_context || buckets <= 0)
	{
		return {};
	}

	const auto duration = end_time() - start_time();
	const auto sample_rate = _audio_context->sample_rate;

	if (duration <= 0 || sample_rate <= 0)
	{
		return {};
	}

	std::vector<uint8_t> result(static_cast<size_t>(buckets), 0);

	// Buckets are filled by sample position rather than by timestamp, so a stream whose timestamps
	// are broken still lands its samples in the column they belong to.
	const auto samples_per_bucket = std::max(1.0, duration * sample_rate / buckets);
	int64_t sample_index = 0;

	_io_abandon = &abandon;
	const core::scope_exit end_abandon([this] { _io_abandon = nullptr; });
	const auto keep_video_unread = discard_video_while_reading_audio();

	av_frame frame;
	// A damaged packet costs only its own samples; the rest of the stream still draws its waveform.
	const auto receive = [&, function = __FUNCTION__]
	{
		int status = 0;
		while ((status = receive_audio_frame(_audio_context.get(), frame.frm)) == 0)
		{
			accumulate_audio_peaks(*frame.frm, result, samples_per_bucket, sample_index);
			av_frame_unref(frame.frm);
		}
		if (status != AVERROR(EAGAIN) && status != AVERROR_EOF)
		{
			core::log_once(function, std::format("Cannot decode waveform samples: {}", status));
		}
	};

	for (;;)
	{
		if (platform::is_closing() || abandon.is_cancelled())
		{
			return {};
		}

		const auto packet = read_packet();

		if (!packet || packet->eof)
		{
			auto status = try_avcodec_send_packet(_audio_context.get(), nullptr);
			if (status == AVERROR(EAGAIN))
			{
				receive();
				status = try_avcodec_send_packet(_audio_context.get(), nullptr);
			}
			if (status < 0 && status != AVERROR_EOF)
			{
				core::log_once(__FUNCTION__, std::format("Cannot drain waveform decoder: {}", status));
			}
			else
			{
				receive();
			}
			break;
		}

		if (packet->pkt->stream_index != _audio_stream_index)
		{
			continue;
		}

		auto status = try_avcodec_send_packet(_audio_context.get(), packet->pkt);
		if (status == AVERROR(EAGAIN))
		{
			receive();
			status = try_avcodec_send_packet(_audio_context.get(), packet->pkt);
		}
		if (status < 0)
		{
			core::log_once(__FUNCTION__, std::format("Cannot submit waveform packet: {}", status));
			continue;
		}
		receive();
	}

	return result;
}

double av_format_decoder::to_video_seconds(const int64_t vt) const
{
	return calc_duration(vt, {_video_base.num, _video_base.den}, _video_start_time);
}

// Interleaved stereo, so one sample pair is two adjacent values and a position in the clip is a
// multiply. Every caller of this wants to play from a time, not to walk a packet stream.
static constexpr int pcm_channels = 2;
// Confined to the test's calling thread; other decoder workers never see injected frames.
thread_local std::function<void(AVFrame&)> test_audio_pcm_frame;

std::vector<int16_t> av_format_decoder::extract_audio_pcm(const int sample_rate, const double max_seconds,
                                                          core::cancel_token abandon)
{
	return extract_audio_pcm_range(sample_rate, 0, max_seconds, abandon);
}

std::vector<int16_t> av_format_decoder::extract_audio_pcm_range(const int sample_rate, const double start_seconds,
                                                                const double duration_seconds,
                                                                core::cancel_token abandon)
{
	constexpr double max_range_seconds = 60.0;
	constexpr int max_sample_rate = 384000;
	const auto max_timestamp_seconds = static_cast<double>(std::numeric_limits<int64_t>::max()) / AV_TIME_BASE;

	if (!_has_audio || !_audio_context || sample_rate <= 0 || sample_rate > max_sample_rate ||
	    !std::isfinite(start_seconds) || !std::isfinite(duration_seconds) || start_seconds < 0 ||
	    duration_seconds <= 0 || duration_seconds > max_range_seconds ||
	    start_seconds > max_timestamp_seconds - duration_seconds)
	{
		return {};
	}

	const auto layout = av_get_def_channel_layout(pcm_channels);
	if (!layout) return {};

	SwrContext* swr = nullptr;
	const core::scope_exit release_resampler([&swr] { swr_free(&swr); });
	const auto stream_format = audio_info();
	audio_info_t input_format;

	const auto wanted_start = std::max(0.0, start_seconds);
	const auto wanted_frames_double = std::ceil(duration_seconds * sample_rate);
	if (wanted_frames_double > static_cast<double>(std::numeric_limits<size_t>::max() / pcm_channels))
	{
		return {};
	}

	const auto wanted_frames = static_cast<size_t>(wanted_frames_double);
	std::vector<int16_t> result(wanted_frames * pcm_channels, 0);
	std::vector<int16_t> converted;
	auto finished = false;
	auto failed = false;
	std::optional<int64_t> next_destination_frame;

	_io_abandon = &abandon;
	const core::scope_exit end_abandon([this] { _io_abandon = nullptr; });

	// Sought before the video track is set aside: a demuxer that finds key frames by reading them
	// needs that track to land the seek.
	seek(wanted_start);
	avcodec_flush_buffers(_audio_context.get());
	_pts_aud.clear();
	const auto keep_video_unread = discard_video_while_reading_audio();

	// Shared by the decode loop and the flush that follows it, so the tail swr is holding is not
	// left behind - a dropped tail is a click at the end of every clip.
	const auto drain = [&, function = __FUNCTION__](const AVFrame* frame, const double frame_time)
	{
		if (!swr) return 0;
		const auto capacity = swr_get_out_samples(swr, frame ? frame->nb_samples : 0);
		if (capacity < 0)
		{
			core::log(function, std::format("Cannot size PCM resampling output: {}", capacity));
			failed = finished = true;
			return 0;
		}
		if (capacity == 0) return 0;

		converted.resize(static_cast<size_t>(capacity) * pcm_channels);

		auto* out = std::bit_cast<uint8_t*>(converted.data());
		const auto in = frame ? frame->extended_data : nullptr;
		// The rate product expresses the buffered delay exactly, including fractional output samples.
		// A converted block starts before its input frame's timestamp by this delay.
		const auto delayed_frames = frame ? static_cast<double>(
												swr_get_delay(swr, static_cast<int64_t>(input_format.sample_rate) *
		                                                               sample_rate)) /
		                                        input_format.sample_rate
		                                  : 0.0;
		const auto produced = swr_convert(swr, &out, capacity, in, frame ? frame->nb_samples : 0);

		if (produced < 0)
		{
			core::log(function, std::format("Cannot resample PCM frame: {}", produced));
			failed = finished = true;
			return 0;
		}
		if (produced == 0) return 0;

		const auto source_frames = static_cast<int64_t>(produced);

		// A malformed container can state a timestamp far outside anything the clip covers, and llround of a double
		// past int64's range is undefined, so the offset is bounded - far beyond any real placement. A frame before
		// the buffer has to keep its own place: frames follow on from where the one before ended, and a bound as near
		// as the buffer's length set each frame of a seek that landed seconds early up against the buffer, and the
		// frames after it on from there, so the range held the sound from where the seek landed.
		constexpr auto placement_limit = 1.0e15;
		const auto offset_frames = (frame_time - wanted_start) * sample_rate - delayed_frames;
		const auto timestamp_frame = std::isfinite(offset_frames)
		                                 ? static_cast<int64_t>(std::llround(
											   std::clamp(offset_frames, -placement_limit, placement_limit)))
		                                 : int64_t{0};
		auto destination_frame = next_destination_frame ? std::max(timestamp_frame, *next_destination_frame)
		                                                : timestamp_frame;
		const auto output_end = destination_frame + source_frames;
		auto source_frame = int64_t{0};

		if (destination_frame < 0)
		{
			source_frame = std::min(source_frames, -destination_frame);
			destination_frame = 0;
		}

		const auto room = std::max<int64_t>(0, static_cast<int64_t>(wanted_frames) - destination_frame);
		const auto take = std::min(source_frames - source_frame, room);
		if (take > 0)
		{
			// The clamps above keep every offset inside both buffers, so it fits the iterators'
			// difference type even where that is 32 bits.
			std::copy_n(converted.begin() + static_cast<std::ptrdiff_t>(source_frame * pcm_channels),
			            static_cast<std::ptrdiff_t>(take * pcm_channels),
			            result.begin() + static_cast<std::ptrdiff_t>(destination_frame * pcm_channels));
		}

		next_destination_frame = output_end;
		if (destination_frame >= static_cast<int64_t>(wanted_frames) ||
		    destination_frame + take >= static_cast<int64_t>(wanted_frames))
			finished = true;
		return produced;
	};

	const auto drain_tail = [&]
	{
		while (!finished && swr)
		{
			const auto next_time = wanted_start + static_cast<double>(next_destination_frame.value_or(0)) / sample_rate;
			if (drain(nullptr, next_time) == 0) break;
		}
	};

	const auto receive = [&, function = __FUNCTION__]
	{
		av_frame frame;
		int status = AVERROR(EAGAIN);

		while (!finished && (status = receive_audio_frame(_audio_context.get(), frame.frm)) == 0)
		{
			if (test_audio_pcm_frame) test_audio_pcm_frame(*frame.frm);
			const auto format = frame_audio_info(*frame.frm, stream_format);
			if (!swr || format != input_format)
			{
				drain_tail();
				if (finished) break;
				swr_free(&swr);
				if (!format.channel_layout || format.sample_rate <= 0 ||
				    swr_alloc_set_opts2(&swr, layout.get(), AV_SAMPLE_FMT_S16, sample_rate, format.channel_layout.get(),
				                        to_AVSampleFormat(format.sample_fmt), format.sample_rate, 0, nullptr) < 0 ||
				    !swr || swr_init(swr) < 0)
				{
					core::log(function, "Cannot configure PCM resampling for decoded frame format");
					failed = finished = true;
					break;
				}
				input_format = format;
			}
			const auto pts = _pts_aud.guess(frame.frm->best_effort_timestamp, frame.frm->pts, frame.frm->pkt_dts,
			                                frame.frm->duration);
			const auto frame_time = calc_duration(pts, {_audio_base.num, _audio_base.den}, _audio_start_time);
			drain(frame.frm, frame_time);
			av_frame_unref(frame.frm);
		}
		// A damaged packet leaves its own span silent; later frames are still placed by timestamp.
		if (!finished && status != AVERROR(EAGAIN) && status != AVERROR_EOF)
		{
			core::log_once(function, std::format("Cannot decode PCM samples: {}", status));
		}
	};

	while (!finished)
	{
		if (platform::is_closing() || abandon.is_cancelled())
		{
			return {};
		}

		const auto packet = read_packet();

		if (!packet || packet->eof)
		{
			break;
		}

		if (packet->pkt->stream_index != _audio_stream_index)
		{
			continue;
		}

		auto status = try_avcodec_send_packet(_audio_context.get(), packet->pkt);
		if (status == AVERROR(EAGAIN))
		{
			receive();
			if (finished) break;
			status = try_avcodec_send_packet(_audio_context.get(), packet->pkt);
		}
		if (status < 0)
		{
			core::log_once(__FUNCTION__, std::format("Cannot submit PCM packet: {}", status));
			continue;
		}

		receive();
	}

	if (!finished)
	{
		auto status = try_avcodec_send_packet(_audio_context.get(), nullptr);
		if (status == AVERROR(EAGAIN))
		{
			receive();
			status = try_avcodec_send_packet(_audio_context.get(), nullptr);
		}
		if (status < 0 && status != AVERROR_EOF)
		{
			core::log_once(__FUNCTION__, std::format("Cannot drain PCM decoder: {}", status));
		}
		receive();
		drain_tail();
	}

	if (failed) return {};
	return result;
}

file_load_result av_format_decoder::render_frame(const av_frame_ptr& frame_in) const
{
	file_load_result result;

	if (!_video_context || !frame_in)
	{
		return result;
	}

	if (!_scaler) _scaler = std::make_unique<av_scaler>();

	// scale_surface sizes and allocates the destination and downloads a hardware
	// frame itself, so doing either here would only duplicate the work (the readback
	// this used to perform was a full GPU->CPU frame copy that was then thrown away).
	const auto s = std::make_shared<core::surface>();

	if (_scaler->scale_surface(frame_in, s))
	{
		result.s = s;
		result.success = !result.is_empty();
	}

	return result;
}

audio_resampler::audio_resampler(const audio_info_t& info) : _stream_info(info)
{
}

audio_resampler::~audio_resampler() = default;

void audio_resampler::resampler_free::operator()(SwrContext* swr) const noexcept
{
	swr_close(swr);
	swr_free(&swr);
}

void audio_resampler::buffer_free::operator()(uint8_t* buffer) const noexcept
{
	av_free(buffer);
}

// Points `planes` at the reusable output buffer, growing it when the requested run
// of samples does not fit. Keeping one buffer for the whole session removes an
// allocate/free pair from every decoded audio frame and gives resample(), drain()
// and flush() a single, correctly sized place to convert into.
bool audio_resampler::prepare_output(uint8_t** planes, const int samples, const audio_info_t& format)
{
	const auto channels = static_cast<int>(format.channel_count());
	const auto fmt = to_AVSampleFormat(format.sample_fmt);

	if (samples <= 0 || channels <= 0 || fmt == AV_SAMPLE_FMT_NONE)
	{
		return false;
	}

	if (av_sample_fmt_is_planar(fmt) && channels > AV_NUM_DATA_POINTERS)
	{
		return false;
	}

	const auto needed = av_samples_get_buffer_size(nullptr, channels, samples, fmt, 0);

	if (needed <= 0)
	{
		return false;
	}

	if (needed > _out_buffer_size)
	{
		_out_buffer.reset();
		_out_buffer.reset(static_cast<uint8_t*>(av_malloc(needed)));
		_out_buffer_size = _out_buffer ? needed : 0;
	}

	return _out_buffer && av_samples_fill_arrays(planes, nullptr, _out_buffer.get(), channels, samples, fmt, 0) >= 0;
}

void audio_resampler::flush()
{
	if (!_aud_resampler)
	{
		return;
	}

	if (swr_init(_aud_resampler.get()) < 0)
	{
		core::log(__FUNCTION__, "Cannot reset audio resampler after discontinuity");
		_aud_resampler.reset();
	}
}

void audio_resampler::drain(audio_buffer& audio_buffer, const int gen)
{
	if (!_aud_resampler)
	{
		return;
	}

	const auto dest_format = audio_buffer.format;
	const auto out_num_channels = dest_format.channel_count();
	const auto out_sample_size = dest_format.bytes_per_sample();

	if (out_num_channels == 0 || out_sample_size == 0)
	{
		return;
	}

	for (int guard = 0; guard < 8; ++guard)
	{
		const auto pending = swr_get_out_samples(_aud_resampler.get(), 0);

		if (pending <= 0)
		{
			break;
		}

		uint8_t* planes[AV_NUM_DATA_POINTERS] = {};

		if (!prepare_output(planes, pending, dest_format))
		{
			break;
		}

		// NULL input flushes the resampler's internal buffer.
		const auto out_samples = swr_convert(_aud_resampler.get(), planes, pending, nullptr, 0);

		if (out_samples <= 0)
		{
			break;
		}

		audio_buffer.append(planes[0], out_samples * out_num_channels * out_sample_size, audio_buffer.end_time(), gen);
	}
}

// Scales `total_samples` interleaved samples in place by `gain`, clamping to the
// format's range so a boost above 1.0 hard-limits instead of wrapping/overflowing.
static void apply_audio_gain(uint8_t* const data, const int total_samples, const AVSampleFormat fmt, const double gain)
{
	switch (fmt)
	{
	case AV_SAMPLE_FMT_FLT:
	{
		auto* const p = reinterpret_cast<float*>(data);
		const auto g = static_cast<float>(gain);

		for (int i = 0; i < total_samples; ++i)
		{
			const auto v = p[i] * g;
			p[i] = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
		}

		break;
	}
	case AV_SAMPLE_FMT_S16:
	{
		auto* const p = reinterpret_cast<int16_t*>(data);

		for (int i = 0; i < total_samples; ++i)
		{
			const auto v = static_cast<int32_t>(p[i] * gain);
			p[i] = static_cast<int16_t>(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
		}

		break;
	}
	case AV_SAMPLE_FMT_S32:
	{
		auto* const p = reinterpret_cast<int32_t*>(data);

		for (int i = 0; i < total_samples; ++i)
		{
			const auto v = p[i] * gain;
			p[i] = static_cast<int32_t>(v > 2147483647.0 ? 2147483647.0 : (v < -2147483648.0 ? -2147483648.0 : v));
		}

		break;
	}
	default: break;
	}
}

void audio_resampler::resample(const av_frame_ptr& frame, audio_buffer& audio_buffer)
{
	resample(*frame->frm, audio_buffer, frame->time, frame->gen);
}

void audio_resampler::resample(const AVFrame& frame, audio_buffer& audio_buffer, const double time,
                               const int generation)
{
	const auto source_format = frame_audio_info(frame, _stream_info);

	const auto dest_format = audio_buffer.format;
	const auto dest_sample_fmt = to_AVSampleFormat(dest_format.sample_fmt);

	if (!_aud_resampler || source_format != _frame_info || dest_format != _output_info)
	{
		// Set up again in place, so the context in hand is given to swr_alloc_set_opts2 to reuse.
		auto* swr = _aud_resampler.release();

		if (0 == swr_alloc_set_opts2(&swr, dest_format.channel_layout.get(), dest_sample_fmt, dest_format.sample_rate,
		                             source_format.channel_layout.get(), to_AVSampleFormat(source_format.sample_fmt),
		                             source_format.sample_rate, 0, nullptr) &&
		    swr && swr_init(swr) == 0)
		{
			_aud_resampler.reset(swr);
			_frame_info = source_format;
			_output_info = dest_format;
		}
		else if (swr)
		{
			// Leave the cached formats alone so a later frame retries the setup
			// rather than silently dropping every remaining sample.
			swr_free(&swr);
		}
	}

	if (!_aud_resampler)
	{
		return;
	}

	// Use the resolved source format/layout (which may fall back to the stream
	// info) so planarity and the expected plane count match what swr was set up
	// with, even when the frame left format/ch_layout unset.
	const auto is_planar = av_sample_fmt_is_planar(to_AVSampleFormat(source_format.sample_fmt));
	const int planes_expected = is_planar ? static_cast<int>(source_format.channel_count()) : 1;

	auto is_valid = frame.linesize[0] != 0 && frame.extended_data != nullptr;

	for (int i = 0; is_valid && i < planes_expected; ++i)
	{
		is_valid = frame.extended_data[i] != nullptr;
	}

	const auto expected_out_samples = swr_get_out_samples(_aud_resampler.get(), frame.nb_samples);
	const auto out_num_channels = dest_format.channel_count();
	const auto out_sample_size = dest_format.bytes_per_sample();

	uint8_t* planes[AV_NUM_DATA_POINTERS] = {};

	if (!prepare_output(planes, expected_out_samples, dest_format))
	{
		return;
	}

	if (!is_valid)
	{
		// The frame carries no usable sample data - emit the equivalent run of
		// silence so the timeline does not jump.
		const auto silence_size = expected_out_samples * out_num_channels * out_sample_size;
		memset(planes[0], 0, silence_size);
		audio_buffer.append(planes[0], silence_size, time, generation);
		return;
	}

	const auto out_samples = swr_convert(_aud_resampler.get(), planes, expected_out_samples, frame.extended_data,
	                                     frame.nb_samples);

	if (out_samples < 0)
	{
		core::log(__FUNCTION__, "swr_convert failed");
		return;
	}

	if (_gain != 1.0 && out_samples > 0)
	{
		apply_audio_gain(planes[0], out_samples * out_num_channels, dest_sample_fmt, _gain);
	}

	audio_buffer.append(planes[0], out_samples * out_num_channels * out_sample_size, time, generation);
}

av_scaler::~av_scaler() = default;

void av_scaler::scaler_free::operator()(SwsContext* sws) const noexcept
{
	sws_freeContext(sws);
}

void av_scaler::frame_free::operator()(AVFrame* frame) const noexcept
{
	av_frame_free(&frame);
}

namespace
{
	// A whole encoded image is already in memory here, so the AVIOContext reads from the span rather
	// than a file. ffmpeg still probes it, which is what settles the format.
	struct memory_source
	{
		const uint8_t* data = nullptr;
		int64_t size = 0;
		int64_t pos = 0;
	};

	int memory_read(void* opaque, uint8_t* buffer, int wanted)
	{
		auto* const source = static_cast<memory_source*>(opaque);
		const auto available = source->size - source->pos;

		if (available <= 0) return AVERROR_EOF;

		const auto count = std::min(static_cast<int64_t>(wanted), available);
		std::memcpy(buffer, source->data + source->pos, static_cast<size_t>(count));
		source->pos += count;
		return static_cast<int>(count);
	}

	int64_t memory_seek(void* opaque, const int64_t offset, const int whence)
	{
		auto* const source = static_cast<memory_source*>(opaque);

		// The probe asks for the size through this same callback.
		if (whence == AVSEEK_SIZE) return source->size;

		const auto base = whence == SEEK_CUR ? source->pos : whence == SEEK_END ? source->size : 0;
		const auto target = base + offset;

		if (target < 0 || target > source->size) return AVERROR(EINVAL);

		source->pos = target;
		return target;
	}
}

core::surface_ptr av_decode_still(const core::cspan data, const sizei max_dim, const std::string_view extension_hint,
                                  load_diagnostic* const diagnostic)
{
	if (data.data == nullptr || data.size == 0) return {};

	const auto normalized_extension_hint = normalize_still_extension_hint(extension_hint);
	const auto still_can_use_alpha = tga_declares_alpha(data, normalized_extension_hint);

	if (const auto hinted_dimensions = hinted_tga_dimensions(data, normalized_extension_hint);
	    !hinted_dimensions.is_empty() && reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint))
	{
		return {};
	}

	memory_source source{data.data, static_cast<int64_t>(data.size), 0};

	static constexpr int io_buffer_size = core::sixty_four_k;
	auto* const io_buffer = static_cast<uint8_t*>(av_mallocz(io_buffer_size + 16));
	if (!io_buffer) return {};

	auto* pb = avio_alloc_context(io_buffer, io_buffer_size, 0, &source, memory_read, nullptr, memory_seek);

	if (!pb)
	{
		av_free(io_buffer);
		return {};
	}

	auto* fc = avformat_alloc_context();

	if (!fc)
	{
		av_freep(&pb->buffer);
		avio_context_free(&pb);
		return {};
	}

	fc->pb = pb;

	// The probe reads the extension off this name. There is no file to open: pb already holds the
	// bytes, and a format with a signature is found whether or not a name is given.
	const auto probe_name = normalized_extension_hint.empty() ? std::string{}
	                                                          : std::format("image{}", normalized_extension_hint);

	if (avformat_open_input(&fc, probe_name.empty() ? nullptr : probe_name.c_str(), nullptr, nullptr) != 0)
	{
		// open_input frees fc itself on failure, but not the context it was given.
		av_freep(&pb->buffer);
		avio_context_free(&pb);
		if (diagnostic) reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
		return {};
	}

	const core::scope_exit close_input([&fc, &pb]
	{
		avformat_close_input(&fc);
		if (pb) av_freep(&pb->buffer);
		avio_context_free(&pb);
	});

	fc->max_streams = fc->nb_streams;
	const auto opts_stream_count = fc->nb_streams;
	AVDictionary** stream_opts = alloc_stream_probe_options(fc);
	const core::scope_exit free_probe_options([&stream_opts, opts_stream_count]
	{ free_stream_probe_options(&stream_opts, opts_stream_count); });

	if (avformat_find_stream_info(fc, stream_opts) < 0)
	{
		for (unsigned i = 0; i < fc->nb_streams; ++i)
		{
			const auto* const stream = fc->streams[i];
			if (!stream || !stream->codecpar) continue;

			const sizei probed_dimensions{stream->codecpar->width, stream->codecpar->height};
			if (!probed_dimensions.is_empty() &&
			    (reject_over_budget_source(diagnostic, probed_dimensions, "ffmpeg") ||
			     reject_over_budget_codec_working(diagnostic, stream->codecpar->codec_id, probed_dimensions, "ffmpeg")))
			{
				break;
			}
		}

		if (diagnostic && !diagnostic->over_budget)
		{
			reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
		}

		return {};
	}

	const auto stream_index = av_find_best_stream(fc, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	if (stream_index < 0)
	{
		if (diagnostic && !diagnostic->over_budget)
		{
			reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
		}
		return {};
	}

	const auto* const params = fc->streams[stream_index]->codecpar;

	// Every still decoder with a format of its own refuses an over-budget source by returning an
	// empty surface, and an empty surface is exactly what routes a file here - so without this gate
	// the fallback re-decodes what the budget just refused. It is also the only gate the formats
	// ffmpeg alone carries (TGA, SGI, the portable pixmaps, DPX) ever get, because scan_photo reads
	// no header for them and the caller's check is skipped when the geometry is unknown.
	const sizei source_dimensions{params->width, params->height};
	if (reject_over_budget_source(diagnostic, source_dimensions, "ffmpeg")) return {};
	if (reject_over_budget_codec_working(diagnostic, params->codec_id, source_dimensions, "ffmpeg")) return {};

	const auto* const codec = avcodec_find_decoder(params->codec_id);
	if (!codec) return {};

	auto* cc = avcodec_alloc_context3(codec);
	if (!cc) return {};

	const core::scope_exit free_codec([&cc] { avcodec_free_context(&cc); });

	if (avcodec_parameters_to_context(cc, params) < 0) return {};

	// codecpar can understate what the bitstream then asks for, so the ceiling is restated where the
	// decoder itself will enforce it.
	if (const auto max_pixels = codec_pixel_ceiling(params->codec_id); max_pixels > 0) cc->max_pixels = max_pixels;

	if (avcodec_open2(cc, codec, nullptr) != 0)
	{
		if (diagnostic && !diagnostic->over_budget)
		{
			reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
		}
		return {};
	}

	auto* frame = av_frame_alloc();
	auto* packet = av_packet_alloc();

	const core::scope_exit free_av([&frame, &packet]
	{
		if (frame) av_frame_free(&frame);
		if (packet) av_packet_free(&packet);
	});

	if (!frame || !packet) return {};

	// One frame is the whole image. An animation stops at its first, which is the frame the browser
	// and the still viewer both show.
	while (av_read_frame(fc, packet) >= 0)
	{
		const core::scope_exit unref([packet] { av_packet_unref(packet); });

		if (packet->stream_index != stream_index) continue;
		if (avcodec_send_packet(cc, packet) != 0) continue;

		if (avcodec_receive_frame(cc, frame) == 0)
		{
			core::surface_ptr result;
			av_scaler scaler;

			if (scaler.scale_frame(*frame, result, max_dim, 0.0, core::orientation::top_left, {}, still_can_use_alpha))
			{
				return result;
			}

			return {};
		}
	}

	if (diagnostic && !diagnostic->over_budget)
	{
		reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
	}
	return {};
}

// Where a frame's chroma lies. Unsaid, it is left-sited, as MPEG-2's, H.264's, HEVC's and most video's is;
// JPEG and MPEG-1 centre theirs, and FFmpeg's decoders say so for them.
core::chroma_siting av_chroma_siting(const int chroma_location)
{
	switch (chroma_location)
	{
	case AVCHROMA_LOC_CENTER: return core::chroma_siting::center;
	case AVCHROMA_LOC_TOPLEFT: return core::chroma_siting::top_left;
	case AVCHROMA_LOC_TOP: return core::chroma_siting::top;
	case AVCHROMA_LOC_BOTTOMLEFT: return core::chroma_siting::bottom_left;
	case AVCHROMA_LOC_BOTTOM: return core::chroma_siting::bottom;
	default: return core::chroma_siting::left;
	}
}

// swscale's source chroma position for a layout sited so, in luma pixels times 256 from the first luma
// sample. An axis the layout does not subsample keeps swscale's own, -513, which puts chroma with luma:
// any other value there would move it half a pixel. So does a centred one, swscale's default.
static std::pair<int, int> sws_chroma_position(const AVPixelFormat format, const core::chroma_siting siting)
{
	auto across = -513;
	auto down = -513;
	const auto* const desc = av_pix_fmt_desc_get(format);

	if (!desc || (desc->flags & AV_PIX_FMT_FLAG_RGB) != 0) return {across, down};

	if (desc->log2_chroma_w > 0 && core::chroma_shift_x(siting) != 0.0f) across = 0;

	if (desc->log2_chroma_h > 0)
	{
		if (core::chroma_shift_y(siting) > 0.0f) down = 0;
		else if (core::chroma_shift_y(siting) < 0.0f) down = ((1 << desc->log2_chroma_h) - 1) * 256;
	}

	return {across, down};
}

// sws_getCachedContext with the source's chroma where it is sited. A context's chroma position is fixed
// when it is made, and sws_getCachedContext neither sets nor compares it, so this makes the context
// itself, and keeps the one it has only while every input matches.
static SwsContext* cached_scaler(SwsContext* const previous, const int src_w, const int src_h,
                                 const AVPixelFormat src_format, const int dst_w, const int dst_h,
                                 const AVPixelFormat dst_format, const unsigned flags, const core::chroma_siting siting)
{
	const auto [across, down] = sws_chroma_position(src_format, siting);

	if (previous && previous->src_w == src_w && previous->src_h == src_h && previous->src_format == src_format &&
	    previous->dst_w == dst_w && previous->dst_h == dst_h && previous->dst_format == dst_format &&
	    previous->flags == flags && previous->src_h_chr_pos == across && previous->src_v_chr_pos == down)
	{
		return previous;
	}

	auto* stale = previous;
	sws_free_context(&stale);

	auto* sws = sws_alloc_context();
	if (!sws) return nullptr;

	sws->src_w = src_w;
	sws->src_h = src_h;
	sws->src_format = src_format;
	sws->dst_w = dst_w;
	sws->dst_h = dst_h;
	sws->dst_format = dst_format;
	sws->flags = flags;
	sws->src_h_chr_pos = across;
	sws->src_v_chr_pos = down;

	if (sws_init_context(sws, nullptr, nullptr) < 0) sws_free_context(&sws);
	return sws;
}

// swscale defaults to BT.601 limited range for any YUV source, which is wrong for most HD and for
// anything full range, so the signalled matrix has to be pushed into the context explicitly.
static void apply_colorspace_details(SwsContext* scaler, const core::color_space cs)
{
	int colorspace = SWS_CS_ITU601;
	bool full_range = false;

	switch (cs)
	{
	case core::color_space::rec709_limited: colorspace = SWS_CS_ITU709; break;
	case core::color_space::rec709_full:
		colorspace = SWS_CS_ITU709;
		full_range = true;
		break;
	case core::color_space::rec2020_limited: colorspace = SWS_CS_BT2020; break;
	case core::color_space::rec2020_full:
		colorspace = SWS_CS_BT2020;
		full_range = true;
		break;
	case core::color_space::rec601_full: full_range = true; break;
	case core::color_space::rec601_limited:
	default: break;
	}

	const auto* const coefficients = sws_getCoefficients(colorspace);

	// Refused when the source is RGB and there is no matrix to set, which is not an error here.
	sws_setColorspaceDetails(scaler, coefficients, full_range, coefficients, true, 0, 1 << 16, 1 << 16);
}

// PQ and HLG carry light an SDR display cannot show. Drawn as they are, the signal is read as if it
// were SDR: reference white comes out a dull grey and the colours wash out.
static bool is_hdr(const AVFrame& frame)
{
	return frame.color_trc == AVCOL_TRC_SMPTE2084 || frame.color_trc == AVCOL_TRC_ARIB_STD_B67;
}

// What an SDR picture shows as white, in the light PQ and HLG describe: 203 nits, where BT.2408 puts
// HDR reference white.
constexpr double sdr_white_nits = 203.0;

// The brightest light a PQ picture is meant to hold: the content's own measured peak where the file
// records it, else its mastering display's, else the 1000 nits most PQ is graded to.
static double pq_source_peak_nits(const AVFrame& frame)
{
	if (const auto* const sd = av_frame_get_side_data(&frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL))
	{
		const auto* const cll = std::bit_cast<const AVContentLightMetadata*>(sd->data);
		if (cll->MaxCLL > 0) return std::clamp(static_cast<double>(cll->MaxCLL), sdr_white_nits, 10000.0);
	}

	if (const auto* const sd = av_frame_get_side_data(&frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA))
	{
		const auto* const mdm = std::bit_cast<const AVMasteringDisplayMetadata*>(sd->data);

		if (mdm->has_luminance && mdm->max_luminance.num > 0 && mdm->max_luminance.den > 0)
		{
			return std::clamp(av_q2d(mdm->max_luminance), sdr_white_nits, 10000.0);
		}
	}

	return 1000.0;
}

// Everything the mapping reads from a frame. HLG is rendered from its transfer and primaries alone;
// PQ adds the peak its highlights roll off from and what swscale reads of its mastering display.
// HDR10+ per-scene metadata is set aside: a cached cube can only hold the static mapping, and the CPU
// paths must show what the GPU shows.
static std::array<int, 21> tone_map_key(const AVFrame& frame)
{
	std::array<int, 21> key = {};
	key[0] = frame.color_trc;
	key[1] = frame.color_primaries;

	if (frame.color_trc != AVCOL_TRC_SMPTE2084) return key;

	key[2] = static_cast<int>(std::lround(pq_source_peak_nits(frame)));

	if (const auto* const sd = av_frame_get_side_data(&frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA))
	{
		const auto* const mdm = std::bit_cast<const AVMasteringDisplayMetadata*>(sd->data);

		if (mdm->has_luminance)
		{
			key[3] = 1;
			key[4] = mdm->min_luminance.num;
			key[5] = mdm->min_luminance.den;
			key[6] = mdm->max_luminance.num;
			key[7] = mdm->max_luminance.den;
		}

		if (mdm->has_primaries)
		{
			key[8] = 1;

			for (auto i = 0; i < 3; ++i)
			{
				key[9 + i * 4] = mdm->display_primaries[i][0].num;
				key[10 + i * 4] = mdm->display_primaries[i][0].den;
				key[11 + i * 4] = mdm->display_primaries[i][1].num;
				key[12 + i * 4] = mdm->display_primaries[i][1].den;
			}
		}
	}

	return key;
}

static core::tone_map_lut_ptr make_tone_map_lut(const AVFrame& frame)
{
	// 33 samples an axis is the size colour grading uses: fine enough that trilinear blending between
	// samples stays well inside one 8-bit step of the mapping it approximates.
	constexpr int n = 33;

	auto* src = av_frame_alloc();
	auto* dst = av_frame_alloc();
	SwsContext* ctx = sws_alloc_context();

	const core::scope_exit release([&src, &dst, &ctx]
	{
		av_frame_free(&src);
		av_frame_free(&dst);
		sws_free_context(&ctx);
	});

	if (!src || !dst || !ctx) return {};

	// Every R'G'B' signal the YUV matrix can produce, laid out as one picture tagged with the video's
	// own transfer and primaries.
	src->format = AV_PIX_FMT_RGB48LE;
	src->width = n * n;
	src->height = n;
	src->color_trc = frame.color_trc;
	src->color_primaries = frame.color_primaries;
	src->colorspace = AVCOL_SPC_RGB;
	src->color_range = AVCOL_RANGE_JPEG;

	const auto hlg = frame.color_trc == AVCOL_TRC_ARIB_STD_B67;

	if (hlg)
	{
		// HLG describes the scene, and a display renders it for its own peak - which swscale reads from
		// the mastering display, else the 1000-nit HLG reference display. Rendered for 1000 nits and
		// then compressed into SDR white, as PQ is, a phone's HLG lands mostly in the compressed top of
		// the range and is blown out. Named here as SDR white, the display is the one the picture is
		// going to: BT.2100's HLG EOTF at FFmpeg's system gamma below 1000 nits, 1.0, puts the signal's
		// peak on white with highlights already rolled off by HLG's own log segment, and reference
		// white at a quarter of white's light, close to how the platform's own player shows it.
		auto* const display = av_mastering_display_metadata_create_side_data(src);
		if (!display) return {};

		display->has_luminance = 1;
		display->min_luminance = av_make_q(0, 1);
		display->max_luminance = av_make_q(static_cast<int>(sdr_white_nits), 1);
	}
	else if (const auto* const sd = av_frame_get_side_data(&frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA))
	{
		if (auto* const copy = av_frame_new_side_data(src, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA, sd->size))
		{
			memcpy(copy->data, sd->data, sd->size);
		}
	}

	if (av_frame_get_buffer(src, 0) < 0) return {};

	for (auto b = 0; b < n; ++b)
	{
		auto* const row = std::bit_cast<uint16_t*>(src->data[0] + static_cast<ptrdiff_t>(src->linesize[0]) * b);

		for (auto g = 0; g < n; ++g)
		{
			for (auto r = 0; r < n; ++r)
			{
				auto* const px = row + (g * n + r) * 3;
				px[0] = static_cast<uint16_t>(r * 65535 / (n - 1));
				px[1] = static_cast<uint16_t>(g * 65535 / (n - 1));
				px[2] = static_cast<uint16_t>(b * 65535 / (n - 1));
			}
		}
	}

	// swscale takes the signal to light: it decodes PQ, or renders HLG for the display named above, and
	// maps the wide gamut into BT.709 -- colorimetrically, so every light level stays where it was. Its
	// own perceptual tone mapping is not used: it rescales the whole PQ range, which pulls reference
	// white down to a grey darker than the untouched signal shows.
	dst->format = AV_PIX_FMT_RGB48LE;
	dst->width = src->width;
	dst->height = src->height;
	dst->color_trc = AVCOL_TRC_SMPTE2084;
	dst->color_primaries = AVCOL_PRI_BT709;
	dst->colorspace = AVCOL_SPC_RGB;
	dst->color_range = AVCOL_RANGE_JPEG;

	ctx->intent = SWS_INTENT_RELATIVE_COLORIMETRIC;

	if (sws_scale_frame(ctx, dst, src) < 0)
	{
		core::log(__FUNCTION__, "swscale could not map this HDR signal");
		return {};
	}

	const auto source_peak = hlg ? 0.0 : libfiles::pq_from_nits(pq_source_peak_nits(frame));
	const auto target_peak = libfiles::pq_from_nits(sdr_white_nits);

	auto lut = std::make_shared<core::tone_map_lut>();
	lut->size = n;
	lut->rgba.resize(static_cast<size_t>(n) * n * n * 4);

	for (auto b = 0; b < n; ++b)
	{
		const auto* const row = std::bit_cast<const uint16_t*>(dst->data[0] +
		                                                       static_cast<ptrdiff_t>(dst->linesize[0]) * b);

		for (auto i = 0; i < n * n; ++i)
		{
			const auto* const px = row + i * 3;
			const std::array light = {libfiles::pq_to_nits(px[0] / 65535.0), libfiles::pq_to_nits(px[1] / 65535.0),
			                          libfiles::pq_to_nits(px[2] / 65535.0)};

			// PQ is rolled off on luminance, by BT.2390's EETF, with every channel scaled alike so a
			// highlight keeps its hue as it compresses. Luminance is a smooth function of the signal, so the
			// cube's blending between samples follows it; the brightest channel bends along the grey axis,
			// and blended there it would darken every neutral tone. HLG already peaks at white.
			const auto luminance = 0.2126 * light[0] + 0.7152 * light[1] + 0.0722 * light[2];
			const auto mapped = hlg ? luminance
			                        : libfiles::pq_to_nits(libfiles::bt2390_eetf(libfiles::pq_from_nits(luminance),
			                                                                     source_peak, target_peak));
			const auto gain = luminance > 0.0 ? mapped / luminance : 1.0;
			const auto white = std::min(mapped / sdr_white_nits, 1.0);

			std::array<double, 3> relative = {};
			for (auto c = 0; c < 3; ++c) relative[c] = light[c] * gain / sdr_white_nits;

			// A saturated highlight can carry one channel past white while its luminance fits. It is
			// desaturated towards that luminance until it fits, where clipping the channel would shift
			// its hue.
			const auto brightest = std::ranges::max(relative);

			if (brightest > 1.0)
			{
				const auto fit = (1.0 - white) / (brightest - white);
				for (auto& v : relative) v = white + (v - white) * fit;
			}

			auto* const out = lut->rgba.data() + (static_cast<size_t>(b) * n * n + i) * 4;

			// Encoded for BT.1886, the display an SDR video signal is made for, with 203 nits as white.
			for (auto c = 0; c < 3; ++c)
			{
				out[c] = static_cast<uint16_t>(
					std::lround(std::pow(std::clamp(relative[c], 0.0, 1.0), 1.0 / 2.4) * 65535.0));
			}

			out[3] = 0xffff;
		}
	}

	return lut;
}

// The mapping a clip's frames share, generated once per clip rather than per frame: swscale's colour
// management is far too costly to run that often, and a paint must never wait on it.
static core::tone_map_lut_ptr tone_map_lut_for(const AVFrame& frame)
{
	static mutex mutex;
	static std::vector<std::pair<std::array<int, 21>, core::tone_map_lut_ptr>> cache;
	constexpr size_t max_cached = 8;

	const auto key = tone_map_key(frame);

	{
		core::exclusive_lock lock(mutex);
		const auto found = std::ranges::find(cache, key,
		                                     &std::pair<std::array<int, 21>, core::tone_map_lut_ptr>::first);
		if (found != cache.end()) return found->second;
	}

	// Made outside the lock, so two clips opening together do not wait on each other's mapping.
	auto lut = make_tone_map_lut(frame);
	if (!lut) return {};

	core::exclusive_lock lock(mutex);
	if (cache.size() >= max_cached) cache.erase(cache.begin());
	cache.emplace_back(key, lut);
	return lut;
}

// R'G'B' signal rows, three 16-bit samples a pixel, through the cube into packed BGRA.
static void tone_map_rows(const uint16_t* const signal, const sizei extent, const core::tone_map_lut& lut,
                          core::surface& surface_out)
{
	const auto row_samples = static_cast<size_t>(extent.cx) * 3;

	for (auto y = 0; y < extent.cy; ++y)
	{
		lut.apply(signal + row_samples * y, static_cast<size_t>(extent.cx),
		          std::bit_cast<core::color32*>(surface_out.pixels_line(y)));
	}
}

uint16_t* av_scaler::hdr_signal_rows(const sizei extent)
{
	const auto samples = static_cast<size_t>(extent.cx) * 3 * extent.cy;
	if (_hdr_signal.size() < samples) _hdr_signal.resize(samples);
	return _hdr_signal.data();
}

bool av_scaler::convert_hdr(const AVFrame& frame, const core::tone_map_lut& lut, const core::surface_ptr& surface_out,
                            const sizei dimensions_out, const double time, const core::orientation orientation,
                            const bool high_quality)
{
	// The YUV matrix alone, into 16-bit R'G'B' for the cube: the same two steps the renderer takes, so a
	// picture made here matches one the GPU draws.
	_scaler.reset(cached_scaler(_scaler.release(), frame.width, frame.height, static_cast<AVPixelFormat>(frame.format),
	                            dimensions_out.cx, dimensions_out.cy, AV_PIX_FMT_RGB48LE,
	                            high_quality ? SWS_BICUBIC : SWS_BILINEAR, av_chroma_siting(frame.chroma_location)));
	if (!_scaler) return false;

	apply_colorspace_details(_scaler.get(), av_frame_color_space(frame));

	const auto row_samples = static_cast<size_t>(dimensions_out.cx) * 3;
	auto* const signal = hdr_signal_rows(dimensions_out);
	uint8_t* dst_data[4] = {std::bit_cast<uint8_t*>(signal), nullptr, nullptr, nullptr};
	const int dst_stride[4] = {static_cast<int>(row_samples * sizeof(uint16_t)), 0, 0, 0};

	if (sws_scale(_scaler.get(), frame.data, frame.linesize, 0, frame.height, dst_data, dst_stride) !=
	    dimensions_out.cy)
	{
		return false;
	}

	if (!surface_out->alloc(dimensions_out, core::pixel_format::bgrx8, orientation, time)) return false;

	tone_map_rows(signal, dimensions_out, lut, *surface_out);
	return true;
}

bool av_scaler::scale_surface(const core::const_surface_ptr& surface_in, core::surface_ptr& surface_out,
                              const sizei dimensions_out, const bool high_quality)
{
	const auto source_extent = surface_in->dimensions();
	const auto fmt = surface_in->format();
	const auto source_fmt = fmt == core::pixel_format::nv12                                        ? AV_PIX_FMT_NV12
	                        : fmt == core::pixel_format::p010                                      ? AV_PIX_FMT_P010LE
	                        : fmt == core::pixel_format::bgrx8 || fmt == core::pixel_format::bgra8 ? AV_PIX_FMT_BGRA
	                                                                                               : AV_PIX_FMT_NONE;
	if (source_fmt == AV_PIX_FMT_NONE) return false;

	// Planes with a tone map hold HDR signal, which converted directly would read as SDR. They are
	// taken through the cube first, as the renderer takes them.
	if (surface_in->tone_map() && !core::is_packed(fmt))
	{
		const auto mapped = std::make_shared<core::surface>();
		if (!convert_yuv_surface(*surface_in, mapped)) return false;
		return scale_surface(mapped, surface_out, dimensions_out, high_quality);
	}

	// swscale has no RGB->RGB scaler: it converts to planar YUV and back, and a BGRA source carries
	// no chroma subsampling, so libswscale forces SWS_FULL_CHR_H_INT and the scalar
	// yuv2bgra32_full_X_c output converter. Packed surfaces are answered directly instead - by the
	// area filter when this is a reduction, and bilinear when an axis grows.
	if (source_fmt == AV_PIX_FMT_BGRA)
	{
		if (core::area_downscale(surface_in, surface_out, dimensions_out)) return true;
		if (core::bilinear_resize(surface_in, surface_out, dimensions_out)) return true;
	}

	// A reduction averages the source pixels each output pixel covers, as area_downscale does for a packed
	// picture: fast bilinear takes two of them whatever the reduction, and shimmers below half size.
	const auto reduces = dimensions_out.cx < source_extent.cx || dimensions_out.cy < source_extent.cy;
	const auto flags = high_quality ? SWS_BICUBIC : reduces ? SWS_AREA : SWS_FAST_BILINEAR;
	constexpr auto output_fmt = AV_PIX_FMT_BGRA;
	_scaler.reset(cached_scaler(_scaler.release(), source_extent.cx, source_extent.cy, source_fmt, dimensions_out.cx,
	                            dimensions_out.cy, output_fmt, flags, surface_in->chroma_siting()));

	if (_scaler)
	{
		// Without this a full-range JPEG NV12 surface would be converted as limited range here while the
		// GPU sampler converts it as full range, so the same image shifts colour between scales.
		apply_colorspace_details(_scaler.get(), surface_in->color_space());

		surface_out = std::make_shared<core::surface>();
		// YUV carries no alpha, so a converted frame is opaque bgrx8 - flagging it bgra8 would force the
		// software canvas down its per-pixel Porter-Duff path for every draw.
		const auto destination_format = source_fmt == AV_PIX_FMT_BGRA ? fmt : core::pixel_format::bgrx8;

		if (!surface_out->alloc(dimensions_out.cx, dimensions_out.cy, destination_format, surface_in->orientation()))
		{
			surface_out.reset();
			return false;
		}

		surface_out->color_space(surface_in->color_space());

		const auto stride = static_cast<int>(surface_in->stride());
		const auto* const pixels = surface_in->pixels();
		const auto is_yuv = source_fmt == AV_PIX_FMT_NV12 || source_fmt == AV_PIX_FMT_P010LE;
		const uint8_t* src_data[4] = {
			pixels,
			is_yuv ? pixels + static_cast<ptrdiff_t>(stride) * source_extent.cy : nullptr,
			nullptr,
			nullptr,
		};
		const int src_stride[4] = {stride, is_yuv ? stride : 0, 0, 0};

		uint8_t* dst_data[4] = {surface_out->pixels(), nullptr, nullptr, nullptr};
		const int dst_stride[4] = {static_cast<int>(surface_out->stride()), 0, 0, 0};

		const auto scaled = sws_scale(_scaler.get(), src_data, src_stride, 0, source_extent.cy, dst_data, dst_stride);

		return scaled == dimensions_out.cy && is_valid(surface_out);
	}

	return false;
}

bool av_scaler::convert_yuv_surface(const core::surface& surface_in, const core::surface_ptr& surface_out)
{
	const auto source_extent = surface_in.dimensions();
	const auto fmt = surface_in.format();
	const auto source_fmt = fmt == core::pixel_format::nv12   ? AV_PIX_FMT_NV12
	                        : fmt == core::pixel_format::p010 ? AV_PIX_FMT_P010LE
	                                                          : AV_PIX_FMT_NONE;
	if (source_fmt == AV_PIX_FMT_NONE || !surface_out) return false;

	// HDR planes are taken to 16-bit R'G'B' and mapped through their cube with the shader's own
	// arithmetic, so a backend without the shader still shows what the GPU shows.
	const auto& lut = surface_in.tone_map();
	const auto render_fmt = lut ? AV_PIX_FMT_RGB48LE : AV_PIX_FMT_BGRA;

	_scaler.reset(cached_scaler(_scaler.release(), source_extent.cx, source_extent.cy, source_fmt, source_extent.cx,
	                            source_extent.cy, render_fmt, SWS_POINT, surface_in.chroma_siting()));
	if (!_scaler) return false;

	apply_colorspace_details(_scaler.get(), surface_in.color_space());

	if (!surface_out->alloc(source_extent, core::pixel_format::bgrx8, surface_in.orientation(), surface_in.time()))
	{
		return false;
	}
	surface_out->color_space(surface_in.color_space());

	const auto stride = static_cast<int>(surface_in.stride());
	const auto* const y_plane = surface_in.pixels();
	const uint8_t* src_data[4] = {y_plane, y_plane + static_cast<ptrdiff_t>(stride) * source_extent.cy, nullptr,
	                              nullptr};
	const int src_stride[4] = {stride, stride, 0, 0};

	if (!lut)
	{
		uint8_t* dst_data[4] = {surface_out->pixels(), nullptr, nullptr, nullptr};
		const int dst_stride[4] = {static_cast<int>(surface_out->stride()), 0, 0, 0};

		return sws_scale(_scaler.get(), src_data, src_stride, 0, source_extent.cy, dst_data, dst_stride) ==
		       source_extent.cy;
	}

	const auto row_samples = static_cast<size_t>(source_extent.cx) * 3;
	auto* const signal = hdr_signal_rows(source_extent);
	uint8_t* dst_data[4] = {std::bit_cast<uint8_t*>(signal), nullptr, nullptr, nullptr};
	const int dst_stride[4] = {static_cast<int>(row_samples * sizeof(uint16_t)), 0, 0, 0};

	if (sws_scale(_scaler.get(), src_data, src_stride, 0, source_extent.cy, dst_data, dst_stride) != source_extent.cy)
	{
		return false;
	}

	tone_map_rows(signal, source_extent, *lut, *surface_out);
	return true;
}

AVFrame* av_scaler::download(const AVFrame& frame)
{
	auto* result = av_frame_alloc();

	// av_hwframe_transfer_data moves pixels, not properties, and the matrix, range and transfer the
	// conversion needs are properties.
	if (result && av_hwframe_transfer_data(result, &frame, 0) == 0 && av_frame_copy_props(result, &frame) == 0)
	{
		return result;
	}

	// Left as a hardware frame, sws would refuse the pixel format and answer null - a black picture
	// with nothing in the log to attribute it to.
	if (!_hw_download_failure_logged)
	{
		_hw_download_failure_logged = true;
		core::log(__FUNCTION__, "could not download the hardware frame");
	}

	av_frame_free(&result);
	return nullptr;
}

bool av_scaler::convert_frame(const AVFrame& frame, const core::color_space cs, const core::surface_ptr& surface_out,
                              const double time, const core::orientation orientation)
{
	// Without its cube an HDR picture is converted as SDR, as it always was, rather than not at all.
	if (is_hdr(frame))
	{
		if (const auto lut = tone_map_lut_for(frame))
		{
			return convert_hdr(frame, *lut, surface_out, {frame.width, frame.height}, time, orientation, false);
		}
	}

	const sizei src_extent = {frame.width, frame.height};
	const auto source_fmt = static_cast<AVPixelFormat>(frame.format);
	constexpr auto render_fmt = AV_PIX_FMT_BGRA;

	_scaler.reset(cached_scaler(_scaler.release(), src_extent.cx, src_extent.cy, source_fmt, src_extent.cx,
	                            src_extent.cy, render_fmt, SWS_BILINEAR, av_chroma_siting(frame.chroma_location)));

	if (!_scaler) return false;

	apply_colorspace_details(_scaler.get(), cs);

	if (!surface_out->alloc(src_extent, core::pixel_format::bgrx8, orientation, time)) return false;

	uint8_t* data[4] = {surface_out->pixels(), nullptr, nullptr, nullptr};
	const int linesize[4] = {static_cast<int>(surface_out->stride()), 0, 0, 0};

	const auto ret = sws_scale(_scaler.get(), frame.data, frame.linesize, 0, src_extent.cy, data, linesize);

	// alloc does not zero, so a short conversion would publish uninitialised heap below the rows it
	// did convert. The sibling call sites require the full height for the same reason.
	if (ret != src_extent.cy)
	{
		core::log(__FUNCTION__, std::format("sws_scale converted {} of {} rows", ret, src_extent.cy));
		return false;
	}

	return true;
}

bool av_scaler::scale_surface(const av_frame_ptr& frame_in, const core::surface_ptr& surface_out)
{
	return scale_surface(static_cast<const render::video_frame&>(*frame_in), surface_out);
}

bool av_scaler::scale_surface(const render::video_frame& source, const core::surface_ptr& surface_out)
{
	// The application hands the renderers only its own frames, so this is one of them.
	const auto& frame_in = static_cast<const av_frame&>(source);

	// A picture the decode thread already prepared needs copying, or converting out of its planes.
	if (const auto& prepared = frame_in.surface)
	{
		if (!core::is_packed(prepared->format())) return convert_yuv_surface(*prepared, surface_out);
		if (!surface_out->alloc(prepared->dimensions(), prepared->format(), prepared->orientation(), prepared->time()))
		{
			return false;
		}

		const auto row_bytes = std::min(surface_out->stride(), prepared->stride());

		for (auto y = 0; y < prepared->dimensions().cy; ++y)
		{
			memcpy(surface_out->pixels_line(y), prepared->pixels_line(y), row_bytes);
		}

		return true;
	}

	const AVFrame* frame = frame_in.frm;
	AVFrame* downloaded = nullptr;
	const core::scope_exit free_downloaded([&downloaded] { av_frame_free(&downloaded); });

	if (frame->hw_frames_ctx)
	{
		downloaded = download(*frame);
		if (!downloaded) return false;
		frame = downloaded;
	}

	return convert_frame(*frame, av_frame_color_space(*frame), surface_out, frame_in.time, frame_in.orientation);
}

// NV12 and P010 are one allocation: the full-height luma plane, then the half-height interleaved
// chroma plane at stride * height. These copy a decoder's 4:2:0 planes into that layout, in the surface
// they are given.
static core::surface_ptr copy_to_nv12(const AVFrame& frame, const core::color_space cs, const double time,
                                      const core::orientation orientation, core::surface_ptr result)
{
	if (!result || !result->alloc(frame.width, frame.height, core::pixel_format::nv12, orientation, time)) return {};
	result->color_space(cs);
	result->chroma_siting(av_chroma_siting(frame.chroma_location));

	const auto width = static_cast<size_t>(frame.width);
	const auto stride = static_cast<ptrdiff_t>(result->stride());
	auto* const luma = result->pixels();
	auto* const chroma = luma + stride * frame.height;

	for (auto y = 0; y < frame.height; ++y)
	{
		memcpy(luma + stride * y, frame.data[0] + static_cast<ptrdiff_t>(frame.linesize[0]) * y, width);
	}

	for (auto y = 0; y < frame.height / 2; ++y)
	{
		auto* const dst = chroma + stride * y;

		if (frame.format == AV_PIX_FMT_NV12)
		{
			memcpy(dst, frame.data[1] + static_cast<ptrdiff_t>(frame.linesize[1]) * y, width);
			continue;
		}

		const auto* const u = frame.data[1] + static_cast<ptrdiff_t>(frame.linesize[1]) * y;
		const auto* const v = frame.data[2] + static_cast<ptrdiff_t>(frame.linesize[2]) * y;

		for (size_t x = 0; x < width / 2; ++x)
		{
			dst[x * 2] = u[x];
			dst[x * 2 + 1] = v[x];
		}
	}

	return result;
}

// P010 keeps its 10 bits at the top of each 16-bit sample, where a decoder's planar 10-bit output
// keeps them at the bottom.
static core::surface_ptr copy_to_p010(const AVFrame& frame, const core::color_space cs, const double time,
                                      const core::orientation orientation, core::surface_ptr result)
{
	if (!result || !result->alloc(frame.width, frame.height, core::pixel_format::p010, orientation, time)) return {};
	result->color_space(cs);
	result->chroma_siting(av_chroma_siting(frame.chroma_location));

	const auto width = static_cast<size_t>(frame.width);
	const auto stride = static_cast<ptrdiff_t>(result->stride());
	auto* const luma = result->pixels();
	auto* const chroma = luma + stride * frame.height;
	const auto already_p010 = frame.format == AV_PIX_FMT_P010LE;

	for (auto y = 0; y < frame.height; ++y)
	{
		const auto* const src = std::bit_cast<const uint16_t*>(frame.data[0] +
		                                                       static_cast<ptrdiff_t>(frame.linesize[0]) * y);
		auto* const dst = std::bit_cast<uint16_t*>(luma + stride * y);

		if (already_p010) memcpy(dst, src, width * 2);
		else
			for (size_t x = 0; x < width; ++x) dst[x] = static_cast<uint16_t>(src[x] << 6);
	}

	for (auto y = 0; y < frame.height / 2; ++y)
	{
		auto* const dst = std::bit_cast<uint16_t*>(chroma + stride * y);

		if (already_p010)
		{
			memcpy(dst, frame.data[1] + static_cast<ptrdiff_t>(frame.linesize[1]) * y, width * 2);
			continue;
		}

		const auto* const u = std::bit_cast<const uint16_t*>(frame.data[1] +
		                                                     static_cast<ptrdiff_t>(frame.linesize[1]) * y);
		const auto* const v = std::bit_cast<const uint16_t*>(frame.data[2] +
		                                                     static_cast<ptrdiff_t>(frame.linesize[2]) * y);

		for (size_t x = 0; x < width / 2; ++x)
		{
			dst[x * 2] = static_cast<uint16_t>(u[x] << 6);
			dst[x * 2 + 1] = static_cast<uint16_t>(v[x] << 6);
		}
	}

	return result;
}

core::surface_ptr av_scaler::presentable_surface(const AVFrame& frame_in, const double time,
                                                 const core::orientation orientation)
{
	const AVFrame* frame = &frame_in;
	AVFrame* downloaded = nullptr;
	const core::scope_exit free_downloaded([&downloaded] { av_frame_free(&downloaded); });

	if (frame->hw_frames_ctx)
	{
		downloaded = download(*frame);
		if (!downloaded) return {};
		frame = downloaded;
	}

	const auto cs = av_frame_color_space(*frame);
	const auto format = static_cast<AVPixelFormat>(frame->format);

	// The YUV textures are 4:2:0 at an even size: D3D11 refuses NV12 and P010 any other way.
	const auto even = frame->width > 0 && frame->height > 0 && frame->width % 2 == 0 && frame->height % 2 == 0;

	if (render::yuv_textures_enabled && even)
	{
		// HDR planes go up only as P010 with the cube that maps them to SDR. Without a cube, for the
		// rare 8-bit HDR stream, or on a device that samples no P010, the picture is tone mapped here,
		// into BGRA, instead.
		const auto hdr = is_hdr(*frame);
		core::surface_ptr planes;

		if (format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P || format == AV_PIX_FMT_NV12)
		{
			if (!hdr) planes = copy_to_nv12(*frame, cs, time, orientation, reusable_surface());
		}
		else if ((format == AV_PIX_FMT_YUV420P10LE || format == AV_PIX_FMT_P010LE) && render::p010_textures_enabled)
		{
			const auto lut = hdr ? tone_map_lut_for(*frame) : core::tone_map_lut_ptr{};

			if (!hdr || lut)
			{
				planes = copy_to_p010(*frame, cs, time, orientation, reusable_surface());
				if (planes) planes->tone_map(lut);
			}
		}

		if (planes) return planes;
	}

	auto result = reusable_surface();
	return convert_frame(*frame, cs, result, time, orientation) ? result : nullptr;
}

core::surface_ptr av_scaler::reusable_surface()
{
	for (const auto& s : _presentation_surfaces)
	{
		// Held here alone: nothing else can reach it again. The fence orders the writes about to be made after
		// the reads of whichever thread let it go last.
		if (s.use_count() == 1)
		{
			std::atomic_thread_fence(std::memory_order_acquire);
			// Written over as a new one would be; alloc resets the rest.
			s->color_space(color_space::rec601_limited);
			return s;
		}
	}

	auto result = std::make_shared<core::surface>();

	// As many as the read-ahead queue can hold, the picture on screen and the one being made. Past that a
	// picture is allocated as before and freed once it is done with.
	if (_presentation_surfaces.size() < av_read_ahead_max_frames + 2) _presentation_surfaces.push_back(result);
	return result;
}

bool av_scaler::scale_frame(const AVFrame& frame, core::surface_ptr& surface, const sizei max_dim, const double time,
                            const core::orientation orientation, const av_rational container_sar,
                            const bool preserve_alpha, const AVFrame* const previous, const bool second_field)
{
	// Scaled as it is, an interlaced frame shows the motion between its two fields as combs along every edge
	// that moved, so the field wanted is made whole first.
	if (av_is_interlaced(frame) && av_can_deinterlace(frame.format))
	{
		if (!_progressive) _progressive.reset(av_frame_alloc());

		if (_progressive && av_deinterlace_field(frame, previous, second_field, *_progressive))
		{
			return scale_frame(*_progressive, surface, max_dim, time, orientation, container_sar, preserve_alpha);
		}
	}

	bool success = false;
	const auto fmt = static_cast<AVPixelFormat>(frame.format);
	const sizei src_dims(frame.width, frame.height);

	// Correct for the pixel (sample) aspect ratio so anamorphic / non-square-pixel
	// video is scaled to its display shape rather than the stored frame shape (#78).
	auto disp_dims = src_dims;
	auto sar = frame.sample_aspect_ratio;

	// A pasp box in an MP4 reaches AVStream::sample_aspect_ratio only, so a file whose bitstream
	// VUI carries no aspect ratio hands the decoder a square-pixel frame the container contradicts.
	if (sar.num == 0 || sar.den == 0 || sar.num == sar.den)
	{
		sar = {container_sar.num, container_sar.den};
	}

	if (sar.num > 0 && sar.den > 0 && sar.num != sar.den && frame.width > 0 && frame.height > 0)
	{
		const auto w = static_cast<int64_t>(frame.width);
		disp_dims.cy = static_cast<int>(
			core::mul_div(w, static_cast<int64_t>(sar.den) * frame.height, static_cast<int64_t>(sar.num) * w));
	}

	const auto dst_dims = core::scale_dimensions(disp_dims, max_dim);

	if (is_hdr(frame))
	{
		if (const auto lut = tone_map_lut_for(frame))
		{
			surface = std::make_shared<core::surface>();
			if (convert_hdr(frame, *lut, surface, dst_dims, time, orientation, true)) return true;
			surface.reset();
			return false;
		}
	}

	_scaler.reset(cached_scaler(_scaler.release(), src_dims.cx, src_dims.cy, fmt, dst_dims.cx, dst_dims.cy,
	                            AV_PIX_FMT_BGRA, SWS_BICUBIC, av_chroma_siting(frame.chroma_location)));

	if (_scaler)
	{
		apply_colorspace_details(_scaler.get(), av_frame_color_space(frame));

		surface = std::make_shared<core::surface>();

		const auto destination_format = preserve_alpha && av_frame_uses_alpha(frame) ? core::pixel_format::bgra8
		                                                                             : core::pixel_format::bgrx8;

		if (!surface->alloc(dst_dims.cx, dst_dims.cy, destination_format, orientation, time))
		{
			surface.reset();
			return false;
		}

		uint8_t* data[4] = {(surface->pixels()), nullptr, nullptr, nullptr};
		const int linesize[4] = {static_cast<int>(surface->stride()), 0, 0, 0};

		success = sws_scale(_scaler.get(), frame.data, frame.linesize, 0, src_dims.cy, data, linesize) == dst_dims.cy;

		if (!success)
		{
			core::log(__FUNCTION__, "sws_scale failed");
		}
	}

	return success;
}

void av_session::process_io(const std::function<void()>& wake_video, const std::function<void()>& wake_audio)
{
	// The open-time snapshots, not the decoder: these are read before the lock is taken.
	const auto has_audio = _has_audio.load();
	const auto has_video = _has_video.load();
	const auto video_stream = _video_stream_id.load();
	const auto audio_stream = _audio_stream_id.load();
	const auto subtitle_stream = _subtitle_stream_id.load();
	auto loop_iteration = 0;

	// Lines near the playhead are rasterised here, on the read thread, so the UI thread only uploads them.
	// This runs in a destructor, where a throw terminates the process; a line that fails stays unshown.
	const core::scope_exit prepare_subtitles([this, function = __FUNCTION__]
	{
		try
		{
			_subtitles.prepare(pos(core::now()));
		}
		catch (const std::exception& e)
		{
			core::log_once(function, e.what());
		}
	});

	while ((has_audio && _audio_packets.should_receive()) || (has_video && _video_packets.should_receive()))
	{
		// The condition above is an OR, so a queue that never drains keeps the loop alive.
		// The ceiling is what stops the other stream buffering the rest of the file.
		if ((has_video && _video_packets.is_full()) || (has_audio && _audio_packets.is_full()))
		{
			break;
		}

		core::shared_lock lock(_decoder_rw);
		const auto packet = _decoder.read_packet();

		if (packet)
		{
			if (packet->eof)
			{
				// Push a stream-tagged EOF marker to each queue so receive_frames can
				// flush (drain) the matching decoder's buffered tail before signalling
				// end of stream.
				if (has_video)
				{
					auto vp = std::make_shared<av_packet>();
					vp->eof = true;
					vp->seek_ver = _seek_gen;
					vp->pkt->stream_index = video_stream;
					_video_packets.push(vp);
				}

				if (has_audio)
				{
					auto ap = std::make_shared<av_packet>();
					ap->eof = true;
					ap->seek_ver = _seek_gen;
					ap->pkt->stream_index = audio_stream;
					_audio_packets.push(ap);
				}

				wake_audio();
				wake_video();
				break;
			}
			if (has_video && packet->pkt->stream_index == video_stream)
			{
				packet->seek_ver = _seek_gen;
				_video_packets.push(packet);
				wake_video();
			}
			else if (has_audio && packet->pkt->stream_index == audio_stream)
			{
				packet->seek_ver = _seek_gen;
				_audio_packets.push(packet);
				wake_audio();
			}
			else if (subtitle_stream >= 0 && packet->pkt->stream_index == subtitle_stream)
			{
				// Cheap enough to decode as it is read; only its rasterising waits for the playhead.
				for (auto& e : _decoder.decode_subtitle(packet, _seek_gen))
				{
					if (!e.text && e.images.empty()) _subtitles.end_open(e.start);
					else _subtitles.add(std::move(e));
				}
			}
		}
		else
		{
			break;
		}

		if (_state == av_play_state::closed || platform::is_closing() || ++loop_iteration > max_loop_iteration)
		{
			break;
		}
	}
}

void av_format_decoder::receive_available_frames(AVCodecContext* const ctx, av_pts_correction& pts,
                                                 const av_rational base, const int64_t start, const int seek_gen,
                                                 av_frame_queue& frames)
{
	const AVRational time_base{base.num, base.den};

	for (;;)
	{
		auto frame = std::make_shared<av_frame>();

		if (avcodec_receive_frame(ctx, frame->frm) != 0)
		{
			break;
		}

		update_orientation(frame->frm);

		frame->gen = seek_gen;
		frame->time = calc_duration(pts.guess(frame->frm->best_effort_timestamp, frame->frm->pts, frame->frm->pkt_dts,
		                                      frame->frm->duration),
		                            time_base, start);
		frame->orientation = calc_orientation();

		if (ctx == _video_context.get())
		{
			// An interlaced frame is two pictures, shown in turn as the camera took them.
			if (auto second = prepare_fields(*frame, base))
			{
				frames.push(std::move(frame));
				frames.push(std::move(second));
				continue;
			}

			prepare_for_presentation(*frame);
		}

		frames.push(std::move(frame));
	}
}

// The hardware surface layouts a renderer has found it cannot share - an unsampled P010, a layout the shaders
// do not sample, a share the driver refuses - indexed by AVPixelFormat, with the last slot for a layout no
// frame names. Kept per layout, so one such stream does not send every later video through system memory.
// The driver does not change its mind within a run, so neither does this.
static std::array<std::atomic<bool>, AV_PIX_FMT_NB + 1> g_cpu_video_formats{};

static std::atomic<bool>& cpu_video_format(const int surface_format)
{
	return g_cpu_video_formats[surface_format >= 0 && surface_format < AV_PIX_FMT_NB ? surface_format : AV_PIX_FMT_NB];
}

void av_request_cpu_video_frames(const int surface_format)
{
	if (!cpu_video_format(surface_format).exchange(true))
	{
		const auto* const name = av_get_pix_fmt_name(static_cast<AVPixelFormat>(surface_format));
		core::log(__FUNCTION__,
		          std::format("{} hardware frames will be downloaded on the decode thread", name ? name : "unnamed"));
	}
}

core::const_surface_ptr av_frame_surface(const av_frame_ptr& f)
{
	return f ? f->surface : nullptr;
}

render::video_frame_ptr av_video_frame(const av_frame_ptr& f)
{
	return f;
}

void av_format_decoder::prepare_for_presentation(av_frame& frame)
{
	if (frame.frm->hw_frames_ctx && !cpu_video_format(hw_surface_format(*frame.frm)))
	{
		// Shared with the renderer as it is, so only its tone mapping is made here.
		if (is_hdr(*frame.frm)) frame.tone_map = tone_map_lut_for(*frame.frm);
		return;
	}

	if (!_presentation_scaler) _presentation_scaler = std::make_unique<av_scaler>();

	auto surface = _presentation_scaler->presentable_surface(*frame.frm, frame.time, frame.orientation);
	if (!surface) return;

	frame.surface = std::move(surface);
	av_frame_unref(frame.frm);
}

av_frame_ptr av_format_decoder::prepare_fields(av_frame& frame, const av_rational base)
{
	auto* const decoded = frame.frm;
	const auto interlaced = av_is_interlaced(*decoded);

	// What moved is measured against the frame before, which a seek or a progressive stretch leaves nothing to
	// say about.
	if (frame.gen != _field_history_gen || !interlaced)
	{
		_field_history.reset();
		_field_history_gen = frame.gen;
	}

	if (!interlaced) return {};

	if (!_presentation_scaler) _presentation_scaler = std::make_unique<av_scaler>();

	// The fields are made on the CPU, so a hardware frame comes into memory first.
	AVFrame* downloaded = nullptr;
	const core::scope_exit free_downloaded([&downloaded] { av_frame_free(&downloaded); });
	const AVFrame* source = decoded;

	if (decoded->hw_frames_ctx)
	{
		downloaded = _presentation_scaler->download(*decoded);
		if (!downloaded) return {};
		source = downloaded;
	}

	if (!av_can_deinterlace(source->format)) return {};

	AVFrame* picture = av_frame_alloc();
	const core::scope_exit free_picture([&picture] { av_frame_free(&picture); });
	if (!picture) return {};

	const auto* const previous = _field_history ? _field_history->frm : nullptr;
	auto second = std::make_shared<av_frame>();
	second->gen = frame.gen;
	second->time = frame.time + field_period(*decoded, base);
	second->orientation = frame.orientation;

	core::surface_ptr surfaces[2];

	for (auto field = 0; field < 2; ++field)
	{
		const auto& target = field == 0 ? frame : *second;
		if (!av_deinterlace_field(*source, previous, field == 1, *picture)) return {};

		surfaces[field] = _presentation_scaler->presentable_surface(*picture, target.time, target.orientation);
		if (!surfaces[field]) return {};
	}

	frame.surface = std::move(surfaces[0]);
	second->surface = std::move(surfaces[1]);

	// Kept for the next frame's fields: in memory, as they are made from it.
	_field_history = std::make_shared<av_frame>();

	if (downloaded) av_frame_move_ref(_field_history->frm, downloaded);
	else av_frame_ref(_field_history->frm, decoded);

	av_frame_unref(decoded);
	return second;
}

double av_format_decoder::field_period(const AVFrame& frame, const av_rational base) const
{
	if (frame.duration > 0 && base.num > 0 && base.den > 0)
	{
		return static_cast<double>(frame.duration) * base.num / base.den / 2.0;
	}

	// The average rate counts frames; the rate FFmpeg guesses may count fields.
	if (const auto rate = video_average_frame_rate(); rate > 0) return 0.5 / rate;
	return 0.5 / 25.0;
}

void av_format_decoder::receive_frames(av_packet_queue& packets, av_frame_queue& frames)
{
	av_packet_ptr packet;

	if (!packets.pop(packet))
	{
		return;
	}

	AVCodecContext* c = nullptr;
	av_pts_correction* pts = nullptr;
	av_rational base;
	int64_t start = AV_NOPTS_VALUE;
	const auto si = packet->pkt->stream_index;
	const auto* stream_name = "unknown stream";

	if (si == _video_stream_index)
	{
		c = _video_context.get();
		pts = &_pts_vid;
		base = _video_base;
		start = _video_start_time;
		stream_name = "video stream";
	}
	else if (si == _audio_stream_index)
	{
		c = _audio_context.get();
		pts = &_pts_aud;
		base = _audio_base;
		start = _audio_start_time;
		stream_name = "audio stream";
	}

	const auto seek_gen = packet->seek_ver;

	if (packet->eof)
	{
		if (c)
		{
			// Drain the decoder so frames it still holds (codecs such as AAC delay
			// output) are emitted rather than dropped - that lost tail is what cut the
			// sound short at the end - then push an EOF marker for the output path to
			// follow with silence.
			avcodec_send_packet(c, nullptr);
			receive_available_frames(c, *pts, base, start, seek_gen, frames);
			avcodec_flush_buffers(c); // reset for a later seek / replay
			if (c == _video_context.get()) _field_history.reset();
		}

		auto eof_frame = std::make_shared<av_frame>();
		eof_frame->eof = true;
		eof_frame->gen = seek_gen;
		frames.push(std::move(eof_frame));
		return;
	}

	if (!c)
	{
		return;
	}

	if (packet->is_empty())
	{
		// A seek queues an empty packet as a flush marker: drop the frames decoded
		// for the old position and reset the decoder and timestamp estimator.
		frames.clear();
		pts->clear();
		avcodec_flush_buffers(c);
		if (c == _video_context.get()) _field_history.reset();
		core::trace(std::format("av_format_decoder::receive_frames avcodec_flush_buffers {}", stream_name));
		return;
	}

	// The decoder refuses a new packet with EAGAIN while it still has output
	// buffered, so alternate sending and draining until it takes the packet. The
	// iteration cap keeps a misbehaving decoder from spinning this thread forever.
	for (int attempt = 0; attempt < 64; ++attempt)
	{
		const auto send_res = try_avcodec_send_packet(c, packet->pkt);

		if (send_res != 0 && send_res != AVERROR(EAGAIN))
		{
			break;
		}

		receive_available_frames(c, *pts, base, start, seek_gen, frames);

		if (send_res == 0)
		{
			break;
		}
	}
}

void av_session::state(const av_play_state new_state)
{
	if (_state.exchange(new_state) != new_state)
	{
		_host.invalidate_view(view_invalid::view_layout | view_invalid::screen_saver | view_invalid::app_layout |
		                      view_invalid::media_elements | view_invalid::command_state);
	}
}

void av_session::seek(const double pos, const bool scrubbing, const bool force)
{
	const auto was_scrubbing = _scrubbing.exchange(scrubbing);

	if (should_coalesce_seek_request(_last_seek, pos, _pending_time_sync, was_scrubbing, scrubbing, force))
	{
		// Merged: the decoder walks on from where the earlier request put it, and the presenter
		// settles onto this position instead of that one. Dropping the request outright left a
		// stopped trim handle's preview a frame or two away from the handle.
		_last_seek = pos;
		return;
	}

	{
		core::shared_lock lock(_decoder_rw);

		if (_decoder.seek(pos))
		{
			_video_packets.clear();
			_audio_packets.clear();
			_video_frames.clear();
			_audio_frames.clear();

			if (_decoder.has_video())
			{
				auto packet = std::make_shared<av_packet>();
				packet->pkt->stream_index = _decoder._video_stream_index;
				_video_packets.push(packet);
			}

			if (_decoder.has_audio())
			{
				auto packet = std::make_shared<av_packet>();
				packet->pkt->stream_index = _decoder._audio_stream_index;
				_audio_packets.push(packet);
			}

			_seek_gen += 1;
			// The stream's lines are read again from the new position; a sidecar's are all still here.
			_decoder.flush_subtitles();
			_subtitles.drop_older_than(_seek_gen);
			// Published before _pending_time_sync, which is what tells pos() to use it.
			_last_seek = pos;
			_pending_time_sync = true;
			_reset_time_offset = !_decoder.has_audio(); // && !scrubbing;
			_settling = true;
			_audio_eof_handled = false;
			_video_eof_handled = false;
		}
	}
}

uint32_t audio_info_t::bytes_per_second() const
{
	return bytes_per_sample() * channel_count() * sample_rate;
}

uint32_t audio_info_t::channel_count() const
{
	if (!channel_layout) return 0;
	return channel_layout->nb_channels;
}

uint32_t audio_info_t::bytes_per_sample() const
{
	return av_get_bytes_per_sample(to_AVSampleFormat(sample_fmt));
}

bool operator==(const audio_info_t& lhs, const audio_info_t& rhs)
{
	if (lhs.sample_rate != rhs.sample_rate || lhs.sample_fmt != rhs.sample_fmt)
	{
		return false;
	}

	if (lhs.channel_layout == nullptr && rhs.channel_layout == nullptr)
	{
		return true;
	}

	if (lhs.channel_layout == nullptr || rhs.channel_layout == nullptr)
	{
		return false;
	}

	return av_channel_layout_compare(lhs.channel_layout.get(), rhs.channel_layout.get()) == 0;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Lossless edits. A file's own packets go into a new file - of its own format, or an MP4 - so nothing is decoded
// or encoded: a trim is a run of packets from a key frame, removing sound leaves streams out, and a
// turn changes the track matrix the container declares.

std::function<bool(uint64_t position)> test_remux_read_fails;

namespace
{
	struct edit_muxer
	{
		std::string_view extension;
		std::string_view muxer;
	};

	// Every extension Edit writes, and the muxer that writes it. A file is written back in its own format: a .mov
	// by the QuickTime muxer and an .m4a by the iPod one, as such files are made; any other is copied as an MP4.
	// clang-format off
	constexpr edit_muxer edit_muxers[] = {
		{"mov", "mov"}, {"qt", "mov"},
		{"mp4", "mp4"}, {"m4v", "mp4"}, {"mp4v", "mp4"},
		{"3gp", "3gp"}, {"3gpp", "3gp"}, {"3g2", "3g2"}, {"3gp2", "3g2"},
		{"m4a", "ipod"}, {"m4b", "ipod"}, {"m4r", "ipod"}, {"mp4a", "ipod"},
		{"mkv", "matroska"}, {"mk3d", "matroska"}, {"mka", "matroska"}, {"webm", "webm"},
		{"ts", "mpegts"}, {"m2t", "mpegts"}, {"m2ts", "mpegts"}, {"mts", "mpegts"},
		{"avi", "avi"},
		{"wmv", "asf"}, {"wma", "asf"}, {"asf", "asf"},
		{"flv", "flv"},
		{"mp3", "mp3"},
		{"aac", "adts"},
		{"flac", "flac"},
		{"ogg", "ogg"}, {"ogv", "ogg"}, {"oga", "oga"}, {"opus", "opus"},
		{"wav", "wav"},
		{"aif", "aiff"}, {"aiff", "aiff"}, {"aifc", "aiff"},
	};
	// clang-format on

	// The name a save dialog gives each format: its own, which is not translated.
	std::string_view format_name(const std::string_view muxer)
	{
		// clang-format off
		constexpr std::pair<std::string_view, std::string_view> names[] = {
			{"mov", "QuickTime"}, {"mp4", "MP4"}, {"3gp", "3GP"}, {"3g2", "3G2"}, {"ipod", "MPEG-4 Audio"},
			{"matroska", "Matroska"}, {"webm", "WebM"}, {"mpegts", "MPEG-TS"}, {"avi", "AVI"},
			{"asf", "Windows Media"}, {"flv", "Flash Video"}, {"mp3", "MP3"}, {"adts", "AAC"}, {"flac", "FLAC"},
			{"ogg", "Ogg"}, {"oga", "Ogg"}, {"opus", "Opus"}, {"wav", "WAV"}, {"aiff", "AIFF"},
		};
		// clang-format on

		for (const auto& [m, name] : names)
		{
			if (m == muxer) return name;
		}

		return muxer;
	}

	// The ISO base media family: an edit list hides what a trimmed copy keeps before its start.
	bool is_iso_media_muxer(const std::string_view muxer)
	{
		return muxer == "mov" || muxer == "mp4" || muxer == "3gp" || muxer == "3g2" || muxer == "ipod";
	}

	// Where a track's matrix turns the picture for every player. Matroska can say so too, but few honour it.
	bool turns_in_muxer(const std::string_view muxer)
	{
		return is_iso_media_muxer(muxer) && muxer != "ipod";
	}

	// Whether the copy writes every tag as a QuickTime metadata key, which is the only way it keeps a phone's -
	// the place, the camera, a Live Photo's pairing.
	bool writes_quicktime_keys(const std::string_view muxer, const AVDictionary* const metadata)
	{
		return is_iso_media_muxer(muxer) &&
		       av_dict_get(metadata, "com.apple.quicktime.", nullptr, AV_DICT_IGNORE_SUFFIX) != nullptr;
	}

	// Where a copy writes a cover back. MP4's is in the iTunes tags, which a copy writing QuickTime keys has no
	// place for, as QuickTime's and 3GP's own tags never do; Matroska keeps it as the attachment it was.
	bool holds_cover_art(const std::string_view muxer, const AVDictionary* const metadata)
	{
		if (muxer == "mp4" || muxer == "ipod" || muxer == "3g2") return !writes_quicktime_keys(muxer, metadata);
		return muxer == "mp3" || muxer == "flac" || muxer == "matroska";
	}

	bool is_attached_picture(const AVStream* const stream)
	{
		return (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
	}

	// Whether the copy keeps a stream: its writer has to know the codec. An attachment, such as a subtitle's
	// font, is kept by Matroska alone, an attached picture only where the copy writes a cover, and a stream
	// FFmpeg could not name never. `metadata` is the source's own tags, which decide how an MP4 is tagged.
	bool muxer_keeps(const AVOutputFormat* const format, const std::string_view muxer, const AVStream* const stream,
	                 const AVDictionary* const metadata)
	{
		const auto* const par = stream->codecpar;

		if (par->codec_type == AVMEDIA_TYPE_ATTACHMENT)
		{
			return muxer == "matroska" &&
			       (par->codec_id != AV_CODEC_ID_NONE || av_dict_get(stream->metadata, "mimetype", nullptr, 0));
		}

		if (par->codec_id == AV_CODEC_ID_NONE) return false;
		if (is_attached_picture(stream)) return stream->attached_pic.size > 0 && holds_cover_art(muxer, metadata);

		// A negative answer is a muxer that cannot say, and writing the header then judges.
		return avformat_query_codec(format, par->codec_id, FF_COMPLIANCE_NORMAL) != 0;
	}

	// An attached image as Matroska holds it: an attachment whose bytes are its stream's extradata, under the
	// name and type it had. One with no name, which Matroska requires, is given the name a cover goes by.
	bool as_matroska_attachment(AVStream* const os, const AVStream* const st)
	{
		const auto& picture = st->attached_pic;
		auto* const par = os->codecpar;
		av_freep(&par->extradata);
		par->extradata_size = 0;

		par->extradata = static_cast<uint8_t*>(
			av_mallocz(static_cast<size_t>(picture.size) + AV_INPUT_BUFFER_PADDING_SIZE));
		if (!par->extradata) return false;

		std::memcpy(par->extradata, picture.data, static_cast<size_t>(picture.size));
		par->extradata_size = picture.size;
		par->codec_type = AVMEDIA_TYPE_ATTACHMENT;
		par->codec_tag = 0;
		os->disposition = 0;

		if (!av_dict_get(os->metadata, "filename", nullptr, 0))
		{
			const auto* const name = par->codec_id == AV_CODEC_ID_PNG    ? "cover.png"
			                         : par->codec_id == AV_CODEC_ID_GIF  ? "cover.gif"
			                         : par->codec_id == AV_CODEC_ID_TIFF ? "cover.tif"
			                                                             : "cover.jpg";
			av_dict_set(&os->metadata, "filename", name, 0);
		}

		return true;
	}

	// The tag the source declares is kept wherever this muxer reads it back as the same codec - an HEVC
	// QuickTime's hvc1, which Apple's players need, rather than the hev1 FFmpeg would choose.
	bool keeps_codec_tag(const AVOutputFormat* const format, const AVCodecParameters* const par)
	{
		unsigned int tag = 0;
		return !format->codec_tag || av_codec_get_id(format->codec_tag, par->codec_tag) == par->codec_id ||
		       !av_codec_get_tag2(format->codec_tag, par->codec_id, &tag);
	}

	std::string describe_dropped_stream(const AVStream* const stream)
	{
		const auto* const par = stream->codecpar;
		std::string codec;

		if (par->codec_id != AV_CODEC_ID_NONE)
		{
			codec = avcodec_get_name(par->codec_id);
		}
		else if (par->codec_tag != 0)
		{
			char fourcc[AV_FOURCC_MAX_STRING_SIZE] = {};
			codec = core::trim(av_fourcc_make_string(fourcc, par->codec_tag));
		}

		const auto* const kind = is_attached_picture(stream) ? "cover art" : av_get_media_type_string(par->codec_type);
		const std::string_view kind_name = kind ? kind : "stream";
		return codec.empty() ? std::string(kind_name) : std::format("{} ({})", kind_name, codec);
	}

	// A display matrix applies to a row vector, (x y 1) M, so a further clockwise quarter turn R follows it:
	// M R, with R = [0 1; -1 0] on the linear part. The translation is chosen again so the turned picture
	// lies in the positive quadrant, as QuickTime writes it; players read the turn from the linear part.
	std::array<int32_t, 9> turned_display_matrix(const AVStream* const stream, const int quarter_turns)
	{
		std::array<int32_t, 9> m{0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000};
		const auto* const side = av_packet_side_data_get(stream->codecpar->coded_side_data,
		                                                 stream->codecpar->nb_coded_side_data,
		                                                 AV_PKT_DATA_DISPLAYMATRIX);
		if (side && side->size >= sizeof(m)) std::memcpy(m.data(), side->data, sizeof(m));

		int64_t a = m[0];
		int64_t b = m[1];
		int64_t c = m[3];
		int64_t d = m[4];

		for (auto i = 0; i < (quarter_turns % 4 + 4) % 4; ++i)
		{
			const auto na = -b;
			const auto nb = a;
			const auto nc = -d;
			const auto nd = c;
			a = na;
			b = nb;
			c = nc;
			d = nd;
		}

		const auto w = static_cast<double>(stream->codecpar->width);
		const auto h = static_cast<double>(stream->codecpar->height);
		const auto fixed = [](const int64_t v)
		{
			return static_cast<double>(v) / 65536.0;
		};
		auto min_x = 0.0;
		auto min_y = 0.0;

		for (const auto& [x, y] : {std::pair{w, 0.0}, std::pair{0.0, h}, std::pair{w, h}})
		{
			min_x = std::min(min_x, x * fixed(a) + y * fixed(c));
			min_y = std::min(min_y, x * fixed(b) + y * fixed(d));
		}

		m[0] = static_cast<int32_t>(a);
		m[1] = static_cast<int32_t>(b);
		m[3] = static_cast<int32_t>(c);
		m[4] = static_cast<int32_t>(d);
		m[6] = static_cast<int32_t>(std::llround(-min_x * 65536.0));
		m[7] = static_cast<int32_t>(std::llround(-min_y * 65536.0));
		return m;
	}

	bool set_display_matrix(AVStream* const stream, const std::array<int32_t, 9>& m)
	{
		auto* const par = stream->codecpar;
		av_packet_side_data_remove(par->coded_side_data, &par->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);

		// No transform at all is written as none.
		constexpr std::array<int32_t, 9> identity{0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000};
		if (m == identity) return true;

		auto* const side = av_packet_side_data_new(&par->coded_side_data, &par->nb_coded_side_data,
		                                           AV_PKT_DATA_DISPLAYMATRIX, sizeof(m), 0);
		if (!side) return false;
		std::memcpy(side->data, m.data(), sizeof(m));
		return true;
	}

	// A timecode names the first frame, so a copy that starts later starts that many frames on.
	void advance_timecode(AVDictionary** const metadata, const AVRational rate, const double seconds)
	{
		const auto* const entry = av_dict_get(*metadata, "timecode", nullptr, 0);
		if (!entry || rate.num <= 0 || rate.den <= 0 || seconds <= 0.0) return;

		AVTimecode tc{};
		if (av_timecode_init_from_string(&tc, rate, entry->value, nullptr) < 0) return;

		char text[AV_TIMECODE_STR_SIZE] = {};
		const auto frames = static_cast<int>(std::llround(seconds * av_q2d(rate)));
		av_dict_set(metadata, "timecode", av_timecode_make_string(&tc, text, frames), 0);
	}

	// A FLAC's STREAMINFO with the samples the copy holds; its MD5 is of the whole source, so it is cleared,
	// which the format reads as not known.
	std::vector<uint8_t> flac_streaminfo(const AVCodecParameters* const par, const int64_t total_samples)
	{
		constexpr size_t streaminfo_size = 34;
		if (par->extradata_size < static_cast<int>(streaminfo_size)) return {};

		std::vector<uint8_t> info(par->extradata, par->extradata + streaminfo_size);
		uint64_t packed = 0;
		for (auto i = 10; i < 18; ++i) packed = packed << 8 | info[i];
		packed = (packed & ~0xFFFFFFFFFull) |
		         (static_cast<uint64_t>(std::max<int64_t>(0, total_samples)) & 0xFFFFFFFFFull);
		for (auto i = 17; i >= 10; --i)
		{
			info[i] = static_cast<uint8_t>(packed & 0xFF);
			packed >>= 8;
		}
		std::fill(info.begin() + 18, info.end(), uint8_t{0});
		return info;
	}

	struct packet_deleter
	{
		void operator()(AVPacket* p) const { av_packet_free(&p); }
	};

	using packet_ptr = std::unique_ptr<AVPacket, packet_deleter>;

	std::string ffmpeg_error(const int code)
	{
		char text[AV_ERROR_MAX_STRING_SIZE] = {};
		av_strerror(code, text, sizeof(text));
		return text;
	}

	// The file a copy reads, through Diffractor's file layer as every FFmpeg read is.
	// An I/O context made over a buffer of its own, which goes with it.
	struct io_context_free
	{
		void operator()(AVIOContext* pb) const noexcept
		{
			av_freep(&pb->buffer);
			avio_context_free(&pb);
		}
	};

	using io_context_ptr = std::unique_ptr<AVIOContext, io_context_free>;

	class remux_source final : core::no_copy
	{
		struct input_close
		{
			void operator()(AVFormatContext* fc) const noexcept { avformat_close_input(&fc); }
		};

	public:
		// cancel, which stops the reading, outlives the source.
		explicit remux_source(const core::cancel_token& cancel) : _cancel(cancel) {}

		~remux_source() { close(); }

		// The file's container, once open.
		AVFormatContext* context() const { return _fc.get(); }

		bool open(const core::file_path path)
		{
			_file = platform::open_file(path, platform::file_open_mode::read);
			if (!_file) return false;

			constexpr int buffer_size = core::two_fifty_six_k;
			auto* buffer = static_cast<uint8_t*>(av_malloc(buffer_size));
			if (!buffer) return false;

			auto* const pb = avio_alloc_context(buffer, buffer_size, 0, this, read, nullptr, seek);
			if (!pb)
			{
				av_free(buffer);
				return false;
			}
			_pb.reset(pb);

			auto* fc = avformat_alloc_context();
			if (!fc) return false;

			fc->pb = _pb.get();
			fc->interrupt_callback = {interrupt, this};

			// On failure FFmpeg frees fc and nulls it; the I/O context stays this object's.
			if (avformat_open_input(&fc, platform::utf8_to_a(path.str()).c_str(), nullptr, nullptr) != 0) return false;
			_fc.reset(fc);
			return avformat_find_stream_info(_fc.get(), nullptr) >= 0;
		}

		// The container goes before the I/O context it reads through, and that before the file.
		void close()
		{
			_fc.reset();
			_pb.reset();
			_file.reset();
		}

		bool should_stop() const { return platform::is_closing() || _cancel.is_cancelled(); }

		// A read that failed before the end of the file. The demuxer sees only an early end, and a copy of what
		// came before it must never stand in for the whole file.
		bool failed() const { return _failed; }

		// Lets the demuxer read on past a failed read, which FFmpeg's reader takes for the end of the file until told
		// otherwise. That a read failed is still kept.
		void clear_error()
		{
			if (!_pb) return;
			_pb->error = 0;
			_pb->eof_reached = 0;
		}

	private:
		const core::cancel_token& _cancel;
		platform::file_ptr _file;
		io_context_ptr _pb;
		std::unique_ptr<AVFormatContext, input_close> _fc;
		bool _failed = false;

		static int read(void* opaque, uint8_t* buf, const int buf_size)
		{
			auto* const self = static_cast<remux_source*>(opaque);
			if (self->should_stop()) return AVERROR_EXIT;

			const auto fails = test_remux_read_fails && test_remux_read_fails(self->_file->pos());
			const auto read = fails ? 0 : self->_file->read(buf, static_cast<uint64_t>(buf_size));
			if (read > 0) return static_cast<int>(read);

			// The file layer reports a failed read only as a short one, so nothing read short of the end is the
			// failure, and a position it cannot give is not taken for the end.
			const auto pos = self->_file->pos();
			if (pos != UINT64_MAX && pos >= self->_file->size()) return AVERROR_EOF;

			self->_failed = true;
			return AVERROR(EIO);
		}

		static int64_t seek(void* opaque, const int64_t offset, const int whence)
		{
			const auto* const f = static_cast<remux_source*>(opaque)->_file.get();

			switch (whence & ~AVSEEK_FORCE)
			{
			case AVSEEK_SIZE: return static_cast<int64_t>(f->size());
			case SEEK_SET: return static_cast<int64_t>(f->seek(offset, platform::file::whence::begin));
			case SEEK_CUR: return static_cast<int64_t>(f->seek(offset, platform::file::whence::current));
			case SEEK_END: return static_cast<int64_t>(f->seek(offset, platform::file::whence::end));
			default: return -1;
			}
		}

		static int interrupt(void* opaque) { return static_cast<const remux_source*>(opaque)->should_stop() ? 1 : 0; }
	};

	// The new file a copy writes, through the file layer too. Seekable, because the muxers that index
	// what they wrote go back to their header once the packets are down.
	class remux_destination final : core::no_copy
	{
		struct output_free
		{
			void operator()(AVFormatContext* oc) const noexcept { avformat_free_context(oc); }
		};

	public:
		~remux_destination() { close(); }

		// The copy's container, once made.
		AVFormatContext* context() const { return _oc.get(); }

		bool create(const core::file_path path, const std::string_view muxer)
		{
			const auto url = path.str();
			AVFormatContext* oc = nullptr;
			if (avformat_alloc_output_context2(&oc, nullptr, std::string(muxer).c_str(), url.c_str()) < 0 || !oc)
			{
				return false;
			}
			_oc.reset(oc);

			_file = platform::open_file(path, platform::file_open_mode::create);
			if (!_file) return false;

			constexpr int buffer_size = core::two_fifty_six_k * 4;
			auto* buffer = static_cast<uint8_t*>(av_malloc(buffer_size));
			if (!buffer) return false;

			auto* const pb = avio_alloc_context(buffer, buffer_size, 1, this, nullptr, write, seek);
			if (!pb)
			{
				av_free(buffer);
				return false;
			}
			_pb.reset(pb);

			_oc->pb = _pb.get();
			_oc->flags |= AVFMT_FLAG_CUSTOM_IO;
			return true;
		}

		// Everything the muxer wrote, on disk.
		bool finish() const
		{
			avio_flush(_pb.get());
			return _pb->error == 0 && !_failed && _file->flush();
		}

		// A write the disk refused, which no repair writes past.
		bool failed() const { return _failed; }

		// The container goes before the I/O context it writes through, and that before the file.
		void close()
		{
			_oc.reset();
			_pb.reset();
			_file.reset();
		}

	private:
		platform::file_ptr _file;
		io_context_ptr _pb;
		std::unique_ptr<AVFormatContext, output_free> _oc;
		bool _failed = false;

		static int write(void* opaque, const uint8_t* buf, const int buf_size)
		{
			auto* const self = static_cast<remux_destination*>(opaque);
			if (buf_size <= 0) return 0;

			if (self->_file->write(buf, static_cast<uint64_t>(buf_size)) != static_cast<uint64_t>(buf_size))
			{
				self->_failed = true;
				return AVERROR(EIO);
			}

			return buf_size;
		}

		static int64_t seek(void* opaque, const int64_t offset, const int whence)
		{
			const auto* const f = static_cast<remux_destination*>(opaque)->_file.get();

			switch (whence & ~AVSEEK_FORCE)
			{
			case AVSEEK_SIZE: return static_cast<int64_t>(f->size());
			case SEEK_SET: return static_cast<int64_t>(f->seek(offset, platform::file::whence::begin));
			case SEEK_CUR: return static_cast<int64_t>(f->seek(offset, platform::file::whence::current));
			case SEEK_END: return static_cast<int64_t>(f->seek(offset, platform::file::whence::end));
			default: return -1;
			}
		}
	};

	int64_t to_av_time(const int64_t ts, const AVRational base)
	{
		return ts == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : av_rescale_q(ts, base, AV_TIME_BASE_Q);
	}

	int64_t packet_time(const AVPacket* const pkt, const AVRational base)
	{
		return to_av_time(pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts, base);
	}

	// Where the player's timeline starts, in AV_TIME_BASE units: the earliest start among the streams it
	// plays, as av_format_decoder::init_streams sets it, so a time the user chose means the same instant here.
	int64_t presentation_origin(const AVFormatContext* const fc)
	{
		auto origin = std::numeric_limits<int64_t>::max();

		for (unsigned i = 0; i < fc->nb_streams; ++i)
		{
			const auto* const st = fc->streams[i];
			const auto type = st->codecpar->codec_type;

			if ((type == AVMEDIA_TYPE_VIDEO && !is_attached_picture(st)) || type == AVMEDIA_TYPE_AUDIO)
			{
				if (st->start_time != AV_NOPTS_VALUE)
					origin = std::min(origin, to_av_time(st->start_time, st->time_base));
			}
		}

		if (origin == std::numeric_limits<int64_t>::max())
		{
			origin = fc->start_time != AV_NOPTS_VALUE ? fc->start_time : 0;
		}

		// As the player does: what an edit list hides before zero is not on the timeline.
		return std::max<int64_t>(origin, 0);
	}

	// A picture stream the copy keeps other than key_stream, which it holds from key frames of its own.
	bool is_other_picture(const AVFormatContext* const ic, const std::vector<int>& mapping, const int index,
	                      const int key_stream)
	{
		const auto* const st = ic->streams[index];
		return index != key_stream && mapping[index] >= 0 && st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
		       !is_attached_picture(st);
	}

	// The packets of every kept stream from the last key frame of key_stream at or before `start`, read from a
	// point far enough back to have passed one, and on until the stream is decoding beyond `start` by a little,
	// so every frame shown near it has been read. Any other picture stream is held from a key frame of its own -
	// its last at or before `start`, or the first read when nothing of it came before - as its frames are decoded
	// from it. An index lands the first seek on those key frames; a container without one, one whose seek
	// overshoots, or one that seeks every stream to the key stream's time is read from further back, and in the end
	// from the beginning.
	bool read_from_key_frame(AVFormatContext* const ic, const int key_stream, const int64_t start,
	                         const std::vector<int>& mapping, const remux_source& source,
	                         std::vector<packet_ptr>& packets, int64_t& key_time)
	{
		constexpr auto from_beginning = std::numeric_limits<int64_t>::min();
		constexpr int64_t read_past = AV_TIME_BASE;
		const auto* const key = ic->streams[key_stream];

		// How another picture stream stands: nothing of it read, held from a key frame, held from one after
		// frames it decodes were left out, or with only frames read that depend on one before them.
		enum class picture_hold : uint8_t
		{
			unread,
			keyed,
			late,
			unkeyed
		};
		std::vector<picture_hold> held(ic->nb_streams, picture_hold::unread);

		for (const auto back_seconds : {int64_t{0}, int64_t{2}, int64_t{10}, int64_t{60}, from_beginning})
		{
			packets.clear();
			std::ranges::fill(held, picture_hold::unread);

			const auto first = ic->start_time != AV_NOPTS_VALUE ? ic->start_time : 0;
			const auto target = back_seconds == from_beginning ? first : start - back_seconds * AV_TIME_BASE;
			const auto sought = avformat_seek_file(ic, -1, std::numeric_limits<int64_t>::min(), target, target, 0);

			if (sought < 0)
			{
				if (back_seconds == from_beginning) return false;
				continue;
			}

			auto found = false;
			auto overshot = false;

			for (;;)
			{
				if (source.should_stop()) return false;

				packet_ptr pkt(av_packet_alloc());
				if (!pkt || av_read_frame(ic, pkt.get()) < 0) break;

				const auto index = pkt->stream_index;
				if (index < 0 || index >= static_cast<int>(mapping.size()) || mapping[index] < 0) continue;
				if (is_attached_picture(ic->streams[index])) continue;

				if (index == key_stream)
				{
					const auto t = packet_time(pkt.get(), key->time_base);

					if (!found && t != AV_NOPTS_VALUE && t > start)
					{
						// Past the start with no key frame behind it: this seek landed too late.
						overshot = true;
						break;
					}

					if ((pkt->flags & AV_PKT_FLAG_KEY) && t != AV_NOPTS_VALUE && t <= start)
					{
						// A later key frame at or before the start replaces the one before it, and with it every
						// packet of this stream and what of the others ends before it, but for the other picture
						// streams, held from key frames of their own.
						found = true;
						key_time = t;
						std::erase_if(packets, [ic, key_stream, &mapping, t](const packet_ptr& p)
						{
							if (p->stream_index == key_stream) return true;
							if (is_other_picture(ic, mapping, p->stream_index, key_stream)) return false;
							const auto* const ps = ic->streams[p->stream_index];
							const auto pt = packet_time(p.get(), ps->time_base);
							const auto duration = to_av_time(p->duration, ps->time_base);
							return pt != AV_NOPTS_VALUE && duration > 0 && pt + duration <= t;
						});
					}
					else if (!found)
					{
						continue;
					}

					// Decoded order reaches every frame shown before a time by the first packet decoded after it.
					const auto decoded_at = to_av_time(pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts,
					                                   key->time_base);
					packets.emplace_back(std::move(pkt));
					if (decoded_at != AV_NOPTS_VALUE && decoded_at > start + read_past) break;
					continue;
				}

				if (is_other_picture(ic, mapping, index, key_stream))
				{
					auto& hold = held[index];
					const auto t = packet_time(pkt.get(), ic->streams[index]->time_base);

					if (pkt->flags & AV_PKT_FLAG_KEY)
					{
						if (t == AV_NOPTS_VALUE || t <= start)
						{
							// As for the key stream, a later key frame at or before the start replaces the one before.
							std::erase_if(packets, [index](const packet_ptr& p) { return p->stream_index == index; });
							hold = picture_hold::keyed;
						}
						else if (hold == picture_hold::unread)
						{
							hold = picture_hold::keyed;
						}
						else if (hold == picture_hold::unkeyed)
						{
							hold = picture_hold::late;
						}
					}
					else if (hold == picture_hold::unread || hold == picture_hold::unkeyed)
					{
						// Nothing decodes a frame whose key frame was not read.
						hold = picture_hold::unkeyed;
						continue;
					}
				}

				packets.emplace_back(std::move(pkt));
			}

			const auto pictures_held = std::ranges::none_of(held, [](const picture_hold h)
			{ return h == picture_hold::late || h == picture_hold::unkeyed; });

			// From the beginning there is nothing further back to read, and a picture stream with no key frame there
			// is held from the first it has.
			if (found && !overshot && (pictures_held || back_seconds == from_beginning)) return true;
			if (back_seconds == from_beginning) return false;
		}

		return false;
	}

	// Where a copy with an edit list starts playing: the frame nearest the chosen time, which is the frame the
	// player shows there, rather than a point between two frames that would hide the first of them.
	int64_t nearest_frame_time(const AVFormatContext* const ic, const int key_stream,
	                           const std::vector<packet_ptr>& packets, const int64_t start)
	{
		const auto* const key = ic->streams[key_stream];
		if (key->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) return start;

		auto nearest = start;
		auto best = std::numeric_limits<int64_t>::max();

		for (const auto& p : packets)
		{
			if (p->stream_index != key_stream) continue;
			const auto t = to_av_time(p->pts, key->time_base);
			if (t == AV_NOPTS_VALUE) continue;

			const auto distance = t > start ? t - start : start - t;
			if (distance < best)
			{
				best = distance;
				nearest = t;
			}
		}

		return nearest;
	}

	bool is_extension(std::string_view extension, const std::string_view wanted)
	{
		if (!extension.empty() && extension.front() == '.') extension.remove_prefix(1);
		return core::icmp(extension, wanted) == 0;
	}
}

std::string_view av_edit_muxer(std::string_view extension)
{
	if (!extension.empty() && extension.front() == '.') extension.remove_prefix(1);

	for (const auto& entry : edit_muxers)
	{
		if (core::icmp(extension, entry.extension) == 0) return entry.muxer;
	}

	return {};
}

av_edit_format av_edit_format_of(std::string_view extension)
{
	if (!extension.empty() && extension.front() == '.') extension.remove_prefix(1);

	av_edit_format result;
	const auto muxer = av_edit_muxer(extension);
	if (muxer.empty()) return result;

	result.name = format_name(muxer);

	for (const auto& entry : edit_muxers)
	{
		if (entry.muxer != muxer) continue;

		if (core::icmp(extension, entry.extension) == 0)
			result.extensions.insert(result.extensions.begin(), entry.extension);
		else result.extensions.push_back(entry.extension);
	}

	return result;
}

av_edit_plan av_plan_edits(const core::file_path path, std::string_view extension)
{
	av_edit_plan plan;
	if (extension.empty()) extension = av_edit_muxer(path.extension()).empty() ? av_mp4_extension : path.extension();
	const auto muxer = av_edit_muxer(extension);
	if (muxer.empty()) return plan;

	const auto* const format = av_guess_format(std::string(muxer).c_str(), nullptr, nullptr);
	if (!format) return plan;

	const core::cancel_token never;
	remux_source source(never);
	if (!source.open(path)) return plan;

	plan.readable = true;
	const auto* const fc = source.context();

	for (unsigned i = 0; i < fc->nb_streams; ++i)
	{
		const auto* const st = fc->streams[i];

		if (!muxer_keeps(format, muxer, st, fc->metadata))
		{
			plan.dropped.emplace_back(describe_dropped_stream(st));
			continue;
		}

		if (is_attached_picture(st)) continue;
		if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) plan.has_video = true;
		if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) plan.has_audio = true;
	}

	plan.duration = fc->duration != AV_NOPTS_VALUE ? static_cast<double>(fc->duration) / AV_TIME_BASE : 0.0;
	plan.can_edit = plan.has_video || plan.has_audio;
	plan.can_rotate = plan.has_video && turns_in_muxer(muxer);
	plan.exact_start = is_iso_media_muxer(muxer);
	plan.can_index_first = is_iso_media_muxer(muxer);
	return plan;
}

av_remux_result av_remux(const core::file_path source, const core::file_path destination, const av_edits& edits,
                         const core::cancel_token& cancel)
{
	av_remux_result result;

	const auto fail = [&result](std::string error)
	{
		result.status = av_remux_status::failed;
		result.error = std::move(error);
		core::log("av_remux", result.error);
		return result;
	};

	const auto muxer = av_edit_muxer(destination.extension());
	if (muxer.empty()) return fail("Edit does not write this format");
	// A copy into another container than its source's, an MP4 from anything else.
	const auto converts = muxer != av_edit_muxer(source.extension());

	remux_source in(cancel);

	if (!in.open(source))
	{
		if (!in.should_stop()) return fail("the file could not be read");
		result.status = av_remux_status::cancelled;
		return result;
	}

	remux_destination out;
	if (!out.create(destination, muxer)) return fail("the copy could not be created");

	auto* const ic = in.context();
	auto* const oc = out.context();

	// Streams: what the copy keeps, each with its codec, tags and disposition as they were.
	std::vector<int> mapping(ic->nb_streams, -1);
	auto key_stream = -1;
	auto first_audio = -1;

	for (unsigned i = 0; i < ic->nb_streams; ++i)
	{
		const auto* const st = ic->streams[i];
		const auto type = st->codecpar->codec_type;

		if (edits.remove_audio && type == AVMEDIA_TYPE_AUDIO) continue;
		if (!muxer_keeps(oc->oformat, muxer, st, ic->metadata)) continue;

		auto* const os = avformat_new_stream(oc, nullptr);
		if (!os || avcodec_parameters_copy(os->codecpar, st->codecpar) < 0) return fail("a stream could not be copied");

		os->codecpar->codec_tag = keeps_codec_tag(oc->oformat, st->codecpar) ? st->codecpar->codec_tag : 0;
		av_dict_copy(&os->metadata, st->metadata, 0);
		os->disposition = st->disposition;
		os->time_base = st->time_base;
		os->avg_frame_rate = st->avg_frame_rate;
		os->r_frame_rate = st->r_frame_rate;
		// A pasp box reaches the demuxed stream alone, while the MP4 muxer writes one from the codec parameters, so the
		// copy is given the aspect on both, the container's first, as FFmpeg's own stream copy does.
		const auto aspect = st->sample_aspect_ratio.num != 0 ? st->sample_aspect_ratio
		                                                     : st->codecpar->sample_aspect_ratio;
		os->sample_aspect_ratio = aspect;
		if (type == AVMEDIA_TYPE_VIDEO) os->codecpar->sample_aspect_ratio = aspect;
		mapping[i] = os->index;

		// Matroska's demuxer gives an attached image as a cover, which its muxer would write as a picture track one
		// frame long. It is written back as the attachment it was, under its own name.
		if (is_attached_picture(st) && muxer == "matroska" && !as_matroska_attachment(os, st))
		{
			return fail("the cover art could not be copied");
		}

		if (is_attached_picture(st)) continue;

		if (type == AVMEDIA_TYPE_VIDEO)
		{
			if (key_stream < 0) key_stream = static_cast<int>(i);

			if (edits.is_turned() && turns_in_muxer(muxer) &&
			    !set_display_matrix(os, turned_display_matrix(st, edits.quarter_turns)))
			{
				return fail("the turn could not be set");
			}
		}
		else if (type == AVMEDIA_TYPE_AUDIO && first_audio < 0)
		{
			first_audio = static_cast<int>(i);
		}
	}

	if (key_stream < 0) key_stream = first_audio;
	if (key_stream < 0) return fail("the file has no picture or sound the copy can keep");

	// The container's own tags. An ISO file's brands describe the file it came from, and the muxer
	// writes its own; QuickTime's metadata keys - where a phone keeps the place, the camera and a Live
	// Photo's pairing - are only kept by writing every tag as a key.
	av_dict_copy(&oc->metadata, ic->metadata, 0);
	AVDictionary* options = nullptr;
	const auto free_options = core::scope_exit([&options] { av_dict_free(&options); });

	if (is_iso_media_muxer(muxer))
	{
		for (const auto* const key : {"major_brand", "minor_version", "compatible_brands"})
		{
			av_dict_set(&oc->metadata, key, nullptr, 0);
		}

		if (writes_quicktime_keys(muxer, ic->metadata))
		{
			av_dict_set(&options, "movflags", "+use_metadata_tags", 0);
		}
	}
	else if (muxer == "mpegts")
	{
		// AVCHD and Blu-ray streams carry a timestamp before each packet; a plain .ts does not.
		const auto ext = destination.extension();
		if (is_extension(ext, "m2ts") || is_extension(ext, "mts")) av_dict_set(&options, "mpegts_m2ts_mode", "1", 0);
	}
	else if (muxer == "mp3")
	{
		// The version Windows and most players read.
		av_dict_set(&options, "id3v2_version", "3", 0);
	}
	else if (muxer == "wav")
	{
		if (av_dict_get(oc->metadata, "time_reference", nullptr, 0) ||
		    av_dict_get(oc->metadata, "originator", nullptr, 0))
		{
			av_dict_set(&options, "write_bext", "1", 0);
		}
	}

	// Where the copy starts, on the source's timeline.
	const auto origin = presentation_origin(ic);
	const auto trims_start = edits.start > 0.0;
	const int64_t start = origin + std::llround(edits.start * AV_TIME_BASE);
	const int64_t end = edits.end > 0.0 ? origin + std::llround(edits.end * AV_TIME_BASE)
	                                    : std::numeric_limits<int64_t>::max();

	std::vector<packet_ptr> pending;
	int64_t cut = 0;

	if (trims_start)
	{
		int64_t key_time = 0;

		if (!read_from_key_frame(ic, key_stream, start, mapping, in, pending, key_time))
		{
			if (in.should_stop())
			{
				result.status = av_remux_status::cancelled;
				return result;
			}

			return fail("no key frame was found before the start");
		}

		// A demuxer that finds streams as it reads - a program stream's subtitles - may have added some while the
		// start was found. The copy keeps only the streams it mapped before; every pass below reads the mapping
		// for each stream there is now.
		mapping.resize(ic->nb_streams, -1);

		// An edit list starts playing at the start itself, on the frame shown there; any other container plays
		// what it holds, from the key frame.
		cut = is_iso_media_muxer(muxer) ? nearest_frame_time(ic, key_stream, pending, start) : key_time;

		const auto copied_from = static_cast<double>(cut - origin) / AV_TIME_BASE;
		advance_timecode(&oc->metadata, ic->streams[key_stream]->avg_frame_rate, copied_from);

		for (unsigned i = 0; i < ic->nb_streams; ++i)
		{
			if (mapping[i] < 0) continue;
			const auto* const st = ic->streams[i];
			const auto rate = st->avg_frame_rate.num > 0 ? st->avg_frame_rate : st->r_frame_rate;
			advance_timecode(&oc->streams[mapping[i]]->metadata, rate, copied_from);
		}
	}
	else if (converts)
	{
		// A copy into another container starts where the source's timeline does. A transport or program stream
		// seldom starts at zero, and an MP4 would hold that long a gap before its first frame.
		cut = origin;
	}

	// Chapters inside what is kept, moved with it.
	for (unsigned i = 0; i < ic->nb_chapters; ++i)
	{
		const auto* const ch = ic->chapters[i];
		const auto ch_start = to_av_time(ch->start, ch->time_base);
		const auto ch_end = to_av_time(ch->end, ch->time_base);
		if (ch_end <= cut || ch_start >= end) continue;

		auto* const copy = static_cast<AVChapter*>(av_mallocz(sizeof(AVChapter)));
		if (!copy) return fail("a chapter could not be copied");

		copy->id = ch->id;
		copy->time_base = AV_TIME_BASE_Q;
		copy->start = std::max(ch_start, cut) - cut;
		copy->end = std::min(ch_end, end) - cut;
		av_dict_copy(&copy->metadata, ch->metadata, 0);

		auto* const chapters = static_cast<AVChapter**>(
			av_realloc_array(oc->chapters, oc->nb_chapters + 1, sizeof(*oc->chapters)));

		if (!chapters)
		{
			av_dict_free(&copy->metadata);
			av_free(copy);
			return fail("a chapter could not be copied");
		}

		oc->chapters = chapters;
		oc->chapters[oc->nb_chapters++] = copy;
	}

	if (const auto r = avformat_write_header(oc, &options); r < 0)
	{
		return fail(std::format("the copy's header could not be written: {}", ffmpeg_error(r)));
	}

	std::vector<int64_t> flac_samples(ic->nb_streams, 0);
	std::vector<int64_t> last_dts(oc->nb_streams, AV_NOPTS_VALUE);
	const auto strict_dts = !(oc->oformat->flags & AVFMT_TS_NONSTRICT);
	// How far the copy had got when a stream's decode time went back further than a repeated time can, in seconds on the
	// source's timeline: where the timing of a recording or of joined clips starts again, which a copy cannot keep.
	std::optional<double> timing_restarts_at;

	// A repairing copy's account: how far on the source's timeline it has written, what it has written, and how many
	// packets the muxer has refused since it last took one.
	int64_t copied_to = AV_NOPTS_VALUE;
	auto packets_written = 0;
	auto refused_in_a_row = 0;

	// Why a packet the muxer refused was refused, for the message that ends the copy.
	const auto media_kind = [](const AVStream* st) -> std::string_view
	{
		const auto* const name = av_get_media_type_string(st->codecpar->codec_type);
		return name ? name : "data";
	};

	const auto refusal = [&](const std::string_view kind, const int64_t pts, const int64_t dts, const int r)
	{
		if (timing_restarts_at)
		{
			return std::format("the file's timing starts again at {:.1f} seconds, which a copy cannot keep",
			                   *timing_restarts_at);
		}

		return std::format("a {} packet (pts {}, dts {}) could not be written: {}", kind, pts, dts, ffmpeg_error(r));
	};

	const auto write = [&](packet_ptr pkt)
	{
		const auto index = pkt->stream_index;
		const auto* const st = ic->streams[index];
		auto* const os = oc->streams[mapping[index]];
		const auto at = is_attached_picture(st) ? AV_NOPTS_VALUE : packet_time(pkt.get(), st->time_base);
		const auto until = at == AV_NOPTS_VALUE ? at
		                                        : at + std::max<int64_t>(0, to_av_time(pkt->duration, st->time_base));

		// Cover art has no place on the timeline to move.
		if (cut != 0 && !is_attached_picture(st))
		{
			const auto offset = av_rescale_q(cut, AV_TIME_BASE_Q, st->time_base);
			if (pkt->pts != AV_NOPTS_VALUE) pkt->pts -= offset;
			if (pkt->dts != AV_NOPTS_VALUE) pkt->dts -= offset;
		}

		if (st->codecpar->codec_id == AV_CODEC_ID_FLAC && muxer == "flac" && pkt->duration > 0)
		{
			flac_samples[index] += av_rescale_q(pkt->duration, st->time_base,
			                                    {1, std::max(1, st->codecpar->sample_rate)});
			const auto info = flac_streaminfo(st->codecpar, flac_samples[index]);

			if (!info.empty())
			{
				if (auto* const side = av_packet_new_side_data(pkt.get(), AV_PKT_DATA_NEW_EXTRADATA, info.size()))
				{
					std::memcpy(side, info.data(), info.size());
				}
			}
		}

		av_packet_rescale_ts(pkt.get(), st->time_base, os->time_base);
		pkt->stream_index = os->index;
		pkt->pos = -1;

		// Some files repeat a decode time - sound in an AVI that has no parser is timed by counting blocks -
		// and a muxer refuses one that goes back. Moved on by one, as FFmpeg's own copy does.
		auto& previous = last_dts[os->index];

		// A damaged file can decode a frame after showing it, which no muxer takes. A repairing copy times it between
		// its neighbours, as FFmpeg's own copy does.
		if (edits.repair && pkt->dts != AV_NOPTS_VALUE && pkt->pts != AV_NOPTS_VALUE && pkt->dts > pkt->pts)
		{
			const auto next = previous != AV_NOPTS_VALUE ? previous + 1 : pkt->pts;
			pkt->pts = pkt->dts = pkt->pts + pkt->dts + next - std::min({pkt->pts, pkt->dts, next}) -
			                      std::max({pkt->pts, pkt->dts, next});
		}

		if (pkt->dts != AV_NOPTS_VALUE && previous != AV_NOPTS_VALUE)
		{
			const auto least = previous + (strict_dts ? 1 : 0);

			if (pkt->dts < least)
			{
				// Back by more than a second is not a repeated time but the timing starting again - a transport
				// stream's recording, clips joined end to end - and moving each packet on by one would squeeze all
				// that follows into a fraction of a second. The packet is refused instead, so a copy never replaces
				// a file with that, and a repairing one leaves out what it cannot time.
				if (least - pkt->dts > av_rescale_q(AV_TIME_BASE, AV_TIME_BASE_Q, os->time_base))
				{
					// The packet's own time is where the clock went back to - the start of a joined clip - so where
					// the restart lies is how far the copy had got.
					if (!timing_restarts_at)
					{
						timing_restarts_at = copied_to == AV_NOPTS_VALUE
						                         ? 0.0
						                         : std::max(0.0,
						                                    static_cast<double>(copied_to - origin) / AV_TIME_BASE);
					}
					return AVERROR(ERANGE);
				}

				if (pkt->pts != AV_NOPTS_VALUE && pkt->pts >= pkt->dts) pkt->pts = std::max(pkt->pts, least);
				pkt->dts = least;
			}
		}

		if (pkt->dts != AV_NOPTS_VALUE) previous = pkt->dts;
		const auto written = av_interleaved_write_frame(oc, pkt.get());

		if (written >= 0)
		{
			if (!is_attached_picture(st)) ++packets_written;
			refused_in_a_row = 0;
			if (until != AV_NOPTS_VALUE) copied_to = std::max(copied_to, until);
		}

		return written;
	};

	// A repairing copy leaves out a packet the muxer refuses - its timing broken past mending - short of a long run of
	// them, which says the copy is going nowhere. A write the disk refused fails any copy.
	const auto leaves_out_refused = [&]
	{
		constexpr auto most_refused_in_a_row = 256;
		if (!edits.repair || out.failed() || ++refused_in_a_row > most_refused_in_a_row) return false;

		++result.repairs.skipped;
		return true;
	};

	// Cover art is one packet, sent before the rest, as the formats that hold it read it first. An attachment's
	// bytes went with its stream.
	for (unsigned i = 0; i < ic->nb_streams; ++i)
	{
		const auto* const st = ic->streams[i];
		if (mapping[i] < 0 || !is_attached_picture(st) || st->attached_pic.size <= 0) continue;
		if (oc->streams[mapping[i]]->codecpar->codec_type == AVMEDIA_TYPE_ATTACHMENT) continue;

		packet_ptr pkt(av_packet_alloc());
		if (!pkt || av_packet_ref(pkt.get(), &st->attached_pic) < 0) return fail("the cover art could not be copied");
		pkt->stream_index = static_cast<int>(i);
		if (const auto r = write(std::move(pkt)); r < 0)
		{
			return fail(std::format("the cover art could not be written: {}", ffmpeg_error(r)));
		}
	}

	// What is kept ends at `end`. A picture stream stops at the first packet decoded after it, so every frame
	// shown before it keeps the frames it is predicted from; sound at the first packet that starts after it.
	// Subtitles and data end with them, rather than holding the read open to the end of the file. What was read
	// finding the start is held to the same end, which a short trim falls inside.
	const auto has_end = end != std::numeric_limits<int64_t>::max();
	std::vector<bool> finished(ic->nb_streams, false);
	auto streams_left = 0;

	const auto is_timeline_stream = [ic](const unsigned i)
	{
		const auto type = ic->streams[i]->codecpar->codec_type;
		return !is_attached_picture(ic->streams[i]) && (type == AVMEDIA_TYPE_VIDEO || type == AVMEDIA_TYPE_AUDIO);
	};

	for (unsigned i = 0; i < ic->nb_streams; ++i)
	{
		if (mapping[i] >= 0 && is_timeline_stream(i)) ++streams_left;
	}

	// Whether a packet falls after what is kept, which finishes its stream. A subtitle shown across the end is
	// cut short at it.
	const auto past_end = [&](AVPacket* const pkt)
	{
		const auto index = pkt->stream_index;
		if (finished[index]) return true;
		if (!has_end) return false;

		const auto* const st = ic->streams[index];
		const auto type = st->codecpar->codec_type;
		const auto decoded_at = to_av_time(pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts, st->time_base);
		const auto shown_at = packet_time(pkt, st->time_base);
		const auto at = type == AVMEDIA_TYPE_VIDEO ? decoded_at : shown_at;

		if (at != AV_NOPTS_VALUE && at >= end)
		{
			finished[index] = true;
			if (is_timeline_stream(static_cast<unsigned>(index))) --streams_left;
			return true;
		}

		if (type == AVMEDIA_TYPE_SUBTITLE && shown_at != AV_NOPTS_VALUE && pkt->duration > 0)
		{
			const auto until = shown_at + to_av_time(pkt->duration, st->time_base);
			if (until > end) pkt->duration = av_rescale_q(end - shown_at, AV_TIME_BASE_Q, st->time_base);
		}

		return false;
	};

	// Another picture stream is decoded from key frames of its own. Where an edit list hides what comes before the
	// start, one that goes on past the cut keeps its frames from its own key frame, as the key stream does; elsewhere,
	// or where it ends before the cut, it starts at its first key frame from the cut on, rather than with frames
	// nothing decodes or that would play before the start.
	std::vector<bool> awaits_key(ic->nb_streams, false);

	if (trims_start)
	{
		std::vector<bool> goes_on(ic->nb_streams, false);

		for (const auto& pkt : pending)
		{
			const auto index = pkt->stream_index;
			if (!is_other_picture(ic, mapping, index, key_stream)) continue;

			const auto* const st = ic->streams[index];
			const auto t = packet_time(pkt.get(), st->time_base);
			const auto duration = std::max<int64_t>(0, to_av_time(pkt->duration, st->time_base));
			if (t != AV_NOPTS_VALUE && (duration > 0 ? t + duration : t + 1) > cut) goes_on[index] = true;
		}

		for (unsigned i = 0; i < ic->nb_streams; ++i)
		{
			awaits_key[i] = is_other_picture(ic, mapping, static_cast<int>(i), key_stream) &&
			                !(is_iso_media_muxer(muxer) && goes_on[i]);
		}
	}

	// Whether a packet of another picture stream comes before the key frame that stream starts from.
	const auto before_its_key = [&](const AVPacket* const pkt)
	{
		const auto index = pkt->stream_index;
		if (!awaits_key[index]) return false;

		const auto t = packet_time(pkt, ic->streams[index]->time_base);
		if (!(pkt->flags & AV_PKT_FLAG_KEY) || t == AV_NOPTS_VALUE || t < cut) return true;

		awaits_key[index] = false;
		return false;
	};

	// What was read finding the start: the key stream from its key frame, another picture stream from its own,
	// everything else from the cut, and a subtitle that began before it shown from it.
	for (auto& pkt : pending)
	{
		const auto index = pkt->stream_index;
		const auto* const st = ic->streams[index];
		const auto t = packet_time(pkt.get(), st->time_base);

		if (is_other_picture(ic, mapping, index, key_stream))
		{
			if (before_its_key(pkt.get())) continue;
		}
		else if (index != key_stream && t != AV_NOPTS_VALUE)
		{
			const auto duration = std::max<int64_t>(0, to_av_time(pkt->duration, st->time_base));
			const auto ends = duration > 0 ? t + duration : t + 1;
			if (ends <= cut) continue;

			if (st->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE && t < cut)
			{
				pkt->pts = av_rescale_q(cut, AV_TIME_BASE_Q, st->time_base);
				pkt->dts = pkt->pts;
				pkt->duration = av_rescale_q(ends - cut, AV_TIME_BASE_Q, st->time_base);
			}
		}

		if (past_end(pkt.get())) continue;

		const auto pts = pkt->pts;
		const auto dts = pkt->dts;

		if (const auto r = write(std::move(pkt)); r < 0 && !leaves_out_refused())
		{
			return fail(refusal(media_kind(st), pts, dts, r));
		}
	}

	pending.clear();

	// Then the rest, to the end. A repairing copy reads on past a damaged part as far as the demuxer finds its way, which
	// costs a failed read for each packet lost; a run longer than seconds of them, with nothing read between, is where
	// the file can be read no further.
	constexpr auto most_failed_reads = 1000;
	auto failed_reads = 0;
	auto read_to_end = true;

	while (!has_end || streams_left > 0)
	{
		if (in.should_stop())
		{
			result.status = av_remux_status::cancelled;
			return result;
		}

		packet_ptr pkt(av_packet_alloc());
		if (!pkt) return fail("out of memory");

		const auto r = av_read_frame(ic, pkt.get());

		if (r == AVERROR_EOF)
		{
			// Damage that ran to the end of the file.
			if (failed_reads > 0) read_to_end = false;
			break;
		}

		if (r < 0)
		{
			if (in.should_stop())
			{
				result.status = av_remux_status::cancelled;
				return result;
			}

			if (!edits.repair) return fail(std::format("the file could not be read: {}", ffmpeg_error(r)));

			if (++failed_reads >= most_failed_reads)
			{
				read_to_end = false;
				break;
			}

			// A failed read leaves the reader at its end; the demuxer moves on from the next part it can find.
			in.clear_error();
			continue;
		}

		if (failed_reads > 0)
		{
			++result.repairs.skipped;
			failed_reads = 0;
		}

		const auto index = pkt->stream_index;
		if (index < 0 || index >= static_cast<int>(mapping.size()) || mapping[index] < 0) continue;

		const auto* const st = ic->streams[index];
		if (is_attached_picture(st) || past_end(pkt.get()) || before_its_key(pkt.get())) continue;

		const auto pts = pkt->pts;
		const auto dts = pkt->dts;

		if (const auto w = write(std::move(pkt)); w < 0 && !leaves_out_refused())
		{
			return fail(refusal(media_kind(st), pts, dts, w));
		}
	}

	// The demuxer takes a failed read for the end of the file, so what it wrote stops short of the source's. A
	// repairing copy says where it ends, unless that read was one it read on past.
	if (in.failed())
	{
		if (!edits.repair) return fail("the file could not be read to its end");
		if (result.repairs.skipped == 0) read_to_end = false;
	}

	if (edits.repair && packets_written == 0) return fail("nothing in the file could be read");

	if (!read_to_end)
	{
		result.repairs.ended_at = copied_to != AV_NOPTS_VALUE
		                              ? std::max(0.0, static_cast<double>(copied_to - origin) / AV_TIME_BASE)
		                              : 0.0;
	}

	if (const auto r = av_write_trailer(oc); r < 0)
	{
		return fail(std::format("the copy could not be finished: {}", ffmpeg_error(r)));
	}

	if (!out.finish()) return fail("the copy could not be written to disk");

	result.status = av_remux_status::done;
	return result;
}

namespace
{
	constexpr uint32_t box_type(const char (&name)[5])
	{
		return static_cast<uint32_t>(static_cast<uint8_t>(name[0])) << 24 |
		       static_cast<uint32_t>(static_cast<uint8_t>(name[1])) << 16 |
		       static_cast<uint32_t>(static_cast<uint8_t>(name[2])) << 8 | static_cast<uint8_t>(name[3]);
	}

	struct iso_box
	{
		uint32_t type = 0;
		uint64_t start = 0;
		uint64_t size = 0;
		uint64_t header = 0;
	};

	// The box at `pos` of `size` bytes, read by `read`, or none when it does not fit them.
	template <typename Read> std::optional<iso_box> read_box(const uint64_t pos, const uint64_t size, Read&& read)
	{
		uint8_t h[16];
		if (size - pos < 8 || !read(pos, h, 8)) return std::nullopt;

		iso_box b{AV_RB32(h + 4), pos, AV_RB32(h), 8};

		if (b.size == 1)
		{
			if (size - pos < 16 || !read(pos + 8, h + 8, 8)) return std::nullopt;
			b.size = AV_RB64(h + 8);
			b.header = 16;
		}
		else if (b.size == 0)
		{
			b.size = size - pos;
		}

		if (b.size < b.header || b.size > size - pos) return std::nullopt;
		return b;
	}

	// An ISO file's movie box and its first media box, where it has both.
	struct iso_layout
	{
		std::optional<iso_box> moov;
		std::optional<iso_box> mdat;
	};

	iso_layout read_iso_layout(const platform::file& f)
	{
		iso_layout layout;
		const auto size = f.size();
		const auto read = [&f](const uint64_t at, uint8_t* const buf, const uint64_t n)
		{
			return f.read_at(at, buf, n) == n;
		};

		for (uint64_t pos = 0; pos < size;)
		{
			const auto b = read_box(pos, size, read);
			if (!b) break;

			if (b->type == box_type("moov") && !layout.moov) layout.moov = b;
			if (b->type == box_type("mdat") && !layout.mdat) layout.mdat = b;
			pos += b->size;
		}

		return layout;
	}

	// Moves on by `shift` each chunk offset in a movie box's sample tables - where every track's media lies - that
	// points into [from, to). False when one would no longer fit its field, the boxes do not add up, or the tables
	// hold offsets of a kind this does not move.
	bool shift_chunk_offsets(const std::span<uint8_t> boxes, const uint64_t from, const uint64_t to,
	                         const uint64_t shift)
	{
		const auto read = [boxes](const uint64_t at, uint8_t* const buf, const uint64_t n)
		{
			std::memcpy(buf, boxes.data() + at, static_cast<size_t>(n));
			return true;
		};

		for (uint64_t pos = 0; pos < boxes.size();)
		{
			const auto b = read_box(pos, boxes.size(), read);
			if (!b) return false;

			const auto body = boxes.subspan(static_cast<size_t>(b->start + b->header),
			                                static_cast<size_t>(b->size - b->header));
			pos += b->size;

			if (b->type == box_type("trak") || b->type == box_type("mdia") || b->type == box_type("minf") ||
			    b->type == box_type("stbl"))
			{
				if (!shift_chunk_offsets(body, from, to, shift)) return false;
				continue;
			}

			// Encryption's sample offsets point into the media too.
			if (b->type == box_type("saio")) return false;

			const auto wide = b->type == box_type("co64");
			if (!wide && b->type != box_type("stco")) continue;

			// A version and flags, the number of chunks, then each chunk's offset.
			const uint64_t entry = wide ? 8 : 4;
			if (body.size() < 8) return false;
			const uint64_t count = AV_RB32(body.data() + 4);
			if ((body.size() - 8) / entry < count) return false;

			for (uint64_t i = 0; i < count; ++i)
			{
				auto* const p = body.data() + 8 + i * entry;
				const auto offset = wide ? AV_RB64(p) : uint64_t{AV_RB32(p)};
				if (offset < from || offset >= to) continue;

				const auto moved = offset + shift;
				if (!wide && moved > UINT32_MAX) return false;

				if (wide) AV_WB64(p, moved);
				else AV_WB32(p, static_cast<uint32_t>(moved));
			}
		}

		return true;
	}
}

bool av_index_first(const core::file_path path)
{
	if (!is_iso_media_muxer(av_edit_muxer(path.extension()))) return false;

	const auto f = platform::open_file(path, platform::file_open_mode::read);
	if (!f) return false;

	const auto layout = read_iso_layout(*f);
	return layout.moov && layout.mdat && layout.moov->start < layout.mdat->start;
}

av_index_move av_move_index_first(const core::file_path path, const core::file_path moved,
                                  const core::cancel_token& cancel)
{
	if (!is_iso_media_muxer(av_edit_muxer(path.extension()))) return av_index_move::unchanged;

	const auto in = platform::open_file(path, platform::file_open_mode::read);
	if (!in) return av_index_move::failed;

	const auto [moov, mdat] = read_iso_layout(*in);
	if (!moov || !mdat || moov->start < mdat->start) return av_index_move::unchanged;

	// A movie box is the file's index, not its media: one past this is not one to hold in memory.
	constexpr uint64_t largest_index = 256ull * 1024 * 1024;
	if (moov->size > largest_index) return av_index_move::unchanged;

	std::vector<uint8_t> index(static_cast<size_t>(moov->size));
	if (in->read_at(moov->start, index.data(), moov->size) != moov->size) return av_index_move::failed;

	// The index goes in before the first media box, which moves everything from there to where the index was on by
	// its size. Nothing after where it was moves.
	const auto insert_at = mdat->start;
	const auto boxes = std::span(index).subspan(static_cast<size_t>(moov->header));
	if (!shift_chunk_offsets(boxes, insert_at, moov->start, moov->size)) return av_index_move::unchanged;

	const auto out = platform::open_file(moved, platform::file_open_mode::create);
	if (!out) return av_index_move::failed;

	std::vector<uint8_t> buffer(core::two_fifty_six_k * 16);
	auto was_cancelled = false;

	const auto copy = [&](uint64_t from, const uint64_t to)
	{
		while (from < to)
		{
			if (cancel.is_cancelled() || platform::is_closing())
			{
				was_cancelled = true;
				return false;
			}

			const auto n = std::min<uint64_t>(buffer.size(), to - from);
			if (in->read_at(from, buffer.data(), n) != n || out->write(buffer.data(), n) != n) return false;
			from += n;
		}

		return true;
	};

	const auto written = copy(0, insert_at) && out->write(index.data(), index.size()) == index.size() &&
	                     copy(insert_at, moov->start) && copy(moov->start + moov->size, in->size()) && out->flush();

	if (was_cancelled) return av_index_move::cancelled;
	return written ? av_index_move::moved : av_index_move::failed;
}
