#!/usr/bin/env bash
# Checks that a packaged Clementine can play a song over HTTPS. For CI, which
# plays one from this repository on GitHub.
#
# usage: smoke-test-https.sh <clementine> <url>
#
# GitHub sometimes answers 503 when it's busy, which says nothing about the
# build, so this waits and tries again. Any other failure is final.
# SMOKE_TEST_DELAYS changes how many seconds it waits before each new try.
set -euo pipefail

clementine="$1"
url="$2"

log="$(mktemp)"
trap 'rm -f "$log"' EXIT

for delay in ${SMOKE_TEST_DELAYS:-15 30 60} last; do
  if "$clementine" --play-and-exit 30 "$url" 2>&1 | tee "$log"; then
    exit 0
  fi
  # As GStreamer reports it, and as Qt does.
  if ! grep -qE '\(503\)|status code 503' "$log"; then
    exit 1
  fi
  if [ "$delay" != last ]; then
    echo "The server answered 503. Trying again in $delay seconds."
    sleep "$delay"
  fi
done

echo "The server still answers 503."
exit 1
