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
if grep -qE 'TV_SID_|tvSid(AudioOut|Optical|Native)' "$ROOT/tv-audio-diagnostics/native/tv_audio_diagnostics.c"; then
  echo "Native diagnostics must not query TV_SID localization identifiers." >&2
  exit 1
fi
grep -q 'optical_selected_json' "$ROOT/tv-audio-diagnostics/native/tv_audio_diagnostics.c"
cat > "$tmp/route_selection_test.c" <<EOF
#include "$ROOT/tv-audio-diagnostics/native/tv_audio_diagnostics.c"
#include <assert.h>
int main(void) {
  assert(strcmp(optical_selected_json(1, 1), "true") == 0);
  assert(strcmp(optical_selected_json(1, 9), "true") == 0);
  assert(strcmp(optical_selected_json(1, 11), "true") == 0);
  assert(strcmp(optical_selected_json(1, 0), "false") == 0);
  assert(strcmp(optical_selected_json(1, 2), "false") == 0);
  assert(strcmp(optical_selected_json(1, 12), "false") == 0);
  assert(strcmp(optical_selected_json(1, 13), "null") == 0);
  assert(strcmp(optical_selected_json(0, 1), "null") == 0);
  return 0;
}
EOF
cc -std=c99 -O2 -Wall -Wextra -Werror "$tmp/route_selection_test.c" \
  -o "$tmp/route_selection_test" -ldl -pthread
"$tmp/route_selection_test"
package_script="$ROOT/scripts/package-hybrid-wgt.sh"
grep -q 'DEBUG_DIAGNOSTICS=1 bash tv-audio-diagnostics/native/build.sh' "$package_script"
grep -q 'DOTNET_BUILD_CONFIGURATION" == "Debug"' "$package_script"
echo "PASS: native diagnostics compile in both configurations; selected SPDIF route mapping and unknown-state handling pass."
