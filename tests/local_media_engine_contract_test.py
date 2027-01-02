#!/usr/bin/env python3
"""Source-contract checks for the isolated local EMSS and ESPlus test engines.

These checks do not emulate Samsung EMSS or ESPlus. They verify production
isolation, worker, callback, A/V feeder, and teardown contracts. The common
feeder's runtime behavior is exercised by wmp/tests/local_test_feeder_test.sh.
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

def require(condition, message):
    if not condition:
        raise AssertionError(message)

def body(source, start, end):
    a = source.find(start)
    require(a >= 0, f"missing source marker: {start}")
    b = source.find(end, a + len(start))
    require(b >= 0, f"missing end marker after: {start}")
    return source[a:b]

emss = (ROOT / "wasm/local_test_emss.cpp").read_text()
esplus = (ROOT / "wmp/engine/mlclient/local_test_esplus.c").read_text()
esplus_player = (ROOT / "wmp/engine/mlclient/esplus_player.c").read_text()
opus_renderer = (ROOT / "wmp/engine/mlclient/audio_opus.c").read_text()
sdp_generator = (ROOT / "moonlight-common-c/src/SdpGenerator.c").read_text()
feeder = (ROOT / "common/local_test_feeder.c").read_text()

route_policy = (ROOT / "common/audio_route_policy.h").read_text()
route_policy_impl = (ROOT / "common/audio_route_policy.c").read_text()
require("m_audioCodecData.clear()" in emss and
        "m_opusPreSkipSamples = 0" in emss,
        "EMSS must clear codec-private state between local tests")
require("readJsonHexBytes(root, \"codec_data_hex\", *codecData)" in emss and
        "validateOpusHead(*codecData, parsedPreSkip)" in emss and
        "mime, codecData, m_audioDecodingMode" in emss,
        "EMSS Opus track must register the fixture OpusHead, including its validated pre-skip")
require("packet.skip_samples = skipSamples" in emss and
        "packet.discard_padding_samples = discardPaddingSamples" in emss,
        "EMSS packet parsing must preserve per-packet skip and discard metadata")
require('#include "audio_route_policy.h"' in emss and
        "ml_audio_resolve_route(&routeRequest, &routeCapabilities, &m_audioRoute)" in emss and
        "routeRequest.requested_output_channels = requestedOutputChannels" in emss and
        "m_audioRoute.decoding_mode" in emss and
        "m_audioRoute.output_format" in emss,
        "EMSS local test must execute the shared route resolver and use its selected output/decoder mode")
require("addAudioTrack() && resolveAudioTrackCapability() && prepareAudioRoute()" in " ".join(emss.split()) and
        "m_opusPcmDecoder.InitializeOpus(" in emss and
        "m_opusDolbyTranscoder.Initialize(" in emss,
        "EMSS local test must execute the resolved PCM/E-AC-3 conversion route instead of rejecting it")
require("ML_AUDIO_SOURCE_EAC3_51" in emss and
        'audioCodec == 1 ? "eac3" : "opus"' in emss and
        "const bool convertedOpusRoute" in emss and
        "ML_AUDIO_PROCESS_OPUS_TO_PCM" in emss and
        "ML_AUDIO_PROCESS_OPUS_TO_EAC3" in emss and
        "!compressedRoute && !convertedOpusRoute" in emss,
        "EMSS must accept only the compressed routes and Opus conversions it actually executes")
require("avcodec_find_decoder(AV_CODEC_ID_OPUS)" in emss and
        "avcodec_find_encoder(AV_CODEC_ID_EAC3)" in emss and
        "resolveAudioTrackCapability()" in emss and
        "m_audioRoute.runtime_requirements != 0" in emss,
        "EMSS must verify FFmpeg and platform track capabilities before conversion initialization")
require("ml_audio_resolve_route(" in route_policy_impl and
        "ML_AUDIO_SOURCE_EAC3_51" in route_policy and
        "request->source != ML_AUDIO_SOURCE_EAC3_51" in route_policy_impl and
        "ML_AUDIO_PROCESS_EAC3_TO_PCM" in route_policy_impl and
        "ML_AUDIO_ENGINE_EMSS" in route_policy,
        "the shared deterministic route policy must remain the production resolver contract")

emss_worker = body(emss, "void workerLoop() {", "std::atomic<int> m_state")
require("return m_events.source_is_closed();" in emss_worker and
        emss_worker.find("return m_events.source_is_closed();") <
        emss_worker.find("addAudioTrack()") and
        'setError("source_attach_timeout")' in emss_worker,
        "EMSS must wait for the initial SetSrc kClosed callback before registering tracks")

emss_start = body(emss, "bool openAndPlay() {", "static int submitPacket(")
require(emss_start.find("m_source->Open(") < emss_start.find("m_media->Play(") and
        "waitFor(" not in emss_start and
        "media_play_timeout" not in emss_start,
        "EMSS Low Latency must request Open then Play without waiting for either callback")
require("return m_events.tracks_accept_packets()" in emss_worker and
        emss_worker.find("openAndPlay()") < emss_worker.find("return m_events.tracks_accept_packets()") <
        emss_worker.find("ml_local_test_feeder_start(&m_feeder, &config)"),
        "EMSS feeder must start on OnTrackOpen readiness, not after Play callback completion")
require("setError(\"media_play_failed\"" in emss and
        "stopFeederIfInitialized()" in body(emss, "auto playRequest = m_media->Play(", "if (!playRequest)"),
        "EMSS Play callback errors must be reported and interrupt an active feeder")
require("pthread_create(&m_worker, nullptr, workerEntry, this)" in emss,
        "EMSS local test must create its own worker")
require("ml_local_test_feeder_start(&m_feeder, &config)" in emss and
        "ml_local_test_feeder_join(&m_feeder)" in emss,
        "EMSS worker must own feeder start/join")
require("config.video = m_videoPackets.data()" in emss and
        "const auto& audioPackets = m_convertedAudioPackets.empty()" in emss and
        "config.audio = audioPackets.data()" in emss and
        "config.audio_count = audioPackets.size()" in emss and
        "addAudioTrack() && resolveAudioTrackCapability() && prepareAudioRoute()" in " ".join(emss.split()),
        "EMSS feeder must receive the resolved audio route after any required conversion")
require("m_opusPcmDecoder.Decode(" in emss and
        "m_opusDolbyTranscoder.Transcode(" in emss and
        "input.skip_samples, input.discard_padding_samples" in emss and
        "m_opusPreSkipSamples" in emss,
        "EMSS local conversion must preserve Opus pre-skip and packet trim metadata")
require("m_audioPacketSubmitted.store(false)" in emss and
        "!self->m_audioPacketSubmitted.exchange(true)" in emss and
        "packet->keyframe != 0 ||" in emss,
        "the first packet submitted to a newly opened EMSS audio track must be marked as a keyframe for both compressed and converted audio")
require(emss.count("AppendPacketAsync(emssPacket)") == 2,
        "EMSS audio and video must both use AppendPacketAsync")
require("OnSessionIdChanged(SessionId id)" in emss and
        "m_events.session_id(true)" in emss and "m_events.session_id(false)" in emss,
        "EMSS packet submission must use current per-track session IDs")
for callback in ("OnSourceOpen()", "OnSourceClosed()", "OnTrackOpen()",
                 "OnTrackClosed(", "OnAppendError("):
    require(callback in emss, f"EMSS lifecycle callback missing: {callback}")
require("pthread_join(self->m_worker, nullptr)" in emss and
        "!self->m_events.source_is_closed()" in emss,
        "EMSS teardown must wait for worker and source-close notification")
require("m_feeder.result < 0" in emss,
        "EMSS worker must propagate feeder submission failures")
require("m_feeder.submit_result" in emss and
        "m_feeder.submit_stream == ML_LOCAL_TEST_VIDEO" in emss and
        "video_packet_append_failed" in emss and
        "audio_packet_append_failed" in emss,
        "EMSS must report the original AppendPacketAsync result and identify its failing track")
append_error = body(emss, "void setAppendError(", "bool waitFor(")
require("stopFeederIfInitialized()" in append_error,
        "asynchronous EMSS append errors must interrupt pending feeder waits")
for forbidden in ("StartStream(", "StartSessionV2(", "LiStartConnection("):
    require(forbidden not in emss,
            f"EMSS local test must not call {forbidden}")

require("callbacks->capabilities = CAPABILITY_DIRECT_SUBMIT;" in opus_renderer and
        "CAPABILITY_SUPPORTS_ARBITRARY_AUDIO_DURATION" not in opus_renderer and
        "CAPABILITY_SLOW_OPUS_DECODER" not in opus_renderer,
        "ESPlus Opus renderer must retain the 5 ms negotiated packet-duration contract")
require("AudioPacketDuration = 5;" in sdp_generator and
        "AudioPacketDuration = 10;" in sdp_generator,
        "SDP negotiation must document 5 ms default and conditional 10 ms Opus packets")
generator_source = (ROOT / "scripts/generate-local-test-media.py").read_text()
require('"-frame_duration", "5"' in generator_source,
        "Opus fixture must use 5 ms packets like the ESPlus negotiation")
require('#include "../../../common/audio_route_policy.h"' in (ROOT / "wmp/engine/mlclient/local_test_esplus.h").read_text() and
        "ml_audio_resolve_route(&routeRequest, &routeCapabilities" in esplus and
        "routeRequest.requested_output_channels = requested_output_channels" in esplus and
        "ml_audio_playback_mode audio_playback_mode" in esplus and
        "test->audio_route.output_format" in esplus,
        "ESPlus local test must execute the shared route resolver and register its selected output format")
require("packets[i].skip_samples = entry->skip_samples" in esplus and
        "packets[i].discard_padding_samples = entry->discard_padding_samples" in esplus,
        "ESPlus index copying must preserve Opus skip/discard metadata for packet conversion")
require("prepare_audio_route(test)" in esplus and
        "dolby_pcm_decoder_process_with_trim(" in esplus and
        "opus_eac3_transcoder_process_with_trim(" in esplus and
        "audio_direct" not in esplus,
        "ESPlus local test must execute the resolved PCM/E-AC-3/PulseAudio route without substituting DIRECT")
require("dolby_pcm_decoder_has_opus_decoder()" in esplus and
        "dolby_pcm_decoder_has_ac3_decoder()" in esplus and
        "dolby_pcm_decoder_has_eac3_decoder()" in esplus and
        "opus_eac3_transcoder_has_eac3_encoder()" in esplus and
        "pulseaudio_backend_probe()" in esplus and
        "audio_route.runtime_requirements != 0" in esplus,
        "ESPlus must verify software codecs, PulseAudio and firmware track registration before converter setup")
require(esplus.find("register_streams(test)") < esplus.find("prepare_audio_route(test)"),
        "ESPlus must confirm the selected firmware output codec before initializing converters")
require("pthread_create(&g_test.worker, NULL, worker_main, &g_test)" in esplus,
        "ESPlus local test must create its own worker")
require("video_window_priority_enabled" in esplus and
        'dlsym(g_test.api.library, "esplusplayer_set_display")' in esplus and
        'ctx->elm_win_add(NULL, app_name, 1 /* ELM_WIN_BASIC */)' in esplus and
        "ctx->elm_win_prop_focus_skip_set(ctx->window, 1)" in esplus and
        "LOCAL_ESPLUS_DISPLAY_MODE_DST_ROI" in esplus and
        "ctx->evas_object_del(ctx->window)" in esplus and
        "ctx->elm_shutdown()" in esplus,
        "priority-enabled SET local test must use an Elementary overlay with DST_ROI and release its Elementary lifecycle")
require("video_window_priority_enabled" in (ROOT / "wmp/engine/mlclient/local_test_esplus.h").read_text() and
        "video_window_priority_enabled" in (ROOT / "wmp/engine/mlclient/mlengine.h").read_text(),
        "video-window priority must be propagated through both native local-test APIs")
require("feeder_config.video = test->video_packets + feeder_video_start" in esplus and
        "audio_packets_for_feeder(test, &audio_packet_count)" in esplus and
        "feeder_config.audio = audio_packets + feeder_audio_start" in esplus,
        "ESPlus feeder must receive the selected audio route after conversion when required")
for callback in ("callback_ready", "callback_prepared", "callback_error",
                 "callback_conflict"):
    require(callback in esplus, f"ESPlus callback missing: {callback}")
for operation in ("wmp_esplus_adapter_bind(", "wmp_esplus_adapter_open(",
                  "wmp_esplus_adapter_prepare_async(",
                  "wmp_esplus_adapter_start(", "wmp_esplus_adapter_submit("):
    require(operation in esplus, f"ESPlus lifecycle operation missing: {operation}")
require("ml_local_test_feeder_stop(&g_test.feeder)" in esplus and
        "pthread_join(g_test.worker, NULL)" in esplus,
        "ESPlus stop must interrupt feeder and join its worker")
error_handler = body(esplus, "static void set_error(", "static int wait_for(")
require("ml_local_test_feeder_stop(&test->feeder)" in error_handler,
        "asynchronous ESPlus errors must interrupt pending feeder waits")
require("callbacks_inflight" in esplus and
        "while (atomic_load_explicit(&test->callbacks_inflight" in esplus and
        "callback_leave(test)" in esplus,
        "ESPlus teardown must quiesce in-flight callbacks before destroying player state")
teardown = body(esplus, "static void teardown_player(", "static void *worker_main(")
ordered = [
    "ml_local_test_feeder_stop(", "ml_local_test_feeder_join(",
    "ml_local_test_feeder_destroy(", "wmp_esplus_adapter_stop(",
    "wmp_esplus_adapter_close(", "wmp_esplus_adapter_destroy(",
    "wmp_esplus_adapter_unbind(", "wmp_esplus_close(", "cleanup_payloads("
]
positions = [teardown.find(token) for token in ordered]
require(all(p >= 0 for p in positions) and positions == sorted(positions),
        "ESPlus teardown must stop/join feeder before player close and payload release")
for forbidden in ("StartStream(", "StartSessionV2(", "LiStartConnection("):
    require(forbidden not in esplus,
            f"ESPlus local test must not call {forbidden}")

require("timestampOriginUs = std::min(" in emss and
        "for (const auto& packet : m_videoPackets)" in emss and
        "for (const auto& packet : m_audioPackets)" in emss and
        "packet.pts_us -= timestampOriginUs" in emss and
        "packet.dts_us -= timestampOriginUs" in emss,
        "EMSS must derive one origin from every PTS/DTS before normalizing A/V")
import importlib.util
spec = importlib.util.spec_from_file_location(
    "generate_local_test_media", ROOT / "scripts/generate-local-test-media.py")
generator_module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(generator_module)
generator_source = (ROOT / "scripts/generate-local-test-media.py").read_text()
require('"-fps_mode", "passthrough"' in generator_source and
        '"frame_rate_conversion": "none"' in generator_source and
        '"negate"' not in generator_source and
        '"frame_rate": str(frame_rate)' in generator_source,
        "local video fixture must preserve source cadence and colors")
cfr_timestamps = generator_module.cfr_packet_timestamps(3, generator_module.Fraction(10, 1))
require(cfr_timestamps == [(0, 100000), (100000, 100000), (200000, 100000)],
        "10 fps source video packet timestamps must use exact rounded microsecond cadence")
opus_head_dump = (
    "00000000: 4f70 7573 4865 6164 0106 7800 80bb 0000  OpusHead..x.....\n"
    "00000010: 0000 0104 0200 0401 0203 05              ..........."
)
parsed_opus_head = generator_module.parse_ffprobe_hex_dump(opus_head_dump)
require(len(parsed_opus_head) == 27 and parsed_opus_head[-1] == 5,
        "FFprobe OpusHead parser must retain a final one-byte mapping entry")
valid_duration, skipped, discarded = generator_module.packet_valid_duration_us(
    5000, [{"side_data_type": "Skip Samples", "discard_padding": 100}], 48000, "opus-last")
require((valid_duration, skipped, discarded) == (2917, 0, 100),
        "100 Opus end-trim samples must shorten a 5 ms packet")
require(generator_module.packet_valid_duration_us(32000, [], 48000, "eac3") ==
        (32000, 0, 0), "E-AC-3 packet duration must remain unchanged")
require(generator_module.packet_valid_duration_us(
    5000, [{"side_data_type": "Skip Samples", "skip_samples": 10,
            "discard_padding": 100}], 48000, "opus-trim") == (2708, 10, 100),
        "leading skip and trailing discard samples must both shorten presentation duration")
try:
    generator_module.packet_valid_duration_us(
        1000, [{"side_data_type": "Skip Samples", "discard_padding": 100}], 48000, "bad")
except RuntimeError:
    pass
else:
    raise AssertionError("invalid end-trim larger than packet duration must be rejected")
generator = (ROOT / "scripts/generate-local-test-media.py").read_text()
require('entry["discard_padding_samples"] = discard_padding' in generator and
        'entry["skip_samples"] = skip_samples' in generator and
        '"duration_us": duration' in generator and
        '"coded_duration_us": coded_duration' not in generator and
        'entry["side_data"]' not in generator and
        "valid_duration = coded_duration_us -" in generator,
        "generated indexes must preserve packet trim counts without serializing redundant coded-duration or side-data fields")
require("packet->stream == ML_LOCAL_TEST_VIDEO ? packet->dts_us : packet->pts_us" in feeder,
        "feeder must schedule video by DTS and audio by PTS")
require("pthread_create(&feeder->thread, NULL, feeder_thread, feeder)" in feeder,
        "feeder must execute submissions on its own thread")
require("pthread_cond_timedwait(" in feeder and
        "ML_LOCAL_TEST_FEEDER_STOPPING" in feeder,
        "feeder stop must interrupt timestamp waits")
require("pthread_equal(pthread_self(), thread)" in feeder,
        "feeder must reject self-join")

# Callback-driven lifecycle and failure-path coverage. These are deliberately
# source-contract checks: the Samsung EMSS SDK is not part of this repository,
# so they must not be reported as a runtime EMSS mock test.
require("void OnSourceOpen() override" in emss and
        "void OnSourceClosed() override" in emss,
        "EMSS source open/close notifications must be handled")
require("void OnTrackOpen() override" in emss and
        "void OnTrackClosed(Track::CloseReason)" in emss and
        "void OnSessionIdChanged(SessionId id)" in emss,
        "EMSS track lifecycle and session callbacks must be handled")
emss_lifecycle = (ROOT / "wasm/local_test_emss_lifecycle.h").read_text()
require("tracks_accept_packets()" in emss and
        "session_is_ready(false) && session_is_ready(true)" in emss_lifecycle,
        "EMSS setup must wait for both track session IDs before feeding")
require("m_audioTrack.AppendPacketAsync(emssPacket)" in emss and
        "m_videoTrack.AppendPacketAsync(emssPacket)" in emss,
        "both EMSS elementary streams must use asynchronous packet submission")
require("m_videoDescription.width" in emss and
        "m_videoDescription.height" in emss,
        "EMSS video packets must carry parsed source dimensions")
require("m_stopRequested.load() || condition()" in emss,
        "EMSS setup waits must be interruptible by stop")
require("!self->m_events.source_is_closed()" in emss and
        "pthread_join(self->m_worker, nullptr)" in emss,
        "EMSS objects must outlive asynchronous source close and worker completion")
emss_poll = body(emss, "static void poll(void* context)", "void resetObjectsOnMainThread()")
require(emss_poll.find("!self->m_events.source_is_closed()") <
        emss_poll.find("pthread_join(self->m_worker, nullptr)") <
        emss_poll.find("self->resetObjectsOnMainThread()"),
        "EMSS teardown must wait for source close, join worker, then release objects")
require("stopFeederIfInitialized()" in
        body(emss, "void setAppendError(", "bool waitFor("),
        "EMSS asynchronous append failure must stop the feeder")

# ESPlus callback generation, in-flight callback barrier and failure handling.
for token in ("callback_owner(context)", "callback_leave(test)",
              "atomic_load_explicit(&test->stop_requested",
              "set_error(test, \"esplus_native_error\"",
              "set_error(test, \"esplus_resource_conflict\""):
    require(token in esplus, f"ESPlus callback lifecycle missing: {token}")
require("atomic_fetch_add_explicit(&g_test.callbacks_inflight" in esplus and
        "while (atomic_load_explicit(&test->callbacks_inflight" in esplus,
        "ESPlus teardown must quiesce callbacks already in flight")
require("generation != atomic_load_explicit(&g_test.generation" in esplus,
        "ESPlus must reject callbacks from previous test generations")
require("if (atomic_load_explicit(&test->stop_requested" in esplus and
        "return -1;" in body(esplus, "static int submit_packet(", "static void teardown_player("),
        "ESPlus packet submission must abort after stop/error")
require("WMP_ESPLUS_SUBMIT_BACKPRESSURE" in esplus and
        "LOCAL_ESPLUS_BACKPRESSURE_TIMEOUT_MS" in esplus,
        "ESPlus feeder must handle bounded native backpressure")
require("native_packet.pts_ns" in esplus and
        "native_packet.duration_ns" in esplus,
        "ESPlus must preserve packet PTS and duration in its native packet ABI")

# The production EMSS listeners and the mock harness share this event state.
emss_events = (ROOT / "wasm/local_test_emss_lifecycle.h").read_text()
emss_harness = (ROOT / "wasm/tests/local_test_emss_lifecycle_test.cpp").read_text()
require('#include "local_test_emss_lifecycle.h"' in emss and
        "EmssLifecycleEvents<SessionId> m_events" in emss,
        "production EMSS callbacks must use the injectable lifecycle event seam")
for event in ("source_opened", "source_closed", "track_opened",
              "session_changed", "append_error"):
    require(event in emss_events and event in emss_harness,
            f"EMSS mock lifecycle event is not covered: {event}")
require("test_callbacks_racing_close" in emss_harness and
        "test_async_append_error_is_first_error_and_sticky" in emss_harness,
        "EMSS harness must cover callback races and append errors")

# The ESPlus harness includes the production core and drives its real static
# callback/packet/teardown paths with mocked firmware-facing functions.
esplus_harness = (ROOT / "wmp/tests/local_test_esplus_core_harness.c").read_text()
require('#include "../engine/mlclient/local_test_esplus.c"' in esplus_harness,
        "ESPlus core harness must compile the production implementation")
for token in ("submit_packet(&g_test, &audio)", "callback_ready(",
              "callback_prepared(", "callback_error(", "callback_conflict(",
              "teardown_player(&g_test)", "ml_local_esplus_test_stop()"):
    require(token in esplus_harness,
            f"ESPlus production-core lifecycle path is not exercised: {token}")

# Both production engines must consume the single hybrid shared/res asset set.
asset_bridge = (ROOT / "wasm/platform/local_test_assets.js").read_text()
wmp_transport = (ROOT / "wasm/platform/wmp_transport.js").read_text()
host_protocol = (ROOT / "wmp/dotnet-host/HostProtocol.cs").read_text()
engine_api = (ROOT / "wmp/dotnet-host/EngineApi.cs").read_text()
html = (ROOT / "wasm/index.html").read_text()
for asset_name in (
    "LFE-SBR-video.h264", "LFE-SBR-audio.eac3", "LFE-SBR-audio.opus",
    "LFE-SBR-video-index.json", "LFE-SBR-eac3-index.json",
    "LFE-SBR-opus-index.json",
):
    require(asset_name in asset_bridge and asset_name in host_protocol,
            f"shared local-test asset is not wired into both consumers: {asset_name}")
require("getAppSharedURI(null)" in asset_bridge and
        "tizen.filesystem.openFile(path, 'r')" in asset_bridge and
        "readDataNonBlocking" in asset_bridge and
        "readStringNonBlocking" in asset_bridge,
        "EMSS must read binary media and JSON indexes from Tizen shared/res using Tizen 5.0 filesystem APIs")
require("Application.Current.DirectoryInfo.SharedResource" in host_protocol and
        'Path.Combine(sharedResource, "local-test")' in host_protocol and
        "File.ReadAllBytes" in host_protocol,
        "ESPlus must read the selected fixture directly from the service SharedResource directory")
require("ml_engine_local_esplus_test_start" in engine_api and
        "LocalEsplusTestStart" in engine_api and
        "case \"local_test_start\"" in host_protocol and
        "case \"local_test_stop\"" in host_protocol and
        "case \"local_test_status\"" in host_protocol,
        "the WMP bridge must invoke and control the existing native ESPlus local-test worker")
require("local_test_start" in wmp_transport and
        "localTestLifecycleLease" in wmp_transport and
        "startFromPersistedPreferences" in asset_bridge,
        "ESPlus local-test commands must require the explicit WMP lifecycle lease and use saved preferences")
local_test_authorization = body(
    wmp_transport, "function authorizeCommand(command)", "function normalizeWmpCommandError")
require("startSessionPending || startSessionAccepted || sessionAcceptedForRelease" in local_test_authorization and
        "sessionLifecycleActive || startSessionAccepted || sessionAcceptedForRelease" not in local_test_authorization,
        "the local-test lease must own its prepared WMP lifecycle without being mistaken for a streaming session")
wasm_cmake = (ROOT / "CMakeLists.txt").read_text()
require("EXPORTED_FUNCTIONS=['_main','_malloc','_free']" in wasm_cmake,
        "the Emscripten build must export malloc/free for JavaScript-to-WASM fixture transfer")
require('src="platform/local_test_assets.js"' in html,
        "the shared local-test loader must be loaded by the WebApp")
require("res/wgt/static/res/LFE-SBR-" not in asset_bridge,
        "the local-test loader must not use a private duplicate of shared assets")

# The ESPlus local-test shell must be sized to the mapped video destination,
# not the physical Wayland output. Its origin stays at (0,0), and the
# destination rectangle passed to ESPlus retains the mapped x/y and size.
window_setup = body(
    esplus, "static void *create_window_main(", "static void *reveal_window_main(")
window_setup_normalized = " ".join(window_setup.split())
ecore_window_setup = window_setup[window_setup.find("if (!ctx->ecore_wl2_init"):]
ecore_window_setup_normalized = " ".join(ecore_window_setup.split())
require("ctx->window_new(ctx->display, NULL, 0, 0, video_width, video_height)" in ecore_window_setup_normalized and
        "screen_width" not in ecore_window_setup and "screen_height" not in ecore_window_setup,
        "ESPlus local-test Ecore fallback must use the mapped video dimensions at the unchanged origin")
require("elm_win_add(NULL, app_name, 1 /* ELM_WIN_BASIC */)" in window_setup_normalized and
        "esplusplayer_set_display" in window_setup and
        "ctx->elm_win_raise(ctx->window)" in window_setup,
        "priority-enabled SET local test must create and raise an Elementary overlay")
require("video_x, video_y, video_width, video_height" in window_setup and
        "LOCAL_ESPLUS_DISPLAY_MODE_DST_ROI" in window_setup,
        "ESPlus DST_ROI destination coordinates must remain unchanged")
esplus_integration = (ROOT / "wmp/tests/local_test_esplus_engine_integration.c").read_text()
require("assert(x == 640 && y == 360 && width == 640 && height == 360);" in esplus_integration and
        "assert(mock_dst_roi_selected" in esplus_integration and
        "mock_display_roi_count == 1" in esplus_integration,
        "ESPlus integration harness must verify the ROI coordinates and enforce mode-before-ROI ordering")
mode_call = window_setup.find("wmp_esplus_adapter_set_display_mode")
roi_capability = window_setup.find("wmp_esplus_adapter_has_display_roi")
roi_call = window_setup.find("wmp_esplus_adapter_set_display_roi")
require(mode_call >= 0 and roi_capability > mode_call and roi_call > roi_capability,
        "ESPlus local-test must select DST_ROI before configuring its destination ROI")
esplus_adapter = (ROOT / "wmp/service/src/wmp_esplus_adapter.c").read_text()
roi_adapter = body(
    esplus_adapter, "wmp_esplus_adapter_set_display_roi(",
    "int wmp_esplus_adapter_has_playing_time(")
require("raw_status == 0" in roi_adapter and "raw_status < 0" in roi_adapter and
        "wmp_esplus_normalize_lifecycle_result" not in roi_adapter,
        "ESPlus display ROI must use its zero-success native return convention independently of SET/ADD stream ABI")
initial_window_setup = body(
    esplus_player,
    'static void *win_create_main(void *arg)',
    'static void *win_destroy_main(void *arg)')
sync_check = initial_window_setup.find("if (ecore_wl2_display_sync)")
size_check = initial_window_setup.find("if (ecore_wl2_display_screen_size_get)")
require(sync_check >= 0 and size_check >= 0 and sync_check < size_check,
        "initial Wayland display sync must be checked independently of screen-size query availability")
fake_ecore = (ROOT / "wmp/tests/local_test_esplus_fake_ecore.c").read_text()
require("assert(x == 0 && y == 0);" in fake_ecore and
        "assert(width == 640 && height == 360);" in fake_ecore,
        "fake Ecore must verify the video-sized local-test window")

# Playback state 2 is the hand-off point for the first video packet, not engine readiness.
require("m_state.compare_exchange_strong(expectedState, kRunning)" in emss and
        "m_videoTrack.AppendPacketAsync(emssPacket)" in emss and
        emss.find("m_state.compare_exchange_strong(expectedState, kRunning)") <
        emss.find("bool closeSource()"),
        "EMSS must publish RUNNING from the video packet submission path")
emss_feeder_start = body(emss, "if (ok && !m_stopRequested.load()) {", "const bool closed = closeSource();")
require("compare_exchange_strong(expectedState, kRunning)" not in emss_feeder_start,
        "EMSS must not publish RUNNING merely because the feeder thread was started")
esplus_submit = body(esplus, "static int submit_packet(", "static void teardown_player(")
require("packet->stream == ML_LOCAL_TEST_VIDEO && test->started" in esplus_submit and
        "atomic_compare_exchange_strong_explicit" in esplus_submit,
        "ESPlus must publish RUNNING only after the first video packet is submitted")
esplus_worker = body(esplus, "static void *worker_main(", "typedef struct {\n    size_t offset;")
require("compare_exchange_strong_explicit" not in esplus_worker,
        "ESPlus must not publish RUNNING merely because the feeder thread was started")

local_dialog = (ROOT / "wasm/platform/local_audio_test_dialog.js").read_text()
html = (ROOT / "wasm/index.html").read_text()
style = (ROOT / "wasm/static/css/style.css").read_text()
platform_index = (ROOT / "wasm/platform/index.js").read_text()
require("if (result && result.state === 2) setSpinner(false);" in local_dialog and
        "result && result.state === 1 ? 50 : 250" in local_dialog and
        "setBusy(false); stopButton.disabled = false; codecButton.disabled = true;" in local_dialog,
        "the local-test spinner must remain visible after engine initialization until native playback begins")
require("localAudioTestSpinnerOverlay" in local_dialog and
        "if (spinnerOverlay) spinnerOverlay.hidden = !visible;" in local_dialog and
        "background: rgba(0, 0, 0, 0.5)" in style,
        "the spinner and 50-percent black overlay must share one visibility state")
require(html.find('id="localAudioTestAudioWarning"') < html.find('id="localAudioTestError"') and
        'class="material-symbols-outlined" aria-hidden="true">error' in html,
        "the PCM warning must appear below the track selector and before technical errors with a round warning icon")
require("function getTvAudioOutputMode()" in platform_index and
        "getTvAudioOutputMode() || t('Unknown')" in platform_index and
        "global.getTvAudioOutputMode()" in local_dialog,
        "About and the local sound test must share the same TV output-mode query")
locales = ROOT / "wasm/static/locales"
warning_key = "The TV audio output is set to PCM, which may prevent surround sound. Check the TV's advanced sound settings and select Automatic or Unprocessed. Unprocessed is available only when using an HDMI eARC output."
require(warning_key in html, "the warning markup must use the exact localized message key")
for locale in ("en-US", "de-DE", "es-ES", "fr-FR", "it-IT", "pt-BR", "ru-RU"):
    import json
    data = json.loads((locales / (locale + ".json")).read_text())
    require(bool(data.get(warning_key)), f"PCM warning translation is missing for {locale}")

print("Local EMSS/ESPlus source-contract checks passed.")
