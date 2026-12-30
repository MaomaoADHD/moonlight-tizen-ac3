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
  -o "$tmp/libmoonlight_tv_audio_diagnostics-release.so" -ldl -pthread
cc -std=c99 -O2 -Wall -Wextra -Werror -DMOONLIGHT_TV_AUDIO_DIAGNOSTICS_DEBUG=1 \
  -fPIC -shared "$ROOT/tv-audio-diagnostics/native/tv_audio_diagnostics.c" \
  -o "$tmp/libmoonlight_tv_audio_diagnostics-debug.so" -ldl -pthread
for configuration in release debug; do
  library="$tmp/libmoonlight_tv_audio_diagnostics-$configuration.so"
  nm -D --defined-only "$library" |
    grep -q 'moonlight_tv_audio_diagnostics_query_json'
  if readelf -d "$library" | grep -q 'NEEDED.*libaudio-control'; then
    echo "TV audio diagnostics library must resolve firmware libraries optionally." >&2
    exit 1
  fi
done
if strings "$tmp/libmoonlight_tv_audio_diagnostics-release.so" | grep -q 'tvSidNativeDiagnostics'; then
  echo "Release native library must not contain TV SID debug instrumentation." >&2
  exit 1
fi
strings "$tmp/libmoonlight_tv_audio_diagnostics-debug.so" |
  grep -q 'tvSidNativeDiagnostics'
for field in dlopenOk dlsymOk returnCode rawValue accepted; do
  grep -q "\"$field\"" "$ROOT/tv-audio-diagnostics/native/tv_audio_diagnostics.c"
done
package_script="$ROOT/scripts/package-hybrid-wgt.sh"
grep -q 'DEBUG_DIAGNOSTICS=1 bash tv-audio-diagnostics/native/build.sh' "$package_script"
grep -q 'DOTNET_BUILD_CONFIGURATION" == "Debug"' "$package_script"
echo "PASS: native diagnostics compile in both configurations; TV SID tracing is absent from Release."
