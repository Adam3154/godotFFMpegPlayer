# HW Video Player

Godot 4.5 GDExtension video player using FFmpeg with D3D11VA hardware decoding on Windows.

Current display path:

```text
FFmpeg demux
-> D3D11VA decoder when available
-> av_hwframe_transfer_data to CPU frame
-> sws_scale to RGBA
-> ImageTexture update in Godot
```

## Build

Prerequisites:

- Godot 4.5 compatible `godot-cpp` checkout
- FFmpeg shared Windows build with headers and import libraries
- Visual Studio C++ toolchain
- SCons

Current FFmpeg version:

```text
ffmpeg 8.1.1-full_build
libavcodec 62
libavformat 62
libavutil 60
libswscale 9
libswresample 6
```

Example:

```powershell
cd addons\hw_video_player
scons godot_cpp_path=<path-to-godot-cpp>
```

Runtime FFmpeg DLLs are copied into `bin/windows-x86_64` via `scripts/copy_ffmpeg_runtime.ps1`.

## Usage

Add `HWVideoPlayer` node to a scene, set `source_path` to a local video file, then call `play()`.

Enable the plugin in `project.godot`:

```ini
[editor_plugins]
enabled=PackedStringArray("res://addons/hw_video_player/plugin.cfg")
```
