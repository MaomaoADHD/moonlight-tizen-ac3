#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="$(mktemp "${TMPDIR:-/tmp}/audio-transcode-worker-test.XXXXXX")"
trap 'rm -f "$BINARY"' EXIT
c++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread \
  -I"$ROOT/wasm" \
  "$ROOT/wasm/audio_transcode_worker.cpp" \
  "$ROOT/tests/audio_transcode_worker_test.cpp" \
  -o "$BINARY"
"$BINARY"
echo "PASS: isolated audio worker ownership and bounded input/output queues"
