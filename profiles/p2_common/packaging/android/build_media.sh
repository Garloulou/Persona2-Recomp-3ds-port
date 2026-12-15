#!/usr/bin/env bash
# Build FFmpeg 7.1.5 shared decoders for the ARM64 Android APK.
set -eu

if [ "$#" -ne 4 ]; then
    echo "Usage: $0 <FFmpeg source> <NDK LLVM bin> <build directory> <install prefix>" >&2
    exit 2
fi

source_dir=$(cd "$1" && pwd)
ndk_bin=$(cd "$2" && pwd)
mkdir -p "$3" "$4"
build_dir=$(cd "$3" && pwd)
prefix=$(cd "$4" && pwd)
suffix=
case "$(uname -s)" in
    MSYS*|MINGW*|CYGWIN*) suffix=.exe ;;
esac

cd "$build_dir"
"$source_dir/configure" \
    --target-os=android --arch=aarch64 --enable-cross-compile \
    --cc="$ndk_bin/clang$suffix --target=aarch64-linux-android29" \
    --ar="$ndk_bin/llvm-ar$suffix" --nm="$ndk_bin/llvm-nm$suffix" \
    --ranlib="$ndk_bin/llvm-ranlib$suffix" --strip="$ndk_bin/llvm-strip$suffix" \
    --prefix="$prefix" --enable-shared --disable-static \
    --disable-programs --disable-doc --disable-avdevice --disable-avformat \
    --disable-avfilter --disable-swscale --disable-swresample --disable-network \
    --disable-autodetect --disable-everything --enable-decoder=atrac3,atrac3p,h264 \
    --disable-asm --disable-debug --extra-ldflags=-Wl,-z,max-page-size=16384
make -j"${P2_MEDIA_JOBS:-4}"
make install
