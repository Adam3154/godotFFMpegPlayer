#include "ffmpeg_decoder.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace hwvp {

static std::string ffmpeg_error(int code) {
	char buffer[AV_ERROR_MAX_STRING_SIZE] = {};
	av_strerror(code, buffer, sizeof(buffer));
	return std::string(buffer);
}

static double elapsed_ms(std::chrono::steady_clock::time_point start) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

FFmpegDecoder::FFmpegDecoder() {
	receive_frame = av_frame_alloc();
	software_frame = av_frame_alloc();
	rgba_frame = av_frame_alloc();
	packet = av_packet_alloc();
}

FFmpegDecoder::~FFmpegDecoder() {
	close();
	av_packet_free(&packet);
	av_frame_free(&receive_frame);
	av_frame_free(&software_frame);
	av_frame_free(&rgba_frame);
}

bool FFmpegDecoder::open(const std::string &path, bool prefer_hardware) {
	close();

	source_path = path;
	info = DecoderInfo();
	abort_requested = false;
	paused = false;
	playing = false;
	finished = false;
	frame_duration = 1.0 / 30.0;
	decoded_frame_index = 0;
	last_decoded_frame_time = 0.0;
	read_eof = false;
	sent_flush_packet = false;
	set_playback_position_locked(0.0);
	stats = DecoderStats();
	stats_window_started_at = std::chrono::steady_clock::now();
	stats_window_frames = 0;

	int result = avformat_open_input(&format_ctx, source_path.c_str(), nullptr, nullptr);
	if (result < 0) {
		set_error("avformat_open_input failed: " + ffmpeg_error(result));
		teardown_ffmpeg();
		return false;
	}

	result = avformat_find_stream_info(format_ctx, nullptr);
	if (result < 0) {
		set_error("avformat_find_stream_info failed: " + ffmpeg_error(result));
		teardown_ffmpeg();
		return false;
	}

	if (!open_video_stream(prefer_hardware)) {
		teardown_ffmpeg();
		return false;
	}

	open_audio_stream();

	info.width = video_ctx->width;
	info.height = video_ctx->height;
	if (format_ctx->duration > 0) {
		info.duration_seconds = static_cast<double>(format_ctx->duration) / AV_TIME_BASE;
	}

	opened = true;
	worker = std::thread(&FFmpegDecoder::decode_loop, this);
	return true;
}

void FFmpegDecoder::close() {
	abort_requested = true;
	state_cv.notify_all();
	if (worker.joinable()) {
		worker.join();
	}

	opened = false;
	playing = false;
	paused = false;
	read_eof = false;
	sent_flush_packet = false;
	clear_queues();
	teardown_ffmpeg();
}

void FFmpegDecoder::play() {
	if (!opened) {
		return;
	}
	finished = false;
	paused = false;
	playing = true;
	state_cv.notify_all();
}

void FFmpegDecoder::pause() {
	paused = true;
}

void FFmpegDecoder::stop() {
	if (!opened) {
		return;
	}
	playing = false;
	paused = false;
	finished = false;
	seek(0.0);
}

void FFmpegDecoder::seek(double seconds) {
	if (!opened || !format_ctx || video_stream_index < 0) {
		return;
	}

	std::lock_guard<std::mutex> ffmpeg_lock(ffmpeg_mutex);
	int64_t timestamp = static_cast<int64_t>(seconds / av_q2d(video_time_base));
	av_seek_frame(format_ctx, video_stream_index, timestamp, AVSEEK_FLAG_BACKWARD);
	if (video_ctx) {
		avcodec_flush_buffers(video_ctx);
	}
	if (audio_ctx) {
		avcodec_flush_buffers(audio_ctx);
	}
	read_eof = false;
	sent_flush_packet = false;
	decoded_frame_index = 0;
	{
		std::lock_guard<std::mutex> lock(state_mutex);
		last_decoded_frame_time = std::max(0.0, seconds);
	}
	set_playback_position_locked(std::max(0.0, seconds));
	finished = false;
	clear_queues();
	state_cv.notify_all();
}

void FFmpegDecoder::set_loop(bool loop) {
	looping = loop;
}

bool FFmpegDecoder::pop_frame(VideoFrame &frame) {
	std::lock_guard<std::mutex> lock(frame_mutex);
	if (ready_frames.empty()) {
		return false;
	}
	frame = std::move(ready_frames.front());
	ready_frames.pop_front();
	return true;
}

bool FFmpegDecoder::pop_frame_for_position(VideoFrame &frame) {
	const double position = get_playback_position();
	std::lock_guard<std::mutex> lock(frame_mutex);
	bool found = false;
	while (!ready_frames.empty() && ready_frames.front().pts_seconds <= position) {
		frame = std::move(ready_frames.front());
		ready_frames.pop_front();
		found = true;
	}
	return found;
}

DecoderInfo FFmpegDecoder::get_info() const {
	std::lock_guard<std::mutex> lock(state_mutex);
	return info;
}

DecoderStats FFmpegDecoder::get_stats() const {
	std::lock_guard<std::mutex> lock(stats_mutex);
	DecoderStats copy = stats;
	{
		std::lock_guard<std::mutex> frame_lock(frame_mutex);
		copy.ready_frames = ready_frames.size();
	}
	return copy;
}

bool FFmpegDecoder::is_open() const {
	return opened;
}

bool FFmpegDecoder::is_playing() const {
	return playing && !paused;
}

bool FFmpegDecoder::is_finished() const {
	return finished;
}

void FFmpegDecoder::update(double p_delta) {
	if (playing && !paused) {
		std::lock_guard<std::mutex> lock(state_mutex);
		playback_position += p_delta;
	}
}

double FFmpegDecoder::get_playback_position() const {
	std::lock_guard<std::mutex> lock(state_mutex);
	return playback_position;
}

double FFmpegDecoder::get_end_position() const {
	std::lock_guard<std::mutex> lock(state_mutex);
	return last_decoded_frame_time + frame_duration;
}

void FFmpegDecoder::mark_playback_complete() {
	playing = false;
	paused = false;
}

AVPixelFormat FFmpegDecoder::choose_hw_format(AVCodecContext *ctx, const AVPixelFormat *pix_fmts) {
	FFmpegDecoder *owner = static_cast<FFmpegDecoder *>(ctx ? ctx->opaque : nullptr);
	if (!owner) {
		return pix_fmts[0];
	}

	for (const AVPixelFormat *p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
		if (*p == owner->hw_pix_fmt) {
			return *p;
		}
	}
	return pix_fmts[0];
}

bool FFmpegDecoder::open_video_stream(bool prefer_hardware) {
	const AVCodec *found_decoder = nullptr;
	int result = av_find_best_stream(format_ctx, AVMEDIA_TYPE_VIDEO, -1, -1, &found_decoder, 0);
	if (result < 0) {
		set_error("No video stream found: " + ffmpeg_error(result));
		return false;
	}
	const AVCodec *decoder = found_decoder;

	video_stream_index = result;
	AVStream *stream = format_ctx->streams[video_stream_index];
	video_time_base = stream->time_base;
	if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0) {
		frame_duration = av_q2d(av_inv_q(stream->avg_frame_rate));
	} else if (stream->r_frame_rate.num > 0 && stream->r_frame_rate.den > 0) {
		frame_duration = av_q2d(av_inv_q(stream->r_frame_rate));
	}
	if (frame_duration <= 0.0 || frame_duration > 1.0) {
		frame_duration = 1.0 / 30.0;
	}
	info.codec_name = decoder && decoder->name ? decoder->name : "";

	video_ctx = avcodec_alloc_context3(decoder);
	if (!video_ctx) {
		set_error("avcodec_alloc_context3 failed");
		return false;
	}

	result = avcodec_parameters_to_context(video_ctx, stream->codecpar);
	if (result < 0) {
		set_error("avcodec_parameters_to_context failed: " + ffmpeg_error(result));
		return false;
	}

	video_ctx->pkt_timebase = stream->time_base;
	video_ctx->thread_count = 0;
	video_ctx->opaque = this;

	if (prefer_hardware) {
		for (int i = 0;; i++) {
			const AVCodecHWConfig *config = avcodec_get_hw_config(decoder, i);
			if (!config) {
				break;
			}

			if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && config->device_type == AV_HWDEVICE_TYPE_D3D11VA) {
				if (init_hw_device(config->device_type)) {
					hw_pix_fmt = config->pix_fmt;
					video_ctx->hw_device_ctx = av_buffer_ref(hw_device_ctx);
					video_ctx->get_format = &FFmpegDecoder::choose_hw_format;
					info.using_hardware = true;
					info.hardware_name = av_hwdevice_get_type_name(config->device_type);
				}
				break;
			}
		}
	}

	result = avcodec_open2(video_ctx, decoder, nullptr);
	if (result < 0 && info.using_hardware) {
		av_buffer_unref(&hw_device_ctx);
		hw_pix_fmt = AV_PIX_FMT_NONE;
		info.using_hardware = false;
		info.hardware_name.clear();
		video_ctx->get_format = nullptr;
		result = avcodec_open2(video_ctx, decoder, nullptr);
	}

	if (result < 0) {
		set_error("avcodec_open2 video failed: " + ffmpeg_error(result));
		return false;
	}

	return true;
}

bool FFmpegDecoder::open_audio_stream() {
	const AVCodec *found_decoder = nullptr;
	int result = av_find_best_stream(format_ctx, AVMEDIA_TYPE_AUDIO, -1, -1, &found_decoder, 0);
	const AVCodec *decoder = found_decoder;
	if (result < 0 || !decoder) {
		audio_stream_index = -1;
		return false;
	}

	audio_stream_index = result;
	audio_ctx = avcodec_alloc_context3(decoder);
	if (!audio_ctx) {
		return false;
	}

	result = avcodec_parameters_to_context(audio_ctx, format_ctx->streams[audio_stream_index]->codecpar);
	if (result < 0) {
		return false;
	}

	result = avcodec_open2(audio_ctx, decoder, nullptr);
	return result >= 0;
}

bool FFmpegDecoder::init_hw_device(AVHWDeviceType type) {
	int result = av_hwdevice_ctx_create(&hw_device_ctx, type, nullptr, nullptr, 0);
	return result >= 0;
}

void FFmpegDecoder::decode_loop() {
	while (!abort_requested) {
		{
			std::unique_lock<std::mutex> lock(state_mutex);
			state_cv.wait(lock, [&]() {
				return abort_requested || (playing && !paused);
			});
		}

		if (abort_requested) {
			break;
		}

		if (finished) {
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			continue;
		}

		{
			std::unique_lock<std::mutex> frame_lock(frame_mutex);
			if (ready_frames.size() >= max_ready_frames) {
				frame_lock.unlock();
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
				continue;
			}
		}

		int result = 0;
		bool format_reached_eof = false;
		bool decoder_drained = false;
		{
			std::lock_guard<std::mutex> ffmpeg_lock(ffmpeg_mutex);
			if (read_eof) {
				if (!sent_flush_packet) {
					result = avcodec_send_packet(video_ctx, nullptr);
					sent_flush_packet = true;
					if (result < 0 && result != AVERROR_EOF) {
						set_error("avcodec_send_packet flush failed: " + ffmpeg_error(result));
						finished = true;
					}
				}
				decoder_drained = receive_video_frames();
				if (result != AVERROR_EOF) {
					result = decoder_drained ? AVERROR_EOF : AVERROR(EAGAIN);
				}
			} else {
				result = av_read_frame(format_ctx, packet);
				format_reached_eof = result == AVERROR_EOF;
			}
			if (result >= 0) {
				decode_packet(packet);
			}
		}
		if (format_reached_eof) {
			read_eof = true;
			continue;
		}

		if (decoder_drained) {
			finished = true;
			continue;
		}

		if (result < 0) {
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			continue;
		}

		av_packet_unref(packet);
	}
}

void FFmpegDecoder::decode_packet(AVPacket *pkt) {
	if (pkt->stream_index == video_stream_index) {
		int result = avcodec_send_packet(video_ctx, pkt);
		if (result >= 0 || result == AVERROR(EAGAIN)) {
			receive_video_frames();
		}
	} else if (audio_ctx && pkt->stream_index == audio_stream_index) {
		avcodec_send_packet(audio_ctx, pkt);
	}
}

bool FFmpegDecoder::receive_video_frames() {
	while (true) {
		{
			std::lock_guard<std::mutex> lock(frame_mutex);
			if (ready_frames.size() >= max_ready_frames) {
				return false;
			}
		}

		int result = avcodec_receive_frame(video_ctx, receive_frame);
		if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
			return result == AVERROR_EOF;
		}
		if (result < 0) {
			set_error("avcodec_receive_frame failed: " + ffmpeg_error(result));
			return true;
		}

		VideoFrame frame;
		if (convert_video_frame(receive_frame, frame)) {
			std::lock_guard<std::mutex> lock(frame_mutex);
			if (ready_frames.size() < max_ready_frames) {
				ready_frames.push_back(std::move(frame));
			}
		}
		av_frame_unref(receive_frame);
	}
}

bool FFmpegDecoder::convert_video_frame(AVFrame *frame, VideoFrame &out_frame) {
	auto decode_start = std::chrono::steady_clock::now();
	double transfer_ms = 0.0;
	double sws_ms = 0.0;
	const double frame_time = get_frame_time(frame, decoded_frame_index);
	AVFrame *source = frame;
	if (info.using_hardware && frame->format == hw_pix_fmt) {
		av_frame_unref(software_frame);
		auto transfer_start = std::chrono::steady_clock::now();
		int result = av_hwframe_transfer_data(software_frame, frame, 0);
		transfer_ms = elapsed_ms(transfer_start);
		if (result < 0) {
			set_error("av_hwframe_transfer_data failed: " + ffmpeg_error(result));
			return false;
		}
		source = software_frame;
	}

	int width = source->width;
	int height = source->height;
	if (width <= 0 || height <= 0) {
		return false;
	}

	sws_ctx = sws_getCachedContext(
			sws_ctx,
			width,
			height,
			static_cast<AVPixelFormat>(source->format),
			width,
			height,
			AV_PIX_FMT_RGBA,
			SWS_BILINEAR,
			nullptr,
			nullptr,
			nullptr);

	if (!sws_ctx) {
		set_error("sws_getCachedContext failed");
		return false;
	}

	out_frame.width = width;
	out_frame.height = height;
	out_frame.rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
	uint8_t *dst_data[4] = { out_frame.rgba.data(), nullptr, nullptr, nullptr };
	int dst_linesize[4] = { width * 4, 0, 0, 0 };

	auto sws_start = std::chrono::steady_clock::now();
	int result = sws_scale(sws_ctx, source->data, source->linesize, 0, height, dst_data, dst_linesize);
	sws_ms = elapsed_ms(sws_start);
	if (result <= 0) {
		set_error("sws_scale failed");
		return false;
	}

	out_frame.pts_seconds = frame_time;
	decoded_frame_index++;
	{
		std::lock_guard<std::mutex> lock(state_mutex);
		last_decoded_frame_time = frame_time;
	}
	update_decode_stats(elapsed_ms(decode_start), transfer_ms, sws_ms);
	return true;
}

double FFmpegDecoder::get_frame_time(const AVFrame *frame, uint64_t fallback_index) const {
	if (!frame) {
		return static_cast<double>(fallback_index) * frame_duration;
	}

	int64_t timestamp = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
	if (timestamp != AV_NOPTS_VALUE) {
		return timestamp * av_q2d(video_time_base);
	}

	return static_cast<double>(fallback_index) * frame_duration;
}

void FFmpegDecoder::set_playback_position_locked(double seconds) {
	std::lock_guard<std::mutex> lock(state_mutex);
	playback_position = seconds;
}

void FFmpegDecoder::clear_queues() {
	std::lock_guard<std::mutex> lock(frame_mutex);
	ready_frames.clear();
}

void FFmpegDecoder::set_error(const std::string &message) {
	std::lock_guard<std::mutex> lock(state_mutex);
	info.error = message;
}

void FFmpegDecoder::update_decode_stats(double decode_ms, double transfer_ms, double sws_ms) {
	std::lock_guard<std::mutex> lock(stats_mutex);
	const double alpha = 0.08;
	stats.decode_frame_ms = stats.decode_frame_ms == 0.0 ? decode_ms : stats.decode_frame_ms * (1.0 - alpha) + decode_ms * alpha;
	stats.hw_transfer_ms = stats.hw_transfer_ms == 0.0 ? transfer_ms : stats.hw_transfer_ms * (1.0 - alpha) + transfer_ms * alpha;
	stats.sws_convert_ms = stats.sws_convert_ms == 0.0 ? sws_ms : stats.sws_convert_ms * (1.0 - alpha) + sws_ms * alpha;
	stats.decoded_frames++;
	stats_window_frames++;

	double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - stats_window_started_at).count();
	if (seconds >= 0.5) {
		stats.decoded_fps = stats_window_frames / seconds;
		stats_window_frames = 0;
		stats_window_started_at = std::chrono::steady_clock::now();
	}
}

void FFmpegDecoder::teardown_ffmpeg() {
	if (sws_ctx) {
		sws_freeContext(sws_ctx);
		sws_ctx = nullptr;
	}
	if (video_ctx) {
		avcodec_free_context(&video_ctx);
	}
	if (audio_ctx) {
		avcodec_free_context(&audio_ctx);
	}
	if (format_ctx) {
		avformat_close_input(&format_ctx);
	}
	if (hw_device_ctx) {
		av_buffer_unref(&hw_device_ctx);
	}
	video_stream_index = -1;
	audio_stream_index = -1;
	hw_pix_fmt = AV_PIX_FMT_NONE;
}

} // namespace hwvp
