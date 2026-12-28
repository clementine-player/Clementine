#!/bin/bash
# Builds an audio-only FFmpeg and installs its DLLs over MSYS2's.
#
# MSYS2's FFmpeg links to every video encoder, a shader compiler, a speech
# recogniser and so on: about 130 MB of DLLs that Clementine never uses, but
# that FFmpeg can't load without. This builds the same release with only what
# dist/audio-ffmpeg.sh chooses.
#
# Usage, in an MSYS2 shell with ffmpeg installed:
#   build-audio-ffmpeg.sh BUILD_DIR [CONFIGURE_ARG...]
# BUILD_DIR is created. DESTDIR, if set, is an absolute path that the DLLs go
# under instead of /.

set -euo pipefail

script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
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

source "$script_dir/../audio-ffmpeg.sh"

# The recipe can be newer than the package that's installed. That's fine unless
# a major version changed, which changes the DLLs' names: the installed libav
# plugin would go on loading MSYS2's.
for lib in "${audio_ffmpeg_libs[@]}"; do
  major=$(audio_ffmpeg_major "$lib")
  if [[ ! -e $MINGW_PREFIX/bin/$lib-$major.dll ]]; then
    echo "FFmpeg $version has $lib-$major.dll, but MSYS2's isn't installed" >&2
    exit 1
  fi
done

./configure \
  --prefix="$MINGW_PREFIX" \
  --target-os=mingw32 \
  --arch=x86_64 \
  --cc="${CC:-cc}" \
  "${audio_ffmpeg_args[@]}" \
  "$@"
make -j"$(nproc)"
make DESTDIR="$PWD/../install" install

cd ../install"$MINGW_PREFIX"/bin
mkdir -p "${DESTDIR:-}$MINGW_PREFIX/bin"
cp -v ./*.dll "${DESTDIR:-}$MINGW_PREFIX/bin/"
