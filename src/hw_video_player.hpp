#pragma once

#include "ffmpeg_decoder.hpp"

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <memory>

namespace godot {

class HWVideoPlayer : public Control {
	GDCLASS(HWVideoPlayer, Control)

	String source_path;
	bool autoplay = false;
	bool loop = false;
	bool prefer_hardware = true;
	bool keep_aspect = true;
	bool first_frame = false;
	bool finished_emitted = false;
	float speed_scale = 1.0f;
	double image_build_ms = 0.0;
	double texture_upload_ms = 0.0;
	double displayed_fps = 0.0;
	uint64_t displayed_frames = 0;
	uint64_t underrun_frames = 0;
	double stats_window_seconds = 0.0;
	double log_window_seconds = 0.0;
	Ref<ImageTexture> texture;
	std::unique_ptr<hwvp::FFmpegDecoder> decoder;

protected:
	static void _bind_methods();
	void _notification(int what);

public:
	HWVideoPlayer();
	~HWVideoPlayer();

	void set_source_path(const String &path);
	String get_source_path() const;

	void set_autoplay(bool enabled);
	bool get_autoplay() const;

	void set_loop(bool enabled);
	bool get_loop() const;

	void set_prefer_hardware(bool enabled);
	bool get_prefer_hardware() const;

	void set_keep_aspect(bool enabled);
	bool get_keep_aspect() const;

	void set_speed_scale(float scale);
	float get_speed_scale() const;

	void open(const String &path);
	void play();
	void pause();
	void stop();
	void seek(double seconds);

	bool is_playing() const;
	bool is_open() const;
	double get_position() const;
	double get_duration() const;
	Vector2i get_video_size() const;
	bool is_using_hardware() const;
	String get_decoder_name() const;
	String get_last_error() const;
	String get_perf_text() const;
	Ref<Texture2D> get_video_texture() const;
};

} // namespace godot
