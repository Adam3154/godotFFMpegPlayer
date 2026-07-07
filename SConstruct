import os

opts = Variables([], ARGUMENTS)
opts.Add("godot_cpp_path", "Path to godot-cpp", os.environ.get("GODOT_CPP_PATH", ""))
opts.Add("ffmpeg_path", "Path to FFmpeg shared build", os.environ.get("FFMPEG_PATH", r"D:\c++Projects\ffmpeg-8.1.1-full_build-shared"))
opts.Add(EnumVariable("target", "Build target", "template_debug", ["editor", "template_debug", "template_release"]))
opts.Add(EnumVariable("platform", "Target platform", "windows", ["windows"]))
opts.Add(EnumVariable("arch", "CPU architecture", "x86_64", ["x86_64"]))
opts.Add(BoolVariable("dev_build", "Enable development diagnostics", False))

env = Environment(ENV=os.environ)
opts.Update(env)

if not env["godot_cpp_path"]:
    raise RuntimeError("godot_cpp_path is required. Example: scons godot_cpp_path=D:\\c++Projects\\godot-cpp")

godot_cpp_sconstruct = os.path.join(env["godot_cpp_path"], "SConstruct")
if not os.path.exists(godot_cpp_sconstruct):
    raise RuntimeError("godot-cpp SConstruct not found: %s" % godot_cpp_sconstruct)

godot_env = SConscript(godot_cpp_sconstruct)
env = godot_env.Clone()
opts.Update(env)

ffmpeg_path = env["ffmpeg_path"]
target = env["target"]
platform = env["platform"]
arch = env["arch"]

env.Append(CPPPATH=[
    "src",
    os.path.join(ffmpeg_path, "include"),
])

env.Append(CPPDEFINES=[
    "NOMINMAX",
    "WIN32_LEAN_AND_MEAN",
])

if env["dev_build"]:
    env.Append(CPPDEFINES=["HW_VIDEO_PLAYER_DEV"])

env.Append(CXXFLAGS=["/std:c++17"] if env.get("is_msvc", False) else ["-std=c++17"])
env.Append(LIBPATH=[os.path.join(ffmpeg_path, "lib")])
env.Append(LIBS=["avcodec", "avformat", "avutil", "swscale", "swresample"])

if platform == "windows" or os.name == "nt":
    env.Append(LIBS=["d3d11", "dxgi"])

sources = Glob("src/*.cpp")

suffix_target = "debug" if target in ["editor", "template_debug"] else "release"
out_dir = "#bin/windows-x86_64"
library_name = "hw_video_player.windows.%s.%s" % (suffix_target, arch)

library = env.SharedLibrary(target=os.path.join(out_dir, library_name + env["SHLIBSUFFIX"]), source=sources)
Default(library)
