#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
command -v cc >/dev/null
command -v nm >/dev/null
command -v readelf >/dev/null
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
cc -std=c99 -O2 -Wall -Wextra -Werror -fPIC -shared \
  "$ROOT/tv-audio-diagnostics/native/tv_audio_diagnostics.c" \
  -o "$tmp/libmoonlight_tv_audio_diagnostics.so" -ldl -pthread
nm -D --defined-only "$tmp/libmoonlight_tv_audio_diagnostics.so" |
  grep -q 'moonlight_tv_audio_diagnostics_query_json'
if readelf -d "$tmp/libmoonlight_tv_audio_diagnostics.so" | grep -q 'NEEDED.*libaudio-control'; then
  echo "TV audio diagnostics library must resolve firmware libraries optionally." >&2
  exit 1
fi
echo "PASS: shared TV audio diagnostics library compiles and exports its C ABI."
