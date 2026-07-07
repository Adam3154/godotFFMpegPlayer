#include "hw_video_player.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>


#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

using namespace godot;

static double elapsed_ms(std::chrono::steady_clock::time_point start) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void HWVideoPlayer::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_source_path", "path"), &HWVideoPlayer::set_source_path);
	ClassDB::bind_method(D_METHOD("get_source_path"), &HWVideoPlayer::get_source_path);
	ClassDB::bind_method(D_METHOD("set_autoplay", "enabled"), &HWVideoPlayer::set_autoplay);
	ClassDB::bind_method(D_METHOD("get_autoplay"), &HWVideoPlayer::get_autoplay);
	ClassDB::bind_method(D_METHOD("set_loop", "enabled"), &HWVideoPlayer::set_loop);
	ClassDB::bind_method(D_METHOD("get_loop"), &HWVideoPlayer::get_loop);
	ClassDB::bind_method(D_METHOD("set_prefer_hardware", "enabled"), &HWVideoPlayer::set_prefer_hardware);
	ClassDB::bind_method(D_METHOD("get_prefer_hardware"), &HWVideoPlayer::get_prefer_hardware);
	ClassDB::bind_method(D_METHOD("set_keep_aspect", "enabled"), &HWVideoPlayer::set_keep_aspect);
	ClassDB::bind_method(D_METHOD("get_keep_aspect"), &HWVideoPlayer::get_keep_aspect);
	ClassDB::bind_method(D_METHOD("set_speed_scale", "scale"), &HWVideoPlayer::set_speed_scale);
	ClassDB::bind_method(D_METHOD("get_speed_scale"), &HWVideoPlayer::get_speed_scale);

	ClassDB::bind_method(D_METHOD("open", "path"), &HWVideoPlayer::open);
	ClassDB::bind_method(D_METHOD("play"), &HWVideoPlayer::play);
	ClassDB::bind_method(D_METHOD("pause"), &HWVideoPlayer::pause);
	ClassDB::bind_method(D_METHOD("stop"), &HWVideoPlayer::stop);
	ClassDB::bind_method(D_METHOD("seek", "seconds"), &HWVideoPlayer::seek);
	ClassDB::bind_method(D_METHOD("is_playing"), &HWVideoPlayer::is_playing);
	ClassDB::bind_method(D_METHOD("is_open"), &HWVideoPlayer::is_open);
	ClassDB::bind_method(D_METHOD("get_position"), &HWVideoPlayer::get_position);
	ClassDB::bind_method(D_METHOD("get_duration"), &HWVideoPlayer::get_duration);
	ClassDB::bind_method(D_METHOD("get_video_size"), &HWVideoPlayer::get_video_size);
	ClassDB::bind_method(D_METHOD("is_using_hardware"), &HWVideoPlayer::is_using_hardware);
	ClassDB::bind_method(D_METHOD("get_decoder_name"), &HWVideoPlayer::get_decoder_name);
	ClassDB::bind_method(D_METHOD("get_last_error"), &HWVideoPlayer::get_last_error);
	ClassDB::bind_method(D_METHOD("get_perf_text"), &HWVideoPlayer::get_perf_text);
	ClassDB::bind_method(D_METHOD("get_video_texture"), &HWVideoPlayer::get_video_texture);

	ADD_PROPERTY(PropertyInfo(Variant::STRING, "source_path", PROPERTY_HINT_FILE, "*.mp4,*.mkv,*.mov,*.avi,*.webm"), "set_source_path", "get_source_path");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "autoplay"), "set_autoplay", "get_autoplay");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "loop"), "set_loop", "get_loop");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "prefer_hardware"), "set_prefer_hardware", "get_prefer_hardware");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "keep_aspect"), "set_keep_aspect", "get_keep_aspect");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "speed_scale", PROPERTY_HINT_RANGE, "0,4,0.001,or_greater"), "set_speed_scale", "get_speed_scale");

	ADD_SIGNAL(MethodInfo("started"));
	ADD_SIGNAL(MethodInfo("finished"));
	ADD_SIGNAL(MethodInfo("looped"));
	ADD_SIGNAL(MethodInfo("paused"));
	ADD_SIGNAL(MethodInfo("stopped"));
	ADD_SIGNAL(MethodInfo("seeked", PropertyInfo(Variant::FLOAT, "seconds")));
}

void HWVideoPlayer::_notification(int what) {
	if (what == NOTIFICATION_READY) {
		set_process_internal(true);
		if (autoplay && !source_path.is_empty()) {
			open(source_path);
			play();
		}
		return;
	}

	if (what == NOTIFICATION_INTERNAL_PROCESS) {
		if (!decoder || !decoder->is_open()) {
			return;
		}

		double delta = first_frame ? 0.0 : get_process_delta_time() * speed_scale;
		first_frame = false;
		decoder->update(delta);

		hwvp::VideoFrame frame;
		bool got_frame = decoder->pop_frame_for_position(frame);
		if (!got_frame && decoder->is_playing()) {
			underrun_frames++;
		}

		if (got_frame && frame.width > 0 && frame.height > 0 && !frame.rgba.empty()) {
#ifdef HW_VIDEO_PLAYER_DEV
			{
				static int first_frame_log = 0;
				if (first_frame_log < 3) {
					UtilityFunctions::print(vformat("[HWVideoPlayer] frame #%d: %dx%d pts=%.3f pos=%.3f",
						first_frame_log, frame.width, frame.height, frame.pts_seconds, decoder->get_playback_position()));
					first_frame_log++;
				}
			}
#endif
			auto image_start = std::chrono::steady_clock::now();
			PackedByteArray bytes;
			bytes.resize(static_cast<int64_t>(frame.rgba.size()));
			memcpy(bytes.ptrw(), frame.rgba.data(), frame.rgba.size());
			Ref<Image> image = Image::create_from_data(frame.width, frame.height, false, Image::FORMAT_RGBA8, bytes);



			image_build_ms = elapsed_ms(image_start);

			auto texture_start = std::chrono::steady_clock::now();
			if (!texture.is_valid() || texture->get_width() != frame.width || texture->get_height() != frame.height) {
				texture = ImageTexture::create_from_image(image);
			} else {
				texture->update(image);
			}
			texture_upload_ms = elapsed_ms(texture_start);
			displayed_frames++;
			queue_redraw();
		}

		if (decoder->is_finished()) {
			if (decoder->get_playback_position() >= decoder->get_end_position()) {
				if (loop) {
					emit_signal("looped");
					decoder->mark_playback_complete();
					decoder->seek(0.0);
					decoder->play();
				} else if (!finished_emitted) {
					finished_emitted = true;
					decoder->mark_playback_complete();
					emit_signal("finished");
				}
			}
		}

		stats_window_seconds += get_process_delta_time();
		if (stats_window_seconds >= 0.5) {
			displayed_fps = displayed_frames / stats_window_seconds;
			displayed_frames = 0;
			stats_window_seconds = 0.0;
		}
#ifdef HW_VIDEO_PLAYER_DEV
		log_window_seconds += get_process_delta_time();
		if (log_window_seconds >= 1.0) {
			UtilityFunctions::print(String("[HWVideoPlayer] ") + get_perf_text());
			log_window_seconds = 0.0;
		}
#endif
		return;
	}

	if (what == NOTIFICATION_DRAW) {
		if (!texture.is_valid()) {
			return;
		}

		Size2 control_size = get_size();
		Size2 texture_size(texture->get_width(), texture->get_height());
		Rect2 target_rect(Vector2(), control_size);
		if (keep_aspect && texture_size.x > 0 && texture_size.y > 0 && control_size.x > 0 && control_size.y > 0) {
			double scale = std::min(control_size.x / texture_size.x, control_size.y / texture_size.y);
			Size2 draw_size = texture_size * scale;
			target_rect = Rect2((control_size - draw_size) * 0.5, draw_size);
		}
		draw_texture_rect(texture, target_rect, false);
		return;
	}

	if (what == NOTIFICATION_EXIT_TREE) {
		stop();
	}
}

HWVideoPlayer::HWVideoPlayer() {
	decoder = std::make_unique<hwvp::FFmpegDecoder>();
#ifdef HW_VIDEO_PLAYER_DEV
	UtilityFunctions::print("[HWVideoPlayer] constructed");
#endif
}

HWVideoPlayer::~HWVideoPlayer() {
	if (decoder) {
		decoder->close();
	}
}

void HWVideoPlayer::set_source_path(const String &path) {
	source_path = path;
}

String HWVideoPlayer::get_source_path() const {
	return source_path;
}

void HWVideoPlayer::set_autoplay(bool enabled) {
	autoplay = enabled;
}

bool HWVideoPlayer::get_autoplay() const {
	return autoplay;
}

void HWVideoPlayer::set_loop(bool enabled) {
	loop = enabled;
	if (decoder) {
		decoder->set_loop(enabled);
	}
}

bool HWVideoPlayer::get_loop() const {
	return loop;
}

void HWVideoPlayer::set_prefer_hardware(bool enabled) {
	prefer_hardware = enabled;
}

bool HWVideoPlayer::get_prefer_hardware() const {
	return prefer_hardware;
}

void HWVideoPlayer::set_keep_aspect(bool enabled) {
	keep_aspect = enabled;
	queue_redraw();
}

bool HWVideoPlayer::get_keep_aspect() const {
	return keep_aspect;
}

void HWVideoPlayer::set_speed_scale(float scale) {
	speed_scale = std::max(0.0f, scale);
}

float HWVideoPlayer::get_speed_scale() const {
	return speed_scale;
}

void HWVideoPlayer::open(const String &path) {
	UtilityFunctions::print(vformat("[HWVideoPlayer] open called, path=%s, prefer_hardware=%d", path, (int)prefer_hardware));
	source_path = path;
	texture.unref();
	if (!decoder) {
		decoder = std::make_unique<hwvp::FFmpegDecoder>();
	}
	String native_path = path;
	if (native_path.begins_with("res://") || native_path.begins_with("user://")) {
		native_path = ProjectSettings::get_singleton()->globalize_path(native_path);
	}
	bool ok = decoder->open(std::string(native_path.utf8().get_data()), prefer_hardware);
	decoder->set_loop(loop);

	hwvp::DecoderInfo info = decoder->get_info();
	if (ok) {
		UtilityFunctions::print(vformat("[HWVideoPlayer] open OK - %dx%d, %.2fs, codec=%s, hw=%s",
			info.width, info.height, info.duration_seconds,
			String(info.codec_name.c_str()),
			info.using_hardware ? String(info.hardware_name.c_str()) : String("none")));
	} else {
		UtilityFunctions::print(vformat("[HWVideoPlayer] open FAILED: %s", String(info.error.c_str())));
	}
}

void HWVideoPlayer::play() {
	UtilityFunctions::print("[HWVideoPlayer] play() called");
	if (!decoder) {
		UtilityFunctions::print("[HWVideoPlayer] play() - decoder is null");
		return;
	}
	if (!decoder->is_open() && !source_path.is_empty()) {
		open(source_path);
	}
	decoder->play();
	if (!decoder->is_playing()) {
		UtilityFunctions::print("[HWVideoPlayer] play() - decoder is not open");
		return;
	}
	first_frame = true;
	finished_emitted = false;
	emit_signal("started");
	UtilityFunctions::print(vformat("[HWVideoPlayer] play() - decoder->play() done, is_playing=%d, is_open=%d",
		(int)decoder->is_playing(), (int)decoder->is_open()));
}

void HWVideoPlayer::pause() {
	if (decoder) {
		decoder->pause();
		emit_signal("paused");
	}
}

void HWVideoPlayer::stop() {
	if (decoder) {
		decoder->stop();
		finished_emitted = false;
		emit_signal("stopped");
	}
}

void HWVideoPlayer::seek(double seconds) {
	if (decoder) {
		decoder->seek(seconds);
		finished_emitted = false;
		emit_signal("seeked", seconds);
	}
}

bool HWVideoPlayer::is_playing() const {
	return decoder && decoder->is_playing();
}

bool HWVideoPlayer::is_open() const {
	return decoder && decoder->is_open();
}

double HWVideoPlayer::get_position() const {
	return decoder ? decoder->get_playback_position() : 0.0;
}

double HWVideoPlayer::get_duration() const {
	return decoder ? decoder->get_info().duration_seconds : 0.0;
}

Vector2i HWVideoPlayer::get_video_size() const {
	if (!decoder) {
		return Vector2i();
	}
	hwvp::DecoderInfo info = decoder->get_info();
	return Vector2i(info.width, info.height);
}

bool HWVideoPlayer::is_using_hardware() const {
	return decoder && decoder->get_info().using_hardware;
}

String HWVideoPlayer::get_decoder_name() const {
	if (!decoder) {
		return String();
	}
	hwvp::DecoderInfo info = decoder->get_info();
	if (info.using_hardware) {
		return String(info.codec_name.c_str()) + " (" + String(info.hardware_name.c_str()) + ")";
	}
	return String(info.codec_name.c_str());
}

String HWVideoPlayer::get_last_error() const {
	return decoder ? String(decoder->get_info().error.c_str()) : String();
}

String HWVideoPlayer::get_perf_text() const {
	if (!decoder) {
		return String();
	}

	hwvp::DecoderStats stats = decoder->get_stats();
	return vformat(
			"decode %.2f ms | hw readback %.2f ms | sws %.2f ms | image %.2f ms | texture %.2f ms\n"
			"decoded %.1f fps | displayed %.1f fps | queue %d | underrun %d | frames %d",
			stats.decode_frame_ms,
			stats.hw_transfer_ms,
			stats.sws_convert_ms,
			image_build_ms,
			texture_upload_ms,
			stats.decoded_fps,
			displayed_fps,
			static_cast<int64_t>(stats.ready_frames),
			static_cast<int64_t>(underrun_frames),
			static_cast<int64_t>(stats.decoded_frames));
}

Ref<Texture2D> HWVideoPlayer::get_video_texture() const {
	return texture;
}
