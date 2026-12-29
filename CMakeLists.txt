cmake_minimum_required(VERSION 3.10)

project(MoonlightWasm VERSION 1.0)

option(MOONLIGHT_DEBUG_MODE "Enable native debug logging and temporary debug hooks" OFF)
if(MOONLIGHT_DEBUG_MODE)
    set(MOONLIGHT_DEBUG_VALUE 1)
else()
    set(MOONLIGHT_DEBUG_VALUE 0)
endif()

add_compile_options(-w -pthread -s WASM=1 -fno-ident -O3 -flto -DSAMSUNG_WRT -DOS_WASM -DNDEBUG)

add_library(moonlight-rs STATIC
    moonlight-common-c/nanors/rs.c
    moonlight-common-c/nanors/deps/obl/oblas_common.c
    moonlight-common-c/nanors/deps/obl/oblas_lite.c)
target_include_directories(moonlight-rs PUBLIC
    moonlight-common-c/nanors
    moonlight-common-c/nanors/deps
    moonlight-common-c/nanors/deps/obl)
target_compile_features(moonlight-rs PUBLIC c_std_99)

add_library(moonlight-enet STATIC
    moonlight-common-c/enet/callbacks.c
    moonlight-common-c/enet/compress.c
    moonlight-common-c/enet/host.c
    moonlight-common-c/enet/list.c
    moonlight-common-c/enet/packet.c
    moonlight-common-c/enet/peer.c
    moonlight-common-c/enet/protocol.c
    moonlight-common-c/enet/unix.c
    moonlight-common-c/enet/win32.c
)
target_compile_definitions(moonlight-enet PUBLIC
    LC_CHROME
    HAS_SOCKLEN_T=1
    HAS_FCNTL=1
    NO_MSGAPI=1
    HAS_SOCKLEN_T=1)
target_include_directories(moonlight-enet PUBLIC
    moonlight-common-c/enet/include)

add_library(moonlight-common-c STATIC
    moonlight-common-c/src/AudioStream.c
    moonlight-common-c/src/ByteBuffer.c
    moonlight-common-c/src/Connection.c
    moonlight-common-c/src/ConnectionTester.c
    moonlight-common-c/src/ControlStream.c
    moonlight-common-c/src/FakeCallbacks.c
    moonlight-common-c/src/InputStream.c
    moonlight-common-c/src/LinkedBlockingQueue.c
    moonlight-common-c/src/Misc.c
    moonlight-common-c/src/Platform.c
    moonlight-common-c/src/PlatformCrypto.c
    moonlight-common-c/src/PlatformSockets.c
    moonlight-common-c/src/RecorderCallbacks.c
    moonlight-common-c/src/RtpAudioQueue.c
    moonlight-common-c/src/RtpVideoQueue.c
    moonlight-common-c/src/RtspConnection.c
    moonlight-common-c/src/RtspParser.c
    moonlight-common-c/src/SdpGenerator.c
    moonlight-common-c/src/SimpleStun.c
    moonlight-common-c/src/VideoDepacketizer.c
    moonlight-common-c/src/VideoStream.c
)
target_compile_definitions(moonlight-common-c PUBLIC
    LC_CHROME)
# Keep the native-only WMP diagnostic callback out of the Emscripten build.
# add_compile_options() is global; make this target's platform guard explicit.
target_compile_definitions(moonlight-common-c PRIVATE
    OS_WASM)
# Keep Limelog() on the callback path in every build. ClLogMessage applies the debug filter.
target_compile_definitions(moonlight-common-c PRIVATE
    LC_LOG)
target_include_directories(moonlight-common-c PUBLIC
    moonlight-common-c/src
    moonlight-common-c/enet/include
    moonlight-common-c/nanors
    moonlight-common-c/nanors/deps
    moonlight-common-c/nanors/deps/obl)
target_compile_features(moonlight-common-c PUBLIC c_std_11)
set_target_properties(moonlight-common-c
    PROPERTIES
        COMPILE_FLAGS
            "-s USE_CRYPTO=1 -s USE_SSL=1")

add_library(libgamestream STATIC
    libgamestream/http.c
    libgamestream/mkcert.c
    libgamestream/pairing.c
)
target_include_directories(libgamestream PUBLIC
    libgamestream)
set_target_properties(libgamestream
    PROPERTIES
        COMPILE_FLAGS
            "-s USE_CRYPTO=1 -s USE_SSL=1 -s USE_CURL=1")

set(FFMPEG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/ffmpeg/install" CACHE PATH "Minimal Emscripten FFmpeg installation")

if(NOT EXISTS "${FFMPEG_ROOT}/lib/libopus.a")
    message(FATAL_ERROR "Missing FFmpeg external Opus static library: ${FFMPEG_ROOT}/lib/libopus.a")
endif()
add_library(opus STATIC IMPORTED GLOBAL)
set_target_properties(opus PROPERTIES
    IMPORTED_LOCATION "${FFMPEG_ROOT}/lib/libopus.a")
target_link_libraries(opus INTERFACE m)

foreach(component avfilter avcodec swresample avutil)
    if(NOT EXISTS "${FFMPEG_ROOT}/lib/lib${component}.a")
        message(FATAL_ERROR "Missing FFmpeg static library: ${FFMPEG_ROOT}/lib/lib${component}.a")
    endif()
    add_library(ffmpeg_${component} STATIC IMPORTED GLOBAL)
    set_target_properties(ffmpeg_${component} PROPERTIES
        IMPORTED_LOCATION "${FFMPEG_ROOT}/lib/lib${component}.a")
endforeach()

add_library(moonlight-network-test STATIC
    common/network_test.c
)
target_include_directories(moonlight-network-test PUBLIC common)
target_compile_features(moonlight-network-test PUBLIC c_std_99)

add_executable(moonlight-wasm
    common/audio_route_policy.c
    common/local_test_feeder.c
    wasm/local_test_emss.cpp
    wasm/libchelper.c
    wasm/auddec.cpp
    wasm/dolby_decoder.cpp
    wasm/opus_dolby_transcoder.cpp
    common/audio_transcode_worker.cpp
    wasm/audio_emss_track_context.cpp
    wasm/opus_dolby_transcode_processor.cpp
    wasm/opus_pcm_transcode_processor.cpp
    wasm/connectionlistener.cpp
    wasm/gamepad.cpp
    wasm/http.cpp
    wasm/input.cpp
    wasm/main.cpp
    wasm/profiling.cpp
    wasm/wasmplayer.cpp
)
target_compile_definitions(moonlight-wasm PRIVATE
    MOONLIGHT_DEBUG_MODE=${MOONLIGHT_DEBUG_VALUE}
)
target_include_directories(moonlight-wasm PUBLIC
    common
    wasm
    wasm/dispatcher
    moonlight-common-c/src
    moonlight-common-c/enet/include
    moonlight-common-c/nanors
    moonlight-common-c/nanors/deps
    moonlight-common-c/nanors/deps/obl
    libgamestream
    ${FFMPEG_ROOT}/include
)
set_target_properties(moonlight-wasm
    PROPERTIES
        COMPILE_FLAGS
            "-s USE_CRYPTO=1 -s USE_SSL=1 -s USE_CURL=1")
target_compile_features(moonlight-wasm PUBLIC cxx_std_17)
# The WASM C++ sources do not use C++ exceptions.
# Keep RTTI enabled because Emscripten Embind requires it for unbound type names.
target_compile_options(moonlight-wasm PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>"
)
set_target_properties(moonlight-wasm
    PROPERTIES
        LINK_FLAGS
            "--bind \
             -pthread \
             -O3 \
             -flto \
             -s TOTAL_MEMORY=134217728 \
             -s TOTAL_STACK=16777216 \
             -s NO_EXIT_RUNTIME=1 \
             -s \"EXPORTED_FUNCTIONS=['_main','_malloc','_free']\" \
             -s USE_PTHREADS=1 \
             -s PTHREAD_POOL_SIZE=8 \
             -s WASM=1 \
             -s ENVIRONMENT_MAY_BE_TIZEN \
             -s USE_SDL=2 \
             -s USE_WEBGL2=1 \
             -s FULL_ES3=1 \
             -s USE_CRYPTO=1 \
             -s USE_SSL=1 \
             -s USE_CURL=1")
target_link_libraries(moonlight-wasm PUBLIC
    moonlight-network-test
    libgamestream
    ffmpeg_avfilter
    ffmpeg_avcodec
    ffmpeg_swresample
    ffmpeg_avutil
    opus
    moonlight-common-c
    moonlight-enet
    moonlight-rs
)

set(EMSCRIPTEN_OUTPUT_FILES
  "${CMAKE_CURRENT_BINARY_DIR}/moonlight-wasm.js.mem"
  "${CMAKE_CURRENT_BINARY_DIR}/moonlight-wasm.wasm"
  "${CMAKE_CURRENT_BINARY_DIR}/moonlight-wasm.worker.js"
)

install(TARGETS moonlight-wasm RUNTIME DESTINATION widget)
install(FILES ${EMSCRIPTEN_OUTPUT_FILES} DESTINATION widget OPTIONAL)
install(DIRECTORY wasm/static DESTINATION widget)
# Local audio-test assets are staged once in the hybrid package's shared/res
# directory by scripts/package-hybrid-wgt.sh. Do not copy them into res/wgt.
install(DIRECTORY wasm/platform DESTINATION widget)
install(DIRECTORY res/service DESTINATION widget)
install(FILES wasm/index.html DESTINATION widget)
install(FILES res/config.xml DESTINATION widget)
install(FILES res/platform.js DESTINATION widget)
