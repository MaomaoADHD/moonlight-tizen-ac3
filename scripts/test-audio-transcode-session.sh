#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="$(mktemp "${TMPDIR:-/tmp}/audio-transcode-session-test.XXXXXX")"
trap 'rm -f "$BINARY"' EXIT
c++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread \
  -I"$ROOT/wasm" \
  "$ROOT/wasm/audio_transcode_session.cpp" \
  "$ROOT/tests/audio_transcode_session_test.cpp" \
  -o "$BINARY"
"$BINARY"
echo "PASS: audio session generation, invalidation and stale-session rejection"
