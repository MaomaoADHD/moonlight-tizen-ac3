#!/usr/bin/env python3
"""Build-contract checks for shared static dependencies and backend-only parsers."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
read = lambda path: (root / path).read_text()

cmake = read("CMakeLists.txt")
wasm_player = read("wasm/wasmplayer.cpp")
local_test = read("wmp/engine/mlclient/local_test_esplus.c")
native_build = read("wmp/engine/mlclient/build-engine-so.sh")
lifecycle_test = read("wmp/tests/audio_lifecycle_barrier_test.sh")
dockerfile = read("Dockerfile")
webapp_dockerfile = read("Dockerfile.webapp")
passthrough_test = read("wmp/tests/wmp_audio_passthrough_test.c")
wasm_ffmpeg = read("scripts/build-ffmpeg.sh")
arm_ffmpeg = read("scripts/build-ffmpeg-arm.sh")

assert "h264bitstream" not in cmake
assert "h264bitstream" not in dockerfile
assert "h264bitstream" not in webapp_dockerfile
assert "COPY --chown=moonlight opus" not in dockerfile
assert "COPY --chown=moonlight opus" not in webapp_dockerfile
assert "#include <h264_stream.h>" not in wasm_player
assert "h264_stream_t *parser" in local_test
assert "h264_new()" in local_test and "read_nal_unit(" in local_test
assert 'for src in h264_nal h264_sei h264_stream' in native_build

assert "add_library(opus STATIC IMPORTED GLOBAL)" in cmake
assert 'IMPORTED_LOCATION "${FFMPEG_ROOT}/lib/libopus.a"' in cmake
assert "add_library(opus STATIC\n" not in cmake
assert "opus/include" not in cmake and "opus/src" not in cmake
assert "--enable-fixed-point" in wasm_ffmpeg and "--enable-fixed-point" in arm_ffmpeg
assert "libopus-fixed:$BUILD_TAG" in arm_ffmpeg
assert 'cp "$OPUS_PREFIX/lib/libopus.a" "$PREFIX/lib/libopus.a"' in wasm_ffmpeg
assert 'cp "$OPUS_PREFIX/lib/libopus.a" "$PREFIX/lib/libopus.a"' in arm_ffmpeg
assert '-s "$PREFIX/lib/libopus.a"' in wasm_ffmpeg
assert '-s "$PREFIX/lib/libopus.a"' in arm_ffmpeg
assert 'test -s "$FFMPEG_PREFIX/lib/libopus.a"' in native_build
assert '"$FFMPEG_PREFIX/lib/libopus.a"' in native_build
assert "OPUS_OBJECTS" not in native_build
assert "MLT/opus/" not in native_build
assert '#include "opus_multistream.h"' not in read("wmp/engine/mlclient/audio_opus.c")
assert "ROOT/opus/" not in lifecycle_test
assert passthrough_test.index("#ifdef MOONLIGHT_REAL_DECODER") < passthrough_test.index('#include "opus_multistream.h"')
assert "ml_engine_get_surround_upmix_status" not in local_test

print("Build dependency reuse contracts passed.")
