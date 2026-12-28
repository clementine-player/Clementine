# The parts of FFmpeg that Clementine uses, for the audio-only FFmpeg that the
# Windows installer and the Mac DMG ship instead of the full one.
#
# GStreamer's libav plugin is how Clementine plays WMA, ALAC, Monkey's Audio
# and others, and how it encodes WMA. A packaged FFmpeg also links to every
# video encoder and much else that Clementine never uses. This builds FFmpeg's
# own audio codecs, and nothing external. The libav plugin is still the
# packaged one: it works with any FFmpeg of the same major versions, and just
# doesn't offer the codecs that aren't there.
#
# Sourced by dist/windows/build-audio-ffmpeg.sh and
# dist/macos/build-audio-ffmpeg.sh, in FFmpeg's source directory. Sets
# audio_ffmpeg_args to the configure arguments that choose what's built.

# FFmpeg's libraries, as the libav plugin links them. Their major versions are
# in their file names, which have to match the packaged FFmpeg's.
audio_ffmpeg_libs=(avcodec avfilter avformat avutil swresample)

# Prints the major version of one of audio_ffmpeg_libs in this source.
audio_ffmpeg_major() {
  # Not ${lib^^}, which the Mac's bash 3 doesn't have.
  local lib=$1 upper
  upper=$(tr a-z A-Z <<<"$lib")
  cat "lib$lib"/version*.h |
    sed -n "s/^#define LIB${upper}_VERSION_MAJOR  *\([0-9]*\).*/\1/p"
}

# Every decoder in the audio sections of FFmpeg's list of codecs, and two that
# it lists with the video ones.
_audio_ffmpeg_decoders=$(sed -n '\|^/\* audio codecs \*/|,\|^/\* subtitles \*/|p' \
  libavcodec/allcodecs.c |
  sed -n 's/^extern const FFCodec ff_\([a-z0-9_]*\)_decoder;.*/\1/p')
if [[ $(wc -w <<<"$_audio_ffmpeg_decoders") -lt 100 ]]; then
  echo "Couldn't find the audio decoders in allcodecs.c" >&2
  exit 1
fi
_audio_ffmpeg_decoders="$_audio_ffmpeg_decoders dvaudio s302m"

# The formats GStreamer has no demuxer of its own for. The libav plugin leaves
# out the others anyway.
_audio_ffmpeg_demuxers="aiff ape avs bfstm brstm daud dsf iff mmf mpc mpc8 nsv
  nut pva tta voc wsaud xwma"

# What those demuxers split their streams with.
_audio_ffmpeg_parsers="aac aac_latm ac3 adx cook dca flac gsm mlp mpegaudio opus
  sipr tak vorbis xma"

# For Transcoder's Windows Media audio.
_audio_ffmpeg_encoders="wmav1 wmav2"

_audio_ffmpeg_join() { tr -s ' \n' ',' <<<"$*" | sed 's/,$//'; }

audio_ffmpeg_args=(
  --enable-gpl
  --enable-version3
  --enable-shared
  --disable-static
  --disable-autodetect
  --disable-debug
  --disable-doc
  --disable-programs
  --disable-network
  --disable-avdevice
  --disable-swscale
  --disable-everything
  --enable-decoder="$(_audio_ffmpeg_join $_audio_ffmpeg_decoders)"
  --enable-demuxer="$(_audio_ffmpeg_join $_audio_ffmpeg_demuxers)"
  --enable-parser="$(_audio_ffmpeg_join $_audio_ffmpeg_parsers)"
  --enable-encoder="$(_audio_ffmpeg_join $_audio_ffmpeg_encoders)"
)
