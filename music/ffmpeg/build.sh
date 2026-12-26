#!/usr/bin/env bash
# Builds the few parts of FFmpeg the reader needs, as static libraries: sound decoders and demuxers only, no GPL parts,
# no network. The libraries in arm64-v8a/ and x86_64/ were made with this script from FFmpeg's own source, unchanged:
# version 9.0.2, commit 946fcce of https://github.com/FFmpeg/FFmpeg (also at https://ffmpeg.org/releases/).
#
#   ANDROID_NDK_HOME=/path/to/android-ndk FFMPEG=/path/to/ffmpeg-source bash build.sh arm64-v8a
#   ANDROID_NDK_HOME=/path/to/android-ndk FFMPEG=/path/to/ffmpeg-source bash build.sh x86_64
#
# WORK (default: ./work) is where it builds. Works on Linux, macOS and Windows (Git Bash).
set -e
ABI=${1:?arm64-v8a or x86_64}
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=${WORK:-$HERE/work}
API=30
case $ABI in
  arm64-v8a) TARGET=aarch64-linux-android$API; ARCH=aarch64; MORE="" ;;
  x86_64)    TARGET=x86_64-linux-android$API;  ARCH=x86_64;  MORE="--disable-x86asm" ;;
  *) echo "arm64-v8a or x86_64"; exit 1 ;;
esac
HOST=$(ls "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt" | head -1)
# The tools are called by their names only, so no folder of the machine that built it ends up in the libraries.
export PATH="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/$HOST/bin:$ANDROID_NDK_HOME/prebuilt/$HOST/bin:$PATH"

mkdir -p "$WORK/$ABI" && cd "$WORK/$ABI"
[ -d "$WORK/src" ] || cp -r "$FFMPEG" "$WORK/src"
export TMPDIR=.
[ -f ffbuild/config.mak ] || ../src/configure --prefix=out --enable-cross-compile --target-os=android --arch=$ARCH $MORE \
  --cc="clang --target=$TARGET" --cxx="clang++ --target=$TARGET" --ld="clang --target=$TARGET" --as="clang --target=$TARGET" \
  --ar=llvm-ar --nm=llvm-nm --ranlib=llvm-ranlib --strip=llvm-strip --host-cc="clang --target=$TARGET" --host-ld="clang --target=$TARGET" \
  --enable-static --disable-shared --enable-pic --disable-programs --disable-doc --disable-avdevice --disable-swscale --disable-avfilter \
  --disable-network --disable-everything --disable-iconv --disable-zlib --disable-vulkan --disable-mediacodec --disable-jni --disable-debug \
  --disable-symver --enable-swresample --enable-small \
  --enable-parser=ac3,mpegaudio,xma,vorbis,opus \
  --enable-demuxer=ac3,eac3,spdif,asf,xwma,mov,oma,xmv,ogg,flac,wav,aac,mp3,smacker,bink,caf,mpc,mpc8,tak,ape,flv,voc,aiff,wv \
  --enable-decoder=ac3,eac3,wmapro,wmav1,wmav2,xma1,xma2,aac,atrac3,atrac3p,mp2float,mp3float,smackaud,binkaudio_dct,binkaudio_rdft,pcm_s16be,pcm_s16be_planar,pcm_s16le,pcm_s16le_planar,pcm_s24le,pcm_s24be,pcm_s32le,pcm_f32le,pcm_s8,pcm_s8_planar,pcm_u8,flac,vorbis,opus,mpc7,mpc8,alac,adpcm_ima_qt,adpcm_ima_dk3,adpcm_ima_dk4,adpcm_ima_wav,adpcm_ms,tak,ape,adpcm_swf,wavpack \
  --extra-cflags="-fvisibility=hidden"
# (The NDK's make for Windows doesn't know Git Bash's way of writing paths.)
if command -v cygpath > /dev/null; then
  grep -rl "$WORK" Makefile ffbuild/*.mak ffbuild/config.sh config.h 2> /dev/null | xargs -r sed -i "s|$WORK|$(cygpath -m "$WORK")|g"
fi
make -j"${JOBS:-4}"

rm -rf "$HERE/$ABI" && mkdir -p "$HERE/$ABI/lib" "$HERE/$ABI/include"
for l in avcodec avformat avutil swresample; do
  cp "lib$l/lib$l.a" "$HERE/$ABI/lib/"
  mkdir -p "$HERE/$ABI/include/lib$l"
  # (Its public headers: the list in each library's Makefile, and those configure and make wrote.)
  for h in $(sed -n '/^HEADERS/,/[^\\]$/p' "../src/lib$l/Makefile" | sed 's/HEADERS *=//; s/\\$//'); do
    [ -f "../src/lib$l/$h" ] && cp "../src/lib$l/$h" "$HERE/$ABI/include/lib$l/"
  done
  cp lib$l/*.h "$HERE/$ABI/include/lib$l/" 2> /dev/null || true
done
echo "$ABI is ready"
