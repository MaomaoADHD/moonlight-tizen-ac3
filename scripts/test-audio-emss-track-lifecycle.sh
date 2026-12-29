#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="$(mktemp "${TMPDIR:-/tmp}/audio-emss-track-lifecycle-test.XXXXXX")"
trap 'rm -f "$BINARY"' EXIT
c++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread \
  -I"$ROOT/wasm" \
  "$ROOT/wasm/audio_transcode_session.cpp" \
  "$ROOT/wasm/audio_emss_track_lifecycle.cpp" \
  "$ROOT/tests/audio_emss_track_lifecycle_test.cpp" \
  -o "$BINARY"
"$BINARY"
echo "PASS: EMSS audio-track registration ordering and stale callback rejection"
