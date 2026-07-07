#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libswscale/swscale.h>
}

namespace hwvp {

struct VideoFrame {
	double pts_seconds = 0.0;
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgba;
};

struct DecoderInfo {
	int width = 0;
	int height = 0;
	double duration_seconds = 0.0;
	bool using_hardware = false;
	std::string hardware_name;
	std::string codec_name;
	std::string error;
};

struct DecoderStats {
	double hw_transfer_ms = 0.0;
	double sws_convert_ms = 0.0;
	double decode_frame_ms = 0.0;
	double decoded_fps = 0.0;
	size_t ready_frames = 0;
	uint64_t decoded_frames = 0;
};

class FFmpegDecoder {
public:
	FFmpegDecoder();
	~FFmpegDecoder();

	bool open(const std::string &path, bool prefer_hardware);
	void close();

	void play();
	void pause();
	void stop();
	void seek(double seconds);
	void set_loop(bool loop);

	bool pop_frame(VideoFrame &frame);
	bool pop_frame_for_position(VideoFrame &frame);
	DecoderInfo get_info() const;
	DecoderStats get_stats() const;
	bool is_open() const;
	bool is_playing() const;
	bool is_finished() const;
	void update(double p_delta);
	double get_playback_position() const;
	double get_end_position() const;
	void mark_playback_complete();

private:
	static AVPixelFormat choose_hw_format(AVCodecContext *ctx, const AVPixelFormat *pix_fmts);

	bool open_video_stream(bool prefer_hardware);
	bool open_audio_stream();
	bool init_hw_device(AVHWDeviceType type);
	void decode_loop();
	void decode_packet(AVPacket *packet);
	bool receive_video_frames();
	bool convert_video_frame(AVFrame *frame, VideoFrame &out_frame);
	double get_frame_time(const AVFrame *frame, uint64_t fallback_index) const;
	void set_playback_position_locked(double seconds);
	void clear_queues();
	void set_error(const std::string &message);
	void update_decode_stats(double decode_ms, double transfer_ms, double sws_ms);
	void teardown_ffmpeg();

	mutable std::mutex state_mutex;
	std::mutex ffmpeg_mutex;
	std::condition_variable state_cv;

	std::string source_path;
	DecoderInfo info;

	AVFormatContext *format_ctx = nullptr;
	AVCodecContext *video_ctx = nullptr;
	AVCodecContext *audio_ctx = nullptr;
	AVBufferRef *hw_device_ctx = nullptr;
	SwsContext *sws_ctx = nullptr;
	AVFrame *receive_frame = nullptr;
	AVFrame *software_frame = nullptr;
	AVFrame *rgba_frame = nullptr;
	AVPacket *packet = nullptr;

	int video_stream_index = -1;
	int audio_stream_index = -1;
	AVRational video_time_base{};
	AVPixelFormat hw_pix_fmt = AV_PIX_FMT_NONE;
	double frame_duration = 1.0 / 30.0;
	uint64_t decoded_frame_index = 0;
	double last_decoded_frame_time = 0.0;
	bool read_eof = false;
	bool sent_flush_packet = false;

	std::thread worker;
	std::atomic<bool> abort_requested{ false };
	std::atomic<bool> opened{ false };
	std::atomic<bool> playing{ false };
	std::atomic<bool> paused{ false };
	std::atomic<bool> looping{ false };
	double playback_position = 0.0;
	std::atomic<bool> finished{ false };

	mutable std::mutex frame_mutex;
	std::deque<VideoFrame> ready_frames;
	size_t max_ready_frames = 6;

	mutable std::mutex stats_mutex;
	DecoderStats stats;
	std::chrono::steady_clock::time_point stats_window_started_at{};
	uint64_t stats_window_frames = 0;
};

} // namespace hwvp
