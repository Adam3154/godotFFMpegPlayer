param(
    [string]$FfmpegPath = "D:\c++Projects\ffmpeg-8.1.1-full_build-shared",
    [string]$AddonBin = "..\bin\windows-x86_64"
)

$ErrorActionPreference = "Stop"
$source = Join-Path $FfmpegPath "bin"
$target = Resolve-Path -LiteralPath $AddonBin

$dlls = @(
    "avcodec-62.dll",
    "avformat-62.dll",
    "avutil-60.dll",
    "swscale-9.dll",
    "swresample-6.dll"
)

foreach ($dll in $dlls) {
    $src = Join-Path $source $dll
    $dst = Join-Path $target $dll
    try {
        Copy-Item -LiteralPath $src -Destination $target -Force
    }
    catch {
        if (Test-Path -LiteralPath $dst) {
            Write-Warning "Skipped locked runtime DLL: $dll"
            continue
        }
        throw
    }
}

Write-Host "FFmpeg runtime copied to $target"
