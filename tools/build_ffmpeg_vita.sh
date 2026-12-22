#!/bin/sh
# Build a minimal static FFmpeg for the PS Vita: libavformat with the Bink demuxer,
# libavcodec with the Bink video and Bink audio decoders (the game's .bik movies,
# shim/src/bink.c) plus libavutil.
# Output: deps/vita/{include,lib}, linked by CMakeLists.txt when present. Needs $VITASDK.
# env: FFMPEG_SRC  checkout to use (default deps/src/ffmpeg, cloned at $FFMPEG_VERSION)
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=${FFMPEG_SRC:-$ROOT/deps/src/ffmpeg}
PREFIX=$ROOT/deps/vita
VERSION=${FFMPEG_VERSION:-n7.1}
: "${VITASDK:?set VITASDK}"
export PATH="$VITASDK/bin:$PATH"

if [ ! -d "$SRC" ]; then
    mkdir -p "$(dirname "$SRC")"
    git clone --depth 1 --branch "$VERSION" https://git.ffmpeg.org/ffmpeg.git "$SRC"
fi

BUILD=$ROOT/deps/build-ffmpeg-vita
rm -rf "$BUILD"
mkdir -p "$BUILD"
cd "$BUILD"
"$SRC/configure" \
    --prefix="$PREFIX" \
    --enable-cross-compile --cross-prefix=arm-vita-eabi- \
    --arch=arm --cpu=cortex-a9 --target-os=none \
    --extra-cflags="-mfpu=neon -mfloat-abi=hard -fno-short-enums -O2" \
    --disable-everything --disable-programs --disable-doc --disable-network \
    --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
    --disable-pthreads --disable-runtime-cpudetect \
    --enable-avformat --enable-protocol=file --enable-demuxer=bink \
    --enable-decoder=bink --enable-decoder=binkaudio_rdft --enable-decoder=binkaudio_dct \
    --enable-static --disable-shared
make -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
make install
echo "installed to $PREFIX"
