#!/bin/bash
# Builds an audio-only FFmpeg, for dist/macdeploy.py to bundle instead of
# Homebrew's.
#
# Homebrew's FFmpeg links to x265, SVT-AV1, libvpx, x264 and the rest of its
# video codecs: about 30 MB of libraries that Clementine never uses, but that
# FFmpeg can't load without. This builds the same release from the source
# Homebrew built it from, with only what dist/audio-ffmpeg.sh chooses.
# Homebrew's libav plugin, and anything else in the bundle that links FFmpeg,
# then load it in Homebrew's place.
#
# Usage: build-audio-ffmpeg.sh OUTPUT_DIR
# The libraries are installed in OUTPUT_DIR/lib. Point
# CLEMENTINE_AUDIO_FFMPEG at that, and macdeploy.py bundles them.
# MACOSX_DEPLOYMENT_TARGET, if set, is the oldest macOS they run on.
set -euo pipefail

if [[ $# -ne 1 ]]; then
  echo "Usage: $0 OUTPUT_DIR" >&2
  exit 2
fi

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
mkdir -p "$1"
output_dir="$(cd "$1" && pwd)"
jobs="${JOBS:-$(( $(sysctl -n hw.ncpu) / 2 ))}"
(( jobs >= 1 )) || jobs=1

ffmpeg_prefix="$(brew --prefix ffmpeg)"
version="$(brew list --versions ffmpeg | awk '{print $2}')"
version="${version%_*}"  # Drop a Homebrew revision such as _1.
if [[ -z "$version" ]]; then
  echo "ffmpeg isn't installed" >&2
  exit 1
fi
echo "Installed ffmpeg: $version at $ffmpeg_prefix"

# The source Homebrew built the installed FFmpeg from, checked against the
# formula's checksum.
brew fetch --quiet --build-from-source ffmpeg
tarball="$(brew --cache --build-from-source ffmpeg)"
src_name="ffmpeg-$version"
case "$(basename "$tarball")" in
  *"$src_name".tar.*) ;;
  *)
    echo "Source tarball $tarball isn't for ffmpeg $version" >&2
    exit 1
    ;;
esac

work_dir="$(mktemp -d -t audio-ffmpeg)"
trap 'rm -rf "$work_dir"' EXIT
echo "Extracting $tarball"
tar -xf "$tarball" -C "$work_dir"
cd "$work_dir/$src_name"

source "$script_dir/../audio-ffmpeg.sh"

# The libraries' file names have their major versions, which have to be the
# installed ones': the libav plugin would go on loading Homebrew's.
for lib in "${audio_ffmpeg_libs[@]}"; do
  major="$(audio_ffmpeg_major "$lib")"
  if [[ ! -e "$ffmpeg_prefix/lib/lib$lib.$major.dylib" ]]; then
    echo "FFmpeg $version has lib$lib.$major.dylib, but Homebrew's doesn't" >&2
    exit 1
  fi
done

# Homebrew's FFmpeg libraries re-export the ones they link, and its libav
# plugin was linked against them, so it looks for functions there: for
# av_malloc in libavcodec, say, rather than libavutil, and for
# av_read_frame in libavfilter. So these re-export the libraries they link
# too, and libavfilter links libavformat, which the amovie filter needs.
cat > "$work_dir/ld" <<'LD'
#!/bin/bash
args=()
for arg in "$@"; do
  case $arg in
    -lav* | -lsw*) args+=("-Wl,-reexport${arg}") ;;
    *) args+=("$arg") ;;
  esac
done
exec clang "${args[@]}"
LD
chmod +x "$work_dir/ld"

rm -rf "$output_dir"/*
./configure \
  --prefix="$output_dir" \
  --cc=clang \
  --ld="$work_dir/ld" \
  "${audio_ffmpeg_args[@]}" \
  --enable-filter=amovie
make -j"$jobs"
make install
ls -l "$output_dir/lib"/*.dylib
for lib in "${audio_ffmpeg_libs[@]}"; do
  [[ $lib == avutil ]] && continue
  path="$output_dir/lib/lib$lib.$(audio_ffmpeg_major "$lib").dylib"
  if ! otool -l "$path" | grep -q LC_REEXPORT_DYLIB; then
    echo "lib$lib doesn't re-export the libraries it links" >&2
    exit 1
  fi
done

# A library's symbols, and those of the libraries it re-exports.
exports() {
  local dylib
  nm -gU -j "$1"
  for dylib in $(otool -l "$1" |
      awk '$1 == "cmd" { r = ($2 == "LC_REEXPORT_DYLIB") } r && $1 == "name" { print $2 }'); do
    exports "$dylib"
  done
}

# What links Homebrew's FFmpeg, and is bundled. Each binds every symbol it
# uses to the library it found it in when it was built, so check that the
# same library here has it: dyld refuses to load the plugin otherwise, and
# GStreamer quietly leaves it out.
libav="$(brew --prefix gstreamer)/lib/gstreamer-1.0/libgstlibav.dylib"
users=("$libav" "$(brew --prefix chromaprint)/lib/libchromaprint.dylib")
missing=0
for user in "${users[@]}"; do
  # Lines such as "(undefined) external _av_malloc (from libavcodec.63)".
  nm -m -u "$user" |
    sed -n 's/.* external \(_[A-Za-z0-9_]*\) (from \(lib[a-z]*\)[.0-9]*).*/\1 \2/p' |
    sort -u > "$work_dir/imports"
  if ! grep -Eq ' lib(av|sw)' "$work_dir/imports"; then
    # The libav plugin can't not use FFmpeg: the output has changed.
    if [[ $user == "$libav" ]]; then
      echo "Couldn't find what $user uses from FFmpeg in:" >&2
      nm -m -u "$user" | head -n 20 >&2
      exit 1
    fi
    continue
  fi
  echo "$(basename "$user") uses, from each library:"
  awk '{ print $2 }' "$work_dir/imports" | sort | uniq -c
  for lib in "${audio_ffmpeg_libs[@]}"; do
    major="$(audio_ffmpeg_major "$lib")"
    awk -v lib="lib$lib" '$2 == lib { print $1 }' "$work_dir/imports" > "$work_dir/wanted"
    [[ -s "$work_dir/wanted" ]] || continue
    exports "$output_dir/lib/lib$lib.$major.dylib" | sort -u > "$work_dir/have"
    while read -r symbol; do
      echo "$(basename "$user") needs $symbol from lib$lib, which this build doesn't have" >&2
      missing=1
    done < <(comm -23 "$work_dir/wanted" "$work_dir/have")
  done
done
if (( missing )); then
  exit 1
fi
