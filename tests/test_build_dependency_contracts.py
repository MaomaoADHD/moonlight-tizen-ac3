#!/usr/bin/env python3
"""Build-contract checks for shared static dependencies and JSON-only local video metadata."""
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

emss_local_test = read("wasm/local_test_emss.cpp")
media_generator = read("scripts/generate-local-test-media.py")
video_index = read("res/LFE-SBR-video-index.json")
assert 'root["codec_string"]' in emss_local_test
assert 'video/mp4; codecs=' in emss_local_test and 'codecString' in emss_local_test
assert 'root["codec_string"]' not in media_generator
assert '"-profile:v", "high", "-level:v", "3.1"' in media_generator
assert 'stream=profile,level' in media_generator
assert 'codec_string = "avc1.64001f"' in media_generator
assert '"codec_profile":"High","codec_level":31,"codec_string":"avc1.64001f"' in video_index
assert 'description.mime = "video/mp4; codecs=\\\"" + codecString' in emss_local_test

assert "h264bitstream" not in cmake
assert "h264bitstream" not in dockerfile
assert "h264bitstream" not in webapp_dockerfile
assert "COPY --chown=moonlight opus" not in dockerfile
assert "COPY --chown=moonlight opus" not in webapp_dockerfile
assert "#include <h264_stream.h>" not in wasm_player
assert "#include <h264_stream.h>" not in local_test
assert "h264_new()" not in local_test and "read_nal_unit(" not in local_test
assert "parse_video_description" not in local_test
assert "h264bitstream" not in native_build
assert "h264_nal.o" not in native_build
engine_api = read("wmp/engine/mlclient/engine_api.c")
engine_header = read("wmp/engine/mlclient/mlengine.h")
engine_host_api = read("wmp/dotnet-host/EngineApi.cs")
package_script = read("scripts/package-hybrid-wgt.sh")
assert "int ml_engine_local_esplus_test_start_v2(" not in engine_api
assert "return -101;" not in engine_api
assert "int ml_engine_local_esplus_test_start_v2(" not in engine_header
assert engine_api.count("int ml_engine_local_esplus_test_start(") == 1
assert "int audio_sample_rate, int video_source_width, int video_source_height," in engine_api
assert "video_source_width, video_source_height, surround_upmix_enabled," in engine_api
assert "int audio_sample_rate, int video_source_width, int video_source_height," in engine_header
assert 'resolve, "ml_engine_local_esplus_test_start"' in engine_host_api
assert 'resolve, "ml_engine_local_esplus_test_start_v2"' not in engine_host_api
assert "ml_engine_local_esplus_test_start" in native_build
assert "ml_engine_local_esplus_test_start_v2" not in native_build
assert "video_source_width" in local_test and "video_source_height" in local_test
assert "videoIndex.Width" in read("wmp/dotnet-host/HostProtocol.cs")
assert 'Name = "width"' in read("wmp/dotnet-host/HostProtocol.cs")
assert 'Name = "height"' in read("wmp/dotnet-host/HostProtocol.cs")
assert "h264bitstream" not in read("wmp/tests/local_test_esplus_engine_integration.sh")
assert "h264bitstream" not in read("wmp/tests/local_test_esplus_core_harness.sh")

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
assert "ml_engine_get_surround_upmix_failure_code" not in package_script
assert "WMP TPK must target Tizen 5.0 / API 5" in package_script
assert "WMP TPK must target Tizen 6.0 / API 8" not in package_script
assert "must use the Tizen API 5 .NET host" in package_script
assert "must use the Tizen API 8 .NET host" not in package_script

print("Build dependency reuse contracts passed.")
