#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="$(mktemp "${TMPDIR:-/tmp}/audio-emss-track-context-test.XXXXXX")"
trap 'rm -f "$BINARY"' EXIT
c++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread \
  -I"$ROOT/wasm" \
  "$ROOT/wasm/audio_emss_track_context.cpp" \
  "$ROOT/tests/audio_emss_track_context_test.cpp" \
  -o "$BINARY"
"$BINARY"
echo "PASS: direct EMSS delivery lease retains track resources through blocked close"
