#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
ARM_CC="${ARM_CC:-/opt/wmp-tizen-deps/toolchain/data/tools/arm-linux-gnueabi-gcc-6.2/bin/arm-linux-gnueabi-gcc}"
SYSROOT="${SYSROOT:-${WMP_DEPS:-/opt/wmp-tizen50-deps}/sysroot}"
test -x "$ARM_CC"
test -d "$SYSROOT"
OUTPUT="${OUTPUT:-$ROOT/tv-audio-diagnostics/native/libmoonlight_tv_audio_diagnostics.so}"
mkdir -p "$(dirname "$OUTPUT")"
DEBUG_FLAGS=()
if [[ "${DEBUG_DIAGNOSTICS:-0}" == "1" ]]; then
  DEBUG_FLAGS+=("-DMOONLIGHT_TV_AUDIO_DIAGNOSTICS_DEBUG=1")
fi
"$ARM_CC" --sysroot="$SYSROOT" -std=c99 -O2 -Wall -Wextra -Werror "${DEBUG_FLAGS[@]}" \
  -fPIC -shared "$ROOT/tv-audio-diagnostics/native/tv_audio_diagnostics.c" \
  -o "$OUTPUT" -ldl -pthread
file "$OUTPUT"
readelf -h "$OUTPUT" | grep -q 'Machine:.*ARM'
readelf -d "$OUTPUT" > "$OUTPUT.dynamic.txt"
if grep -q 'NEEDED.*libaudio-control' "$OUTPUT.dynamic.txt"; then
  echo "The diagnostics library must resolve TV firmware libraries optionally at runtime." >&2
  exit 1
fi
echo "Built shared TV audio diagnostics library: $OUTPUT"
