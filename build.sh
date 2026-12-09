#!/bin/sh
# Builds Killcam.exe from Linux with MinGW-w64. FFmpeg must be installed under $PRE (see LEEME-CODIGO.txt).
set -e
cd "$(dirname "$0")"
PRE=${PRE:-/home/claude/build/pre}
X=x86_64-w64-mingw32
mkdir -p out
EXE=${EXE:-Killcam.exe}   # tests: EXE=KillcamTest.exe FLAGS=-DKILLCAM_TEST ./build.sh
$X-windres -I src src/killcam.rc -O coff -o out/res.o
$X-g++-posix -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-cast-function-type \
  -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A000006 -D__STDC_FORMAT_MACROS -DWIDL_EXPLICIT_AGGREGATE_RETURNS $FLAGS -I"$PRE/include" \
  src/common.cpp src/live.cpp src/buffer.cpp src/video.cpp src/wgc.cpp src/audio.cpp src/games.cpp src/media.cpp src/blur.cpp src/library.cpp src/canvas.cpp src/gallery.cpp src/studio.cpp src/blurpage.cpp src/perf.cpp src/update.cpp src/main.cpp out/res.o \
  -o "out/$EXE" -municode -mwindows -static -s -L"$PRE/lib" -lavformat -lavcodec -lavutil \
  -ld3d11 -ldxgi -ldxguid -lmmdevapi -lole32 -loleaut32 -luuid -lavrt -lwinmm -lversion -lpsapi -lshell32 -lshlwapi -lgdi32 -luser32 -ladvapi32 \
  -lwindowscodecs -lruntimeobject -lcomdlg32 -ld2d1 -ldwrite -ldwmapi -lcomctl32 -lmfuuid -lmfplat -lstrmiids -lbcrypt -lws2_32 -lwinhttp -lpdh
ls -la "out/$EXE"
