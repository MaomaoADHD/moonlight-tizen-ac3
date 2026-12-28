#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EMSDK_ROOT="${EMSDK:-/opt/emscripten-release-bundle/emsdk}"
WORK_BASE="${FFMPEG_WASM_TEST_WORK_DIR:-$ROOT/.cache/wasm-surround-upmix}"
WORK_DIR="$WORK_BASE/build"
PREFIX="$WORK_BASE/ffmpeg-install"
BINARY="$WORK_BASE/audio_transcode_worker_ffmpeg_test.js"

mkdir -p "$HOME"
export EM_CONFIG="${EM_CONFIG:-$HOME/.emscripten}"

if [[ ! -s "$EM_CONFIG" ]]; then
  test -x "$EMSDK_ROOT/emsdk"
  echo "Emscripten config is missing at $EM_CONFIG; regenerating it from the preinstalled latest-fastcomp SDK."
  EMSDK_BASH=1 "$EMSDK_ROOT/emsdk" activate latest-fastcomp
fi

if [[ -f "$EMSDK_ROOT/emsdk_env.sh" ]]; then
  source "$EMSDK_ROOT/emsdk_env.sh" >/dev/null
else
  test -x "$EMSDK_ROOT/emsdk"
  eval "$(EMSDK_BASH=1 "$EMSDK_ROOT/emsdk" construct_env)"
fi

export EM_CACHE="${EM_CACHE:-$HOME/.emscripten_cache}"
mkdir -p "$EM_CACHE"

for tool in emcc pkg-config; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "Required tool is not available after initializing Emscripten: $tool" >&2
    exit 1
  fi
done

mkdir -p "$WORK_DIR/bin" "$PREFIX"
# Samsung's bundled Emscripten SDK exposes emcc but may omit the em++ launcher.
# Emscripten selects C++ mode from argv[0], so an em++-named symlink is sufficient.
if ! command -v em++ >/dev/null 2>&1; then
  ln -sfn "$(command -v emcc)" "$WORK_DIR/bin/em++"
fi
export PATH="$WORK_DIR/bin:$PATH"
command -v em++ >/dev/null 2>&1 || {
  echo "Unable to provide the em++ C++ driver using the installed emcc." >&2
  exit 1
}

echo "::group::Build production-configured WebAssembly FFmpeg"
FFMPEG_WORK_DIR="$WORK_DIR" FFMPEG_ROOT="$PREFIX" bash "$ROOT/scripts/build-ffmpeg.sh"
echo "::endgroup::"

OPUS_PREFIX="$WORK_DIR/libopus-install"
export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig:$OPUS_PREFIX/lib/pkgconfig"
pkg-config --exists libavfilter libavcodec libavutil libswresample opus

echo "::group::Compile production Surround Upmix processor for wasm32"
OBJECT_DIR="$WORK_DIR/objects"
mkdir -p "$OBJECT_DIR"

# Match the production WebAssembly memory and pthread configuration from
# CMakeLists.txt. In particular, keep memory fixed; do not enable growth.
COMPILE_FLAGS=(
  -std=c++17 -O3 -flto -pthread -Wall -Wextra -D__STDC_CONSTANT_MACROS
  -DMOONLIGHT_SURROUND_UPMIX_DIAGNOSTICS
  -I"$ROOT/wasm"
  -I"$ROOT/moonlight-common-c/src"
  -I"$OPUS_PREFIX/include/opus"
  -I"$PREFIX/include"
)
read -r -a FFMPEG_CFLAGS <<< "$(pkg-config --static --cflags libavfilter libavcodec libavutil libswresample)"
read -r -a OPUS_CFLAGS <<< "$(pkg-config --static --cflags opus)"
COMPILE_FLAGS+=("${FFMPEG_CFLAGS[@]}" "${OPUS_CFLAGS[@]}")

SOURCES=(
  "$ROOT/tests/audio_transcode_worker_ffmpeg_test.cpp"
  "$ROOT/wasm/audio_transcode_worker.cpp"
  "$ROOT/wasm/opus_dolby_transcode_processor.cpp"
  "$ROOT/wasm/opus_dolby_transcoder.cpp"
)
OBJECTS=()
for index in "${!SOURCES[@]}"; do
  object="$OBJECT_DIR/$index.o"
  em++ "${COMPILE_FLAGS[@]}" -c "${SOURCES[$index]}" -o "$object"
  OBJECTS+=("$object")
done

read -r -a FFMPEG_LIBS <<< "$(pkg-config --static --libs libavfilter libavcodec libavutil libswresample)"
read -r -a OPUS_LIBS <<< "$(pkg-config --static --libs opus)"
em++ -O3 -flto -pthread "${OBJECTS[@]}" \
  "${FFMPEG_LIBS[@]}" "${OPUS_LIBS[@]}" -lm \
  -s WASM=1 \
  -s TOTAL_MEMORY=134217728 \
  -s TOTAL_STACK=16777216 \
  -s USE_PTHREADS=1 \
  -s PTHREAD_POOL_SIZE=8 \
  -s EXIT_RUNTIME=1 \
  -s ENVIRONMENT=web,worker \
  -o "$BINARY"
echo "::endgroup::"

cat > "$WORK_BASE/index.html" <<'HTML'
<!doctype html>
<html>
<head><meta charset="utf-8"><title>Surround Upmix WASM harness</title></head>
<body>
<pre id="output"></pre>
<script type="module">
const output = document.getElementById("output");
if (!crossOriginIsolated || typeof SharedArrayBuffer === "undefined") {
  document.body.setAttribute("data-isolation-error", "SharedArrayBuffer requires cross-origin isolation");
  throw new Error("WebAssembly pthreads require cross-origin isolation");
}
document.body.setAttribute("data-isolated", "true");

let resolveExit;
let rejectExit;
const exitPromise = new Promise((resolve, reject) => {
  resolveExit = resolve;
  rejectExit = reject;
});
window.Module = {
  print: function (value) {
    output.textContent += String(value) + "\\n";
  },
  printErr: function (value) {
    output.textContent += "STDERR: " + String(value) + "\\n";
  },
  onRuntimeInitialized: function () {
    document.body.setAttribute("data-runtime-initialized", "true");
  },
  onExit: function (status) {
    document.body.setAttribute("data-exit-code", String(status));
    resolveExit(status);
  },
  onAbort: function (reason) {
    document.body.setAttribute("data-abort", String(reason));
    rejectExit(new Error(String(reason)));
  }
};

const scriptLoaded = new Promise((resolve, reject) => {
  const script = document.createElement("script");
  script.src = "audio_transcode_worker_ffmpeg_test.js";
  script.onload = resolve;
  script.onerror = () => reject(new Error("Failed to load the WebAssembly harness script"));
  document.body.appendChild(script);
});
await scriptLoaded;
const exitCode = await Promise.race([
  exitPromise,
  new Promise((_, reject) => setTimeout(() => reject(new Error("WebAssembly harness timed out")), 110000))
]);
if (exitCode !== 0) {
  throw new Error("WebAssembly harness exited with status " + exitCode);
}
document.body.setAttribute("data-harness-complete", "true");
</script>
</body>
</html>
HTMLHTML

echo "WASM browser harness generated: $WORK_BASE/index.html"
