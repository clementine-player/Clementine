#!/bin/bash
# Test audio: 5 minutes of tones, in the formats the remotes play. Needs ffmpeg.
set -eu
OUT=${1:?usage: make-media.sh DIR}
mkdir -p "$OUT"
src=(-f lavfi -i "sine=frequency=440:duration=300,aformat=channel_layouts=stereo")
ffmpeg -loglevel error -y "${src[@]}" -c:a libopus -b:a 128k "$OUT/tone.ogg"
ffmpeg -loglevel error -y "${src[@]}" -c:a libmp3lame -b:a 128k "$OUT/tone.mp3"
ffmpeg -loglevel error -y "${src[@]}" -c:a aac -b:a 128k "$OUT/tone.m4a"
ls -l "$OUT"
