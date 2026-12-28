'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const root = path.join(__dirname, '..');

function read(relativePath) {
  return fs.readFileSync(path.join(root, relativePath), 'utf8');
}

const main = read('wasm/main.cpp');
const audio = read('wasm/auddec.cpp');
const dolbyProcessor = read('wasm/opus_dolby_transcode_processor.cpp');
const pcmProcessor = read('wasm/opus_pcm_transcode_processor.cpp');
const dolbyTranscoder = read('wasm/opus_dolby_transcoder.cpp');
const pcmDecoder = read('wasm/dolby_decoder.cpp');
const player = read('wasm/wasmplayer.cpp');
const buildEngineScript = read('wmp/engine/mlclient/build-engine-so.sh');

assert.match(main, /emscripten_async_call\(SurroundUpmixRequestTimeout, timeout, 2000\)/,
  'the two-second timeout must run independently of the audio worker');
assert.match(main, /g_SurroundUpmixRequestToken\.compare_exchange_strong/,
  'completion must be guarded by a unique operation token');
assert.match(main, /g_SurroundUpmixRequestMutex/,
  'request completion and rollback must be serialized against retries');
assert.match(main, /g_SurroundUpmixCallbackId\.store\(-1/,
  'the request slot must be released after its response is published');
assert.doesNotMatch(buildEngineScript, /ml_engine_get_audio_transcode_buffer_utilization_percent/,
  'the ABI check must not require the removed standalone transcode metric getter');
assert.doesNotMatch(buildEngineScript, /ml_engine_get_surround_upmix_status/,
  'the ABI check must not require the removed backend status getter');

assert.doesNotMatch(audio, /completionToken\s*=|AudDecCompleteSurroundUpmixRequestForPacket/,
  'the EMSS upmix request must not be attached to an Opus input packet');
assert.match(dolbyProcessor, /Transcode\([\s\S]*?&upmixStateApplied\)/,
  'the E-AC-3 processor must obtain the transcoder effective-application result');
assert.match(pcmProcessor, /Decode\([\s\S]*?&upmixApplied,\s*&upmixStateApplied\)/,
  'the PCM processor must obtain separate filter-applied and request-state results');
assert.match(dolbyProcessor, /upmixRequestAccepted && upmixStateApplied/,
  'E-AC-3 success must require an accepted request and effective filter output');
assert.match(pcmProcessor, /upmixRequestAccepted && upmixStateApplied/,
  'PCM request completion must require the requested enabled/disabled state to traverse a packet');
assert.match(dolbyTranscoder, /!upmixFailed && staging\.upmixSamples > 0/,
  'E-AC-3 activation must be confirmed only after filtered samples reach staging');
assert.match(dolbyTranscoder, /m_UpmixRequestedEnabled/,
  'requested enable state must remain distinct from the transcoder fallback state');
assert.match(dolbyTranscoder, /upmixDesiredEnabled[\s\S]*?upmixRequested && !upmixFailed/,
  'a bypass fallback must never be reported as successful activation');
assert.match(audio, /GetAudioTrackIdentity\(sessionId, generation\)/,
  'the backend request must obtain the active EMSS track identity through the public instance API');
assert.match(player, /GetAudioTrackIdentity\([\s\S]*?AcquireDelivery\(\)[\s\S]*?lease\.SessionId\(\)[\s\S]*?lease\.Generation\(\)/,
  'the public identity API must derive the session and generation from a valid delivery lease');
assert.ok(dolbyProcessor.includes('input.generation > requestGeneration'),
  'E-AC-3 requests must be invalidated when a newer track generation arrives');
assert.ok(pcmProcessor.includes('input.generation > requestGeneration'),
  'PCM requests must be invalidated when a newer track generation arrives');
assert.ok(player.includes('AudDecCompleteSurroundUpmixRequest(false)'),
  'track invalidation and refresh must reject in-flight upmix operations');
assert.match(pcmDecoder, /\*upmixApplied = upmixEnabled && manualUpmixProcessed/,
  'PCM filter-applied telemetry must be true only when the filter emits samples');
assert.match(pcmDecoder, /\*upmixStateApplied = upmixEnabled[\s\S]*?samplesPerChannel > 0/,
  'PCM disable requests must be confirmed by a decoded bypass packet without claiming upmix');

console.log('PASS: session-scoped Surround Upmix request and timeout wiring');
