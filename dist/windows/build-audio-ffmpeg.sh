#!/bin/bash
# Builds an audio-only FFmpeg and installs its DLLs over MSYS2's.
#
# GStreamer's libav plugin is how Clementine plays WMA, ALAC, Monkey's Audio
# and others, and how it encodes WMA. MSYS2's FFmpeg also links to every video
# encoder, a shader compiler, a speech recogniser and so on: about 130 MB of
# DLLs that Clementine never uses, but that FFmpeg can't load without. This
# builds the same release with FFmpeg's own audio codecs, and nothing external.
#
# The libav plugin itself is still MSYS2's. It works with any FFmpeg with the
# same sonames, and just doesn't offer the codecs that aren't there.
#
# Usage, in an MSYS2 shell with ffmpeg installed:
#   build-audio-ffmpeg.sh BUILD_DIR [CONFIGURE_ARG...]
# BUILD_DIR is created. DESTDIR, if set, is an absolute path that the DLLs go
# under instead of /.

set -euo pipefail

build_dir=$1
shift
mkdir -p "$build_dir"
cd "$build_dir"

# MSYS2's recipe has the version it packages, and the checksum of its source.
curl -fsSL --retry 3 -o PKGBUILD \
  https://raw.githubusercontent.com/msys2/MINGW-packages/master/mingw-w64-ffmpeg/PKGBUILD
version=$(sed -n 's/^pkgver=//p' PKGBUILD)
checksum=$(sed -n "s/^sha256sums=('\([0-9a-f]\{64\}\)'.*/\1/p" PKGBUILD)
if [[ -z $version || -z $checksum ]]; then
  echo "Couldn't find FFmpeg's version and checksum in MSYS2's PKGBUILD" >&2
  exit 1
fi

tarball=ffmpeg-$version.tar.xz
if [[ ! -e $tarball ]]; then
  curl -fsSL --retry 3 -o "$tarball.part" \
    "https://ffmpeg.org/releases/$tarball"
  mv "$tarball.part" "$tarball"
fi
echo "$checksum  $tarball" | sha256sum -c
rm -rf "ffmpeg-$version" install
tar xf "$tarball"
cd "ffmpeg-$version"

# The recipe can be newer than the package that's installed. That's fine unless
# a major version changed, which changes the DLLs' names: the installed libav
# plugin would go on loading MSYS2's.
for lib in avcodec avfilter avformat avutil swresample; do
  major=$(cat "lib$lib"/version*.h |
    sed -n "s/^#define LIB${lib^^}_VERSION_MAJOR  *\([0-9]*\).*/\1/p")
  if [[ ! -e $MINGW_PREFIX/bin/$lib-$major.dll ]]; then
    echo "FFmpeg $version has $lib-$major.dll, but MSYS2's isn't installed" >&2
    exit 1
  fi
done

# Every decoder in the audio sections of FFmpeg's list of codecs, and two that
# it lists with the video ones.
decoders=$(sed -n '\|^/\* audio codecs \*/|,\|^/\* subtitles \*/|p' \
  libavcodec/allcodecs.c |
  sed -n 's/^extern const FFCodec ff_\([a-z0-9_]*\)_decoder;.*/\1/p')
if [[ $(wc -w <<<"$decoders") -lt 100 ]]; then
  echo "Couldn't find the audio decoders in allcodecs.c" >&2
  exit 1
fi
decoders="$decoders dvaudio s302m"

# The formats GStreamer has no demuxer of its own for. The libav plugin leaves
# out the others anyway.
demuxers="aiff ape avs bfstm brstm daud dsf iff mmf mpc mpc8 nsv nut pva tta
  voc wsaud xwma"

# What those demuxers split their streams with.
parsers="aac aac_latm ac3 adx cook dca flac gsm mlp mpegaudio opus sipr tak
  vorbis xma"

# For Transcoder's Windows Media audio.
encoders="wmav1 wmav2"

join() { tr -s ' \n' ',' <<<"$*" | sed 's/,$//'; }

./configure \
  --prefix="$MINGW_PREFIX" \
  --target-os=mingw32 \
  --arch=x86_64 \
  --cc="${CC:-cc}" \
  --enable-gpl \
  --enable-version3 \
  --enable-shared \
  --disable-static \
  --disable-autodetect \
  --disable-debug \
  --disable-doc \
  --disable-programs \
  --disable-network \
  --disable-avdevice \
  --disable-swscale \
  --disable-everything \
  --enable-decoder="$(join $decoders)" \
  --enable-demuxer="$(join $demuxers)" \
  --enable-parser="$(join $parsers)" \
  --enable-encoder="$(join $encoders)" \
  "$@"
make -j"$(nproc)"
make DESTDIR="$PWD/../install" install

cd ../install"$MINGW_PREFIX"/bin
mkdir -p "${DESTDIR:-}$MINGW_PREFIX/bin"
cp -v ./*.dll "${DESTDIR:-}$MINGW_PREFIX/bin/"
