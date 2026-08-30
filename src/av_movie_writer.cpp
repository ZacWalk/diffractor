// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: FFmpeg's movie writer, libdesktop's movie_writer contract kept where the system has no encoder to ask.
// Frames are converted to 4:2:0 BT.709 limited range on the caller's thread and encoded as AV1 by libaom's real-time
// encoder, itself threaded, on a worker of the writer's own, so the next frame is composed while the last is encoded;
// sound is converted to the planar floats FFmpeg's AAC encoder takes and cut into its frames. Both go into an MP4
// with its index in front, written under the path the request names and left there only once close has finished it.
// The times a caller gives are kept: a hole in them is filled with what came before it, as the sink Media Foundation
// writes through shows the last picture until the next.

#include "pch.h"
#include "av_movie_writer.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

// An MSVC dialect repair: __restrict__ is a real keyword on GCC and Clang, which FFmpeg's headers rely on.
#ifdef _MSC_VER
#include <excpt.h>
// NOLINTNEXTLINE(bugprone-reserved-identifier): the GCC spelling FFmpeg's headers use
#define __restrict__
#endif

// FFmpeg's C clipping helpers in libavutil/common.h narrow an int implicitly, which MSVC's /W4 reports.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244)
#endif
extern "C"
{
#include "libavcodec/avcodec.h"
#include "libavformat/avformat.h"
#include "libavutil/audio_fifo.h"
#include "libavutil/channel_layout.h"
#include "libavutil/cpu.h"
#include "libavutil/dict.h"
#include "libavutil/frame.h"
#include "libswresample/swresample.h"
#include "libswscale/swscale.h"
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace
{
	// The encoders' own names, which are not the names configure takes for them: libaom_av1 there.
	constexpr auto video_encoder_name = "libaom-av1";
	constexpr auto audio_encoder_name = "aac";
	constexpr auto container_name = "mp4";

	// What Movie mixer derives its bitrate from (model_movie.h): 0.10 bits a pixel a frame, between 1 and 60
	// Mbit/s, which is 6.2 Mbit/s at 1080p30. A request that gives none is written at the same.
	constexpr double default_bits_per_pixel = 0.10;
	constexpr double min_bitrate = 1000000.0;
	constexpr double max_bitrate = 60000000.0;

	// A key frame at least this often, which is what a player seeks to.
	constexpr double key_frame_seconds = 2.0;

	// The most threads libaom is given. Its row-based threading uses no more than a frame's rows of
	// superblocks keep busy, so more only idle - and take cores from what is composing the next frame.
	constexpr int most_encoder_threads = 16;

	// The pictures a frame is converted into and then encoded from: the one the caller last made, which a hole in the
	// times repeats, the one being made, and two the encoder is on or has waiting. The caller is held there when the
	// encoder is the slower, so a render's memory is the same whichever of composing and encoding is.
	constexpr size_t pictures_in_flight = 4;

	// The longest hole in the times a caller gives that is filled rather than refused: a time that far ahead is a
	// mistake, not a pause.
	constexpr double longest_gap_seconds = 60.0;

	// libaom's real-time speeds run from 5, the best, to 12, the fastest, and FFmpeg's own option stops at 8. The
	// faster the load - pixels a second - the faster the speed: 7 to 9 is where a desktop's cores keep 1080p at 30
	// frames a second in step with the picture being made.
	int encoder_speed(const sizei extent, const int frame_rate)
	{
		const auto pixels_a_second = static_cast<double>(extent.cx) * extent.cy * frame_rate;
		if (pixels_a_second <= 30e6) return 7;
		if (pixels_a_second <= 70e6) return 8;
		if (pixels_a_second <= 200e6) return 9;
		return 10;
	}

	// As many tile columns as the threads can use, none narrower than 256 pixels, and no more than 4 - or 8 from
	// 2560 wide - which is as many as libaom's row threading leaves worth having; as a power of two, as libaom takes it.
	int tile_columns_log2(const int width, const int threads)
	{
		const auto most = width >= 2560 ? 3 : 2;
		auto log2 = 0;
		while (log2 < most && (2 << log2) <= threads && (width >> (log2 + 1)) >= 256) ++log2;
		return log2;
	}

	std::string ffmpeg_error(const int code)
	{
		char text[AV_ERROR_MAX_STRING_SIZE] = {};
		av_strerror(code, text, sizeof(text));
		return text;
	}

	struct frame_deleter
	{
		void operator()(AVFrame* frame) const { av_frame_free(&frame); }
	};

	struct packet_deleter
	{
		void operator()(AVPacket* packet) const { av_packet_free(&packet); }
	};

	struct codec_deleter
	{
		void operator()(AVCodecContext* codec) const { avcodec_free_context(&codec); }
	};

	struct scaler_deleter
	{
		void operator()(SwsContext* scaler) const { sws_free_context(&scaler); }
	};

	struct resampler_deleter
	{
		void operator()(SwrContext* resampler) const { swr_free(&resampler); }
	};

	struct fifo_deleter
	{
		void operator()(AVAudioFifo* fifo) const { av_audio_fifo_free(fifo); }
	};

	// A muxer's file is closed first, as FFmpeg asks of a context whose I/O it opened.
	struct format_deleter
	{
		void operator()(AVFormatContext* format) const
		{
			if (format->pb) avio_closep(&format->pb);
			avformat_free_context(format);
		}
	};

	// The pictures not in use. One is handed out as a shared pointer that puts it back when the last reference goes -
	// the caller's, which keeps the picture a hole repeats, and each job the encoder is yet to run.
	struct picture_pool
	{
		std::mutex lock;
		std::condition_variable returned;
		std::vector<std::unique_ptr<AVFrame, frame_deleter>> idle;
	};

	void give_back(const std::shared_ptr<picture_pool>& pool, AVFrame* const picture)
	{
		{
			std::lock_guard guard(pool->lock);
			pool->idle.emplace_back(picture);
		}

		pool->returned.notify_one();
	}

	class ffmpeg_movie_writer final : public platform::movie_writer
	{
	public:
		explicit ffmpeg_movie_writer(const platform::movie_writer_request& request) : _request(request) {}

		~ffmpeg_movie_writer() override { abandon(); }

		ffmpeg_movie_writer(const ffmpeg_movie_writer&) = delete;
		ffmpeg_movie_writer& operator=(const ffmpeg_movie_writer&) = delete;

		bool open()
		{
			const auto& extent = _request.extent;

			if (extent.cx <= 0 || extent.cy <= 0 || _request.frame_rate <= 0)
			{
				return fail("invalid movie geometry");
			}

			const auto* const video = avcodec_find_encoder_by_name(video_encoder_name);
			if (!video) return fail("this FFmpeg has no AV1 encoder");

			const AVCodec* audio = nullptr;

			if (_request.with_audio)
			{
				audio = avcodec_find_encoder_by_name(audio_encoder_name);
				if (!audio) return fail("this FFmpeg has no AAC encoder");
			}

			const auto url = _request.path.str();
			AVFormatContext* format = nullptr;

			if (const auto made = avformat_alloc_output_context2(&format, nullptr, container_name, url.c_str());
			    made < 0 || !format)
			{
				return fail("cannot make an MP4 writer", made);
			}

			_format.reset(format);
			_video_packet.reset(av_packet_alloc());
			_audio_packet.reset(av_packet_alloc());
			if (!_video_packet || !_audio_packet) return fail("out of memory");

			if (!open_video(*video) || (audio && !open_audio(*audio))) return false;

			if (const auto created = avio_open2(&_format->pb, url.c_str(), AVIO_FLAG_WRITE, nullptr, nullptr);
			    created < 0)
			{
				return fail("cannot create the file", created);
			}

			_created_file = true;

			// The index in front, so the movie plays while it is still being copied or uploaded. The muxer makes it at the
			// end, by moving what it wrote, and so wants the file it is writing to be one it can read again.
			AVDictionary* options = nullptr;
			av_dict_set(&options, "movflags", "+faststart", 0);
			const auto started = avformat_write_header(_format.get(), &options);
			av_dict_free(&options);
			if (started < 0) return fail("cannot write the MP4's header", started);

			_worker = platform::create_serial_executor("movie encoder");
			if (!_worker) return fail("cannot start the worker that encodes the pictures");

			_writing = true;
			return true;
		}

		bool write_frame(const core::const_surface_ptr& surface, const double time) override
		{
			if (!_writing || _failed || !surface || surface->empty()) return false;

			const auto extent = surface->dimensions();

			if (extent.cx != _request.extent.cx || extent.cy != _request.extent.cy)
			{
				return refuse("frame does not match the movie geometry");
			}

			if (!is_packed(surface->format())) return refuse("frame is not packed 32-bit pixels");

			if (!std::isfinite(time) || time < 0.0) return refuse("a frame's time is not a time in the movie");

			const auto slot = static_cast<int64_t>(std::llround(time * _request.frame_rate));

			if (_next_slot < 0)
			{
				_next_slot = slot;
			}
			else if (slot < _next_slot)
			{
				return refuse("a frame is not after the one before it");
			}
			else if (slot - _next_slot > static_cast<int64_t>(longest_gap_seconds * _request.frame_rate))
			{
				return refuse("a frame is too far after the one before it");
			}

			// What came before shows until this frame does.
			while (_next_slot < slot)
			{
				if (!post_picture(_last, _next_slot++)) return false;
			}

			const auto waited = std::chrono::steady_clock::now();
			const auto picture = take_picture();
			if (!picture) return false;

			const auto converting = std::chrono::steady_clock::now();
			_wait_seconds += std::chrono::duration<double>(converting - waited).count();

			if (const auto writable = av_frame_make_writable(picture.get()); writable < 0)
			{
				return fail("cannot make a picture to convert into", writable);
			}

			// The fourth byte of a pixel is padding, not alpha: the picture is opaque.
			const uint8_t* const source[4] = {surface->pixels(), nullptr, nullptr, nullptr};
			const int stride[4] = {static_cast<int>(surface->stride()), 0, 0, 0};

			if (sws_scale(_scaler.get(), source, stride, 0, extent.cy, picture->data, picture->linesize) != extent.cy)
			{
				return fail("cannot convert a frame to YUV");
			}

			_convert_seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - converting).count();
			_last = picture;
			++_frames;
			return post_picture(picture, _next_slot++);
		}

		bool write_audio(const int16_t* samples, const size_t sample_count, const double time) override
		{
			if (!_writing || _failed || !_audio || !samples || sample_count == 0) return false;

			const auto channels = _audio->ch_layout.nb_channels;
			auto frames = static_cast<int64_t>(sample_count / static_cast<size_t>(channels));
			if (frames == 0) return true;

			if (!std::isfinite(time) || time < 0.0) return refuse("a sound's time is not a time in the movie");

			const auto rate = static_cast<double>(_audio->sample_rate);
			const auto start = static_cast<int64_t>(std::llround(time * rate));

			if (_audio_next < 0)
			{
				_audio_next = _audio_pts = start;
			}
			else if (start > _audio_next)
			{
				const auto gap = start - _audio_next;
				if (gap > static_cast<int64_t>(longest_gap_seconds * rate))
					return refuse("a sound is too far after the one before it");
				if (!append_silence(gap)) return false;
			}
			else if (start < _audio_next)
			{
				// The part already written is not written again.
				const auto overlap = std::min(frames, _audio_next - start);
				samples += overlap * channels;
				frames -= overlap;
				if (frames == 0) return true;
			}

			if (!append_samples(samples, static_cast<int>(frames))) return false;
			return encode_audio(false);
		}

		bool close() override
		{
			if (!_format || !_writing) return false;

			_writing = false;

			// The pictures already handed over are encoded and in the file before the end of it is written.
			stop_worker();

			auto ok = !_failed && send_and_drain(_video.get(), nullptr, _video_stream, _video_packet.get());

			if (ok && _audio)
			{
				ok = encode_audio(true) && send_and_drain(_audio.get(), nullptr, _audio_stream, _audio_packet.get());
			}

			if (ok)
			{
				if (const auto trailer = av_write_trailer(_format.get()); trailer < 0)
				{
					ok = fail("cannot finish the MP4", trailer);
				}
			}

			// The file's last bytes, and its index moved to the front, are on disk once this has returned.
			if (const auto closed = avio_closep(&_format->pb); ok && closed < 0)
				ok = fail("cannot close the file", closed);

			if (ok)
			{
				const auto per_frame = [this](const double seconds)
				{
					return _frames > 0 ? seconds * 1000.0 / static_cast<double>(_frames) : 0.0;
				};

				core::log(__FUNCTION__,
				          std::format("Wrote {}: {}x{} at {} fps, {} frames, {} kbit/s, speed {}; a frame took "
				                      "{:.1f} ms to convert and {:.1f} ms in the encoder, and waited {:.1f} ms "
				                      "for it",
				                      _request.path.name().sv(), _request.extent.cx, _request.extent.cy,
				                      _request.frame_rate, _frames, _video->bit_rate / 1000,
				                      encoder_speed(_request.extent, _request.frame_rate), per_frame(_convert_seconds),
				                      per_frame(_encode_seconds), per_frame(_wait_seconds)));
				_created_file = false; // The file is the caller's now.
			}

			release();
			return ok;
		}

		void abandon() override
		{
			_writing = false;
			_quitting = true;
			stop_worker();
			release();

			if (_created_file)
			{
				_created_file = false;
				platform::delete_file(_request.path);
			}
		}

		std::string last_error() const override
		{
			std::lock_guard guard(_error_lock);
			return _error;
		}

	private:
		bool open_video(const AVCodec& codec)
		{
			_video.reset(avcodec_alloc_context3(&codec));
			if (!_video) return fail("out of memory");

			auto* const encoder = _video.get();
			const auto& extent = _request.extent;
			const auto fps = _request.frame_rate;
			const auto threads = std::clamp(av_cpu_count(), 1, most_encoder_threads);
			const auto speed = encoder_speed(extent, fps);

			encoder->width = extent.cx;
			encoder->height = extent.cy;
			encoder->pix_fmt = AV_PIX_FMT_YUV420P;
			encoder->time_base = {1, fps};
			encoder->framerate = {fps, 1};
			encoder->sample_aspect_ratio = {1, 1};
			encoder->gop_size = std::max(1, static_cast<int>(std::lround(key_frame_seconds * fps)));
			encoder->max_b_frames = 0;
			encoder->thread_count = threads;
			encoder->bit_rate = _request.video_bitrate > 0 ? _request.video_bitrate
			                                               : av_default_movie_bitrate(extent, fps);

			// What the converted pictures are in, said once to every player.
			encoder->color_primaries = AVCOL_PRI_BT709;
			encoder->color_trc = AVCOL_TRC_BT709;
			encoder->colorspace = AVCOL_SPC_BT709;
			encoder->color_range = AVCOL_RANGE_MPEG;
			encoder->chroma_sample_location = AVCHROMA_LOC_LEFT;

			// An MP4 holds the sequence header apart from the pictures, which libaom's wrapper makes only when asked.
			if (_format->oformat->flags & AVFMT_GLOBALHEADER) encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

			// Real-time usage never looks ahead, so a frame comes out as it goes in, and the bitrate is held as it
			// is asked: a render's size is what its panel said it would be.
			AVDictionary* options = nullptr;
			av_dict_set(&options, "usage", "realtime", 0);
			av_dict_set_int(&options, "cpu-used", std::min(speed, 8), 0);
			av_dict_set_int(&options, "row-mt", 1, 0);
			av_dict_set_int(&options, "tile-columns", tile_columns_log2(extent.cx, threads), 0);
			av_dict_set_int(&options, "lag-in-frames", 0, 0);
			// The speeds above FFmpeg's own range are libaom's, reached through its options.
			if (speed > 8) av_dict_set(&options, "aom-params", std::format("cpu-used={}", speed).c_str(), 0);

			const auto opened = avcodec_open2(encoder, &codec, &options);

			if (opened >= 0 && av_dict_count(options) > 0)
			{
				core::log(__FUNCTION__, std::format("the AV1 encoder ignored {} option(s)", av_dict_count(options)));
			}

			av_dict_free(&options);
			if (opened < 0) return fail("the AV1 encoder would not open", opened);

			_video_stream = avformat_new_stream(_format.get(), nullptr);
			if (!_video_stream) return fail("out of memory");

			if (const auto described = avcodec_parameters_from_context(_video_stream->codecpar, encoder); described < 0)
			{
				return fail("cannot describe the video", described);
			}

			_video_stream->time_base = encoder->time_base;
			_video_stream->avg_frame_rate = encoder->framerate;
			_video_stream->sample_aspect_ratio = encoder->sample_aspect_ratio;

			_pool = std::make_shared<picture_pool>();

			for (size_t i = 0; i < pictures_in_flight; ++i)
			{
				std::unique_ptr<AVFrame, frame_deleter> picture(av_frame_alloc());
				if (!picture) return fail("out of memory");

				picture->format = encoder->pix_fmt;
				picture->width = extent.cx;
				picture->height = extent.cy;
				picture->color_primaries = encoder->color_primaries;
				picture->color_trc = encoder->color_trc;
				picture->colorspace = encoder->colorspace;
				picture->color_range = encoder->color_range;
				picture->chroma_location = encoder->chroma_sample_location;
				picture->duration = 1;

				if (const auto buffered = av_frame_get_buffer(picture.get(), 0); buffered < 0)
				{
					return fail("cannot make a picture to convert into", buffered);
				}

				_pool->idle.push_back(std::move(picture));
			}

			return open_scaler();
		}

		// From the packed pixels a surface holds to the 4:2:0 the encoder takes, the matrix set where swscale would
		// otherwise take BT.601's for any YUV: the picture is full range RGB, and leaves as BT.709's limited range.
		bool open_scaler()
		{
			const auto& extent = _request.extent;
			_scaler.reset(sws_alloc_context());
			if (!_scaler) return fail("out of memory");

			_scaler->src_w = _scaler->dst_w = extent.cx;
			_scaler->src_h = _scaler->dst_h = extent.cy;
			_scaler->src_format = AV_PIX_FMT_BGR0;
			_scaler->dst_format = AV_PIX_FMT_YUV420P;
			_scaler->flags = SWS_BICUBIC | SWS_ACCURATE_RND;

			if (const auto initialised = sws_init_context(_scaler.get(), nullptr, nullptr); initialised < 0)
			{
				return fail("cannot convert pixels to YUV", initialised);
			}

			const auto* const bt709 = sws_getCoefficients(SWS_CS_ITU709);

			if (sws_setColorspaceDetails(_scaler.get(), bt709, 1, bt709, 0, 0, 1 << 16, 1 << 16) < 0)
			{
				return fail("cannot set the colour matrix of the conversion");
			}

			return true;
		}

		bool open_audio(const AVCodec& codec)
		{
			_audio.reset(avcodec_alloc_context3(&codec));
			if (!_audio) return fail("out of memory");

			auto* const encoder = _audio.get();
			const auto channels = std::max(1, _request.channels);
			const auto rate = std::max(8000, _request.sample_rate);

			encoder->sample_fmt = AV_SAMPLE_FMT_FLTP;
			encoder->sample_rate = rate;
			encoder->time_base = {1, rate};
			encoder->bit_rate = std::max(1, _request.audio_bitrate);
			av_channel_layout_default(&encoder->ch_layout, channels);
			if (_format->oformat->flags & AVFMT_GLOBALHEADER) encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

			if (const auto opened = avcodec_open2(encoder, &codec, nullptr); opened < 0)
			{
				return fail("the AAC encoder would not open", opened);
			}

			_audio_stream = avformat_new_stream(_format.get(), nullptr);
			if (!_audio_stream) return fail("out of memory");

			if (const auto described = avcodec_parameters_from_context(_audio_stream->codecpar, encoder); described < 0)
			{
				return fail("cannot describe the sound", described);
			}

			_audio_stream->time_base = encoder->time_base;

			// The caller's samples are 16-bit and interleaved; the encoder's are planar floats.
			SwrContext* resampler = nullptr;

			if (const auto made = swr_alloc_set_opts2(&resampler, &encoder->ch_layout, AV_SAMPLE_FMT_FLTP, rate,
			                                          &encoder->ch_layout, AV_SAMPLE_FMT_S16, rate, 0, nullptr);
			    made < 0)
			{
				return fail("cannot convert sound for the encoder", made);
			}

			_resampler.reset(resampler);
			if (const auto ready = swr_init(resampler); ready < 0)
				return fail("cannot convert sound for the encoder", ready);

			// The encoder takes frames of one length - 1024 samples - and a caller's chunks are any.
			const auto frame_size = std::max(1, encoder->frame_size);
			_fifo.reset(av_audio_fifo_alloc(AV_SAMPLE_FMT_FLTP, channels, frame_size * 4));
			if (!_fifo) return fail("out of memory");

			_audio_frame.reset(av_frame_alloc());
			if (!_audio_frame) return fail("out of memory");

			_audio_frame->format = encoder->sample_fmt;
			_audio_frame->sample_rate = rate;
			_audio_frame->nb_samples = frame_size;
			if (const auto copied = av_channel_layout_copy(&_audio_frame->ch_layout, &encoder->ch_layout); copied < 0)
			{
				return fail("out of memory", copied);
			}

			if (const auto buffered = av_frame_get_buffer(_audio_frame.get(), 0); buffered < 0)
			{
				return fail("cannot make a frame of sound", buffered);
			}

			_planes.assign(static_cast<size_t>(channels), {});
			return true;
		}

		// The next picture to convert into, once the encoder has finished with one. Empty once the writer has failed,
		// which is also what lets go a caller waiting here.
		std::shared_ptr<AVFrame> take_picture()
		{
			std::unique_lock lock(_pool->lock);
			_pool->returned.wait(lock, [this] { return !_pool->idle.empty() || _failed; });
			if (_failed) return {};

			AVFrame* const picture = _pool->idle.back().release();
			_pool->idle.pop_back();
			lock.unlock();

			return {picture, [pool = _pool](AVFrame* done) { give_back(pool, done); }};
		}

		// Hands a converted picture to the worker, to be encoded as the frame of this slot. A hole in the times is a
		// picture handed over again, so one picture may be in several jobs, which the worker runs one after another.
		bool post_picture(const std::shared_ptr<AVFrame>& picture, const int64_t slot)
		{
			if (!picture) return fail("there is no picture to repeat");

			if (!_worker->post([this, picture, slot] { encode_picture(*picture, slot); }))
			{
				return fail("the worker that encodes the pictures has stopped");
			}

			return true;
		}

		// On the worker. Frames arrive in the order they were written, so the encoder and the file see them so; after
		// a failure, or an abandon, the jobs left only let go of their pictures.
		void encode_picture(AVFrame& picture, const int64_t slot)
		{
			if (_failed || _quitting) return;

			const auto began = std::chrono::steady_clock::now();
			picture.pts = slot;
			send_and_drain(_video.get(), &picture, _video_stream, _video_packet.get());
			_encode_seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
		}

		// Ends the worker once it has run what it was handed: for a writer that has failed or been abandoned, no more
		// than letting go of the pictures.
		void stop_worker()
		{
			if (!_worker) return;

			_worker->stop();
			_worker.reset();
		}

		// Sound the encoder has enough of is cut into its frames and encoded; at the end, what is left is a short
		// frame of its own.
		bool encode_audio(const bool flush)
		{
			const auto frame_size = std::max(1, _audio->frame_size);

			while (av_audio_fifo_size(_fifo.get()) >= frame_size || (flush && av_audio_fifo_size(_fifo.get()) > 0))
			{
				const auto count = std::min(av_audio_fifo_size(_fifo.get()), frame_size);

				if (const auto writable = av_frame_make_writable(_audio_frame.get()); writable < 0)
				{
					return fail("cannot make a frame of sound", writable);
				}

				_audio_frame->nb_samples = count;

				if (av_audio_fifo_read(_fifo.get(), std::bit_cast<void* const*>(_audio_frame->extended_data), count) !=
				    count)
				{
					return fail("cannot read the sound waiting to be encoded");
				}

				_audio_frame->pts = _audio_pts;
				_audio_pts += count;
				if (!send_and_drain(_audio.get(), _audio_frame.get(), _audio_stream, _audio_packet.get())) return false;
			}

			return true;
		}

		bool append_samples(const int16_t* samples, const int frames)
		{
			std::vector<uint8_t*> planes;

			for (auto& plane : _planes)
			{
				plane.resize(static_cast<size_t>(frames));
				planes.push_back(std::bit_cast<uint8_t*>(plane.data()));
			}

			const auto* const input = std::bit_cast<const uint8_t*>(samples);
			const auto converted = swr_convert(_resampler.get(), planes.data(), frames, &input, frames);
			if (converted < 0) return fail("cannot convert sound for the encoder", converted);

			if (av_audio_fifo_write(_fifo.get(), std::bit_cast<void* const*>(planes.data()), converted) != converted)
			{
				return fail("cannot queue sound for the encoder");
			}

			_audio_next += converted;
			return true;
		}

		// Silence of this many sample frames, which is what a hole in a sound's times plays.
		bool append_silence(const int64_t frames)
		{
			const auto channels = static_cast<size_t>(_audio->ch_layout.nb_channels);
			constexpr int64_t most = 8192;
			const std::vector<int16_t> quiet(static_cast<size_t>(std::min(frames, most)) * channels, 0);

			for (auto left = frames; left > 0; left -= most)
			{
				if (!append_samples(quiet.data(), static_cast<int>(std::min(left, most)))) return false;
			}

			return true;
		}

		// Hands a frame - or the end, given none - to an encoder and writes every packet it has ready. The picture's
		// encoder is the worker's and the sound's the caller's, each with a packet of its own; the file is the one thing
		// they share.
		bool send_and_drain(AVCodecContext* const encoder, const AVFrame* const frame, AVStream* const stream,
		                    AVPacket* const packet)
		{
			if (const auto sent = avcodec_send_frame(encoder, frame); sent < 0 && sent != AVERROR_EOF)
			{
				return fail("an encoder refused a frame", sent);
			}

			for (;;)
			{
				const auto received = avcodec_receive_packet(encoder, packet);
				if (received == AVERROR(EAGAIN) || received == AVERROR_EOF) return true;
				if (received < 0) return fail("an encoder failed", received);

				av_packet_rescale_ts(packet, encoder->time_base, stream->time_base);
				packet->stream_index = stream->index;

				// Takes the packet whatever the answer, so there is nothing to free.
				std::lock_guard guard(_file_lock);

				if (const auto written = av_interleaved_write_frame(_format.get(), packet); written < 0)
				{
					return fail("cannot write to the file", written);
				}
			}
		}

		// A request the writer will not take, as a frame that is out of order: the reason is kept for last_error, and the
		// movie goes on as it was.
		bool refuse(const std::string_view what)
		{
			core::log(__FUNCTION__, what);

			std::lock_guard guard(_error_lock);
			if (!_failed) _error = std::string(what);
			return false;
		}

		// One place records a failure of the writer's own, so a render that stops has a reason to report rather than
		// just an absent file. The first is the cause of the rest, and every call after it answers false.
		bool fail(const std::string_view what, const int code = 0)
		{
			auto text = code < 0 ? std::format("{}: {}", what, ffmpeg_error(code)) : std::string(what);
			core::log(__FUNCTION__, text);

			{
				std::lock_guard guard(_error_lock);

				if (!_failed)
				{
					_error = std::move(text);
					_failed = true;
				}
			}

			// A caller held for a picture is let go to find it has none.
			if (_pool)
			{
				{
					std::lock_guard guard(_pool->lock);
				}

				_pool->returned.notify_all();
			}

			return false;
		}

		// Everything FFmpeg holds, the file closed first when the muxer's header was written and its trailer was not. The
		// worker is gone by now, so nothing is using any of it.
		void release()
		{
			_last.reset();
			_pool.reset();
			_fifo.reset();
			_audio_frame.reset();
			_resampler.reset();
			_scaler.reset();
			_video_packet.reset();
			_audio_packet.reset();
			_video.reset();
			_audio.reset();
			_video_stream = nullptr;
			_audio_stream = nullptr;
			_format.reset();
		}

		platform::movie_writer_request _request;
		std::unique_ptr<AVFormatContext, format_deleter> _format;
		std::unique_ptr<AVCodecContext, codec_deleter> _video;
		std::unique_ptr<AVCodecContext, codec_deleter> _audio;
		std::unique_ptr<AVFrame, frame_deleter> _audio_frame;
		std::unique_ptr<AVPacket, packet_deleter> _video_packet;
		std::unique_ptr<AVPacket, packet_deleter> _audio_packet;
		std::unique_ptr<SwsContext, scaler_deleter> _scaler;
		std::unique_ptr<SwrContext, resampler_deleter> _resampler;
		std::unique_ptr<AVAudioFifo, fifo_deleter> _fifo;
		// Owned by the format context, which is why they are never freed here.
		AVStream* _video_stream = nullptr;
		AVStream* _audio_stream = nullptr;
		// Planar floats a chunk of sound is converted into before the queue takes it.
		std::vector<std::vector<float>> _planes;
		// The pictures to convert into, and the last of them made, which a hole in the times shows again.
		std::shared_ptr<picture_pool> _pool;
		std::shared_ptr<AVFrame> _last;
		// What a failure or a refusal said last; the lock is because the worker is where a failure may be found.
		mutable std::mutex _error_lock;
		std::string _error;
		// Taken to write to the file, which the worker's pictures and the caller's sound are both written into.
		std::mutex _file_lock;
		std::atomic_bool _failed = false;
		std::atomic_bool _quitting = false;
		// The slot the next frame is due at, and so what a hole is filled up to; unset until the first frame.
		int64_t _next_slot = -1;
		int64_t _frames = 0;
		// What a frame costs: converting it, waiting for the encoder to take it, and encoding it - the last on the
		// worker - which is where a render's time goes.
		double _convert_seconds = 0.0;
		double _wait_seconds = 0.0;
		double _encode_seconds = 0.0;
		// The sample the next sound is due at, and the first sample of the next frame of sound the encoder is given.
		int64_t _audio_next = -1;
		int64_t _audio_pts = 0;
		bool _created_file = false;
		bool _writing = false;
		// Last, so it is stopped before anything it uses is let go.
		platform::serial_executor_ptr _worker;
	};
}

int av_default_movie_bitrate(const sizei extent, const int frame_rate)
{
	const auto bits = static_cast<double>(extent.cx) * extent.cy * std::max(1, frame_rate) * default_bits_per_pixel;
	return static_cast<int>(std::clamp(bits, min_bitrate, max_bitrate));
}

bool av_can_write_movies()
{
	// Asked of the encoders FFmpeg was configured with, not assumed: a build without libaom has no AV1 encoder, and
	// the answer belongs to the build, not the platform.
	static const auto answer = [function = __FUNCTION__]
	{
		const auto has_video = avcodec_find_encoder_by_name(video_encoder_name) != nullptr;
		const auto has_audio = avcodec_find_encoder_by_name(audio_encoder_name) != nullptr;

		AVFormatContext* format = nullptr;
		const auto has_container = avformat_alloc_output_context2(&format, nullptr, container_name, nullptr) >= 0 &&
		                           format != nullptr;
		if (format) avformat_free_context(format);

		if (!has_video || !has_audio || !has_container)
		{
			core::log(function, std::format("required movie encoders unavailable (AV1: {}, AAC: {}, MP4: {})",
			                                has_video, has_audio, has_container));
		}

		return has_video && has_audio && has_container;
	}();

	return answer;
}

platform::movie_writer_ptr av_create_movie_writer(const platform::movie_writer_request& request)
{
	auto writer = std::make_shared<ffmpeg_movie_writer>(request);

	if (!writer->open())
	{
		core::log(__FUNCTION__, std::format("cannot write {}: {}", request.path.name().sv(), writer->last_error()));
		writer->abandon();
		return {};
	}

	return writer;
}
