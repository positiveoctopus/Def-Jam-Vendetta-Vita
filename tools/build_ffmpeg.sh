#!/bin/bash
# build_ffmpeg.sh vita|host - FFmpeg 7.1 (LGPL 2.1+) with only what the game's movies need, into work/ffmpeg/<target>.
# vita needs VITASDK. The source comes from FFmpeg's own GitHub mirror (or $FFMPEG_SRC, an unpacked source folder).
set -e
T=${1:-vita}; P=$(cd "$(dirname "$0")/.." && pwd); W=$P/work/ffmpeg; mkdir -p "$W"
SRC=${FFMPEG_SRC:-$W/FFmpeg-n7.1}
[ -d "$SRC" ] || curl -fsSL https://codeload.github.com/FFmpeg/FFmpeg/tar.gz/refs/tags/n7.1 | tar xz -C "$W"
# "subtract and keep the high half" in two steps: the same result, and the Vita3K emulator lacks the single instruction
sed -i -E 's/^( *)vsubhn\.i32( +)(d[0-9]+), *(q[0-9]+), *(q[0-9]+)/\1vsub.i32\2\4, \4, \5\n\1vshrn.i32\2\3, \4, #16/' "$SRC/libavcodec/arm/simple_idct_neon.S"
C="--disable-everything --disable-programs --disable-doc --disable-network --disable-autodetect --disable-avdevice --disable-avfilter
 --disable-swscale --disable-swresample --disable-debug --disable-iconv --disable-pthreads --disable-w32threads --enable-static
 --disable-shared --enable-demuxer=ea --enable-decoder=mpeg2video,adpcm_ea_r1 --enable-parser=mpegvideo"
rm -rf "$W/build_$T"; mkdir -p "$W/build_$T"; cd "$W/build_$T"
if [ "$T" = host ]; then "$SRC/configure" --prefix="$W/host" $C --disable-x86asm
else
  export PATH=$VITASDK/bin:$PATH
  "$SRC/configure" --prefix="$W/vita" $C --enable-cross-compile --cross-prefix=arm-vita-eabi- --arch=arm --cpu=cortex-a9 \
    --target-os=none --enable-neon --enable-vfp --enable-inline-asm --disable-runtime-cpudetect \
    --extra-cflags="-O2 -mfpu=neon -mfloat-abi=hard -fno-short-enums" --extra-ldflags="-Wl,-q"
fi > configure.log 2>&1 || { tail -20 configure.log; exit 1; }
make -j"${JOBS:-4}" install > make.log 2>&1 || { grep -i error make.log | head; exit 1; }
ls -l "$W/$T/lib/"*.a
