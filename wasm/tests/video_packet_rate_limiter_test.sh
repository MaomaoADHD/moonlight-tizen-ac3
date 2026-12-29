#!/bin/sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)"
CXX="${CXX:-c++}"
BIN="${TMPDIR:-/tmp}/video_packet_rate_limiter_test"
"$CXX" -std=c++17 -Wall -Wextra -Werror -pthread -I"$ROOT/wasm" \
  "$ROOT/wasm/tests/video_packet_rate_limiter_test.cpp" -o "$BIN"
"$BIN"
