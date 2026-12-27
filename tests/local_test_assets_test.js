#!/usr/bin/env node
'use strict';

const assert = require('assert');
const fs = require('fs');
const vm = require('vm');

const videoData = Uint8Array.from([1, 2, 3, 4]);
const ac3Data = Uint8Array.from([5, 6, 7]);
const opusData = Uint8Array.from([8, 9, 10, 11]);
function index(codec, data, audio) {
  return JSON.stringify({
    codec: codec,
    time_unit: 'microseconds',
    media_size: data.length,
    packet_count: 1,
    channels: audio ? 6 : undefined,
    sample_rate: audio ? 48000 : undefined,
    packets: [{pos: 0, size: data.length, pts_us: 0, dts_us: 0, duration_us: 5000, flags: 'K__'}]
  });
}
const files = {
  '/package/shared/res/local-test/LFE-SBR-video.h264': videoData,
  '/package/shared/res/local-test/LFE-SBR-audio.ac3': ac3Data,
  '/package/shared/res/local-test/LFE-SBR-audio.opus': opusData,
  '/package/shared/res/local-test/LFE-SBR-video-index.json': index('h264', videoData, false),
  '/package/shared/res/local-test/LFE-SBR-ac3-index.json': index('ac3', ac3Data, true),
  '/package/shared/res/local-test/LFE-SBR-opus-index.json': index('opus', opusData, true)
};
const opened = [];
const tizen = {
  application: {
    getAppSharedURI: function(id) {
      assert.strictEqual(id, null);
      return 'file:///package/shared/';
    }
  },
  filesystem: {
    openFile: function(path, mode) {
      assert.strictEqual(mode, 'r');
      opened.push(path);
      if (!(path in files)) throw new Error('missing fixture path ' + path);
      return {
        readDataNonBlocking: function(success) {
          success(new Uint8Array(files[path]));
        },
        readStringNonBlocking: function(success) {
          success(files[path]);
        },
        close: function() {}
      };
    }
  }
};

let heapTop = 16;
let emssState = 0;
let emssStartArgs = null;
const moduleApi = {
  HEAPU8: new Uint8Array(32768),
  _malloc: function(size) {
    const ptr = heapTop;
    heapTop += size;
    return ptr;
  },
  _free: function() {},
  _ml_local_emss_test_start: function() {
    const args = Array.prototype.slice.call(arguments);
    emssStartArgs = args;
    emssState = 2;
    return 0;
  },
  _ml_local_emss_test_stop: function() { emssState = 3; },
  _ml_local_emss_test_state: function() { return emssState; },
  _ml_local_emss_test_get_error: function(pointer, capacity) {
    moduleApi.HEAPU8[pointer] = 0;
    return 0;
  }
};
const transportCalls = [];
let transportState = 2;
let statusPollCount = 0;
const lease = {id: 42};
const transport = {
  beginLocalTest: function() {
    transportCalls.push('begin');
    return Promise.resolve({lease: lease});
  },
  startLocalTest: function(payload) {
    transportCalls.push({start: payload});
    return Promise.resolve({accepted: true, state: 1});
  },
  stopLocalTest: function() {
    transportCalls.push('stop');
    transportState = 3;
    statusPollCount = 0;
    return Promise.resolve({status: 'ok', payload: {stopping: true}});
  },
  endLocalTest: function(value) {
    assert.strictEqual(value, lease);
    transportCalls.push('end');
    return Promise.resolve({released: true});
  },
  localTestStatus: function() {
    statusPollCount++;
    if (transportState === 3 && statusPollCount >= 3) transportState = 4;
    transportCalls.push({status: transportState});
    return Promise.resolve({status: 'ok', payload: {state: transportState, error: ''}});
  }
};
const windowObject = {
  tizen: tizen,
  Module: moduleApi,
  ESPlusPlayerTransport: transport,
  configSummarySnapshot: {
    streamingEngine: 'EMSS', audioBackend: 'EMSS',
    audioPlaybackMode: 'EMSS_OPUS_HARDWARE',
    audioConfig: '51Surround', dolbyChannelLayout: 'Normal',
    dolbyEnabled: false, audioSync: true, videoSync: true
  }
};
const context = {
  window: windowObject,
  Uint8Array: Uint8Array,
  TextEncoder: TextEncoder,
  TextDecoder: TextDecoder,
  Promise: Promise,
  JSON: JSON,
  Error: Error,
  decodeURI: decodeURI
};
vm.runInNewContext(fs.readFileSync('wasm/platform/local_test_assets.js', 'utf8'), context);

async function main() {
  const opus = await windowObject.MoonlightLocalAudioTest.load('Opus');
  assert.strictEqual(opus.audioCodec, 2);
  assert.deepStrictEqual(Array.from(opus.videoData), Array.from(videoData));
  assert.deepStrictEqual(Array.from(opus.audioData), Array.from(opusData));
  assert.ok(opened.includes('/package/shared/res/local-test/LFE-SBR-opus-index.json'));
  assert.ok(!opened.some(path => path.indexOf('/res/wgt/') !== -1));

  await windowObject.MoonlightLocalAudioTest.startFromPersistedPreferences('Opus');
  assert.ok(emssStartArgs);
  assert.strictEqual(emssStartArgs[6], 2, 'selected Opus codec must reach EMSS');
  assert.strictEqual(emssStartArgs[7], 0, 'persisted EMSS backend must be retained');
  assert.strictEqual(emssStartArgs[8], 6);
  assert.strictEqual(emssStartArgs[9], 6);
  const heap = moduleApi.HEAPU8;
  function readCString(pointer) {
    let end = pointer;
    while (heap[end] !== 0) end++;
    return new TextDecoder().decode(heap.slice(pointer, end));
  }
  assert.strictEqual(readCString(emssStartArgs[10]), 'Normal',
    'Dolby layout must remain the persisted value');
  assert.strictEqual(readCString(emssStartArgs[11]), 'EMSS_OPUS_HARDWARE');
  assert.strictEqual(emssStartArgs[12], 0);
  assert.deepStrictEqual(Array.from(heap.slice(emssStartArgs[0], emssStartArgs[0] + videoData.length)),
    Array.from(videoData));
  assert.deepStrictEqual(Array.from(heap.slice(emssStartArgs[3], emssStartArgs[3] + opusData.length)),
    Array.from(opusData));
  assert.strictEqual((await windowObject.MoonlightLocalAudioTest.state()).state, 2);
  await windowObject.MoonlightLocalAudioTest.stop();
  assert.strictEqual((await windowObject.MoonlightLocalAudioTest.state()).state, 3);
  emssState = 4;
  assert.strictEqual((await windowObject.MoonlightLocalAudioTest.state()).state, 4);

  const ac3 = await windowObject.MoonlightLocalAudioTest.load('AC-3');
  assert.strictEqual(ac3.audioCodec, 1);
  assert.deepStrictEqual(Array.from(ac3.audioData), Array.from(ac3Data));

  const openedBeforeEsplusStart = opened.length;
  windowObject.configSummarySnapshot = {
    streamingEngine: 'ESPLUSPLAYER',
    audioPlaybackMode: 'WMP_DIRECT',
    audioConfig: '51Surround',
    dolbyEnabled: true,
    dolbyChannelLayout: 'Back',
    legacyMode: true, gameMode: true, audioSync: true, videoSync: false
  };
  const presentation = {
    x: 720, y: 360, width: 480, height: 360,
    viewportWidth: 1920, viewportHeight: 1080
  };
  await windowObject.MoonlightLocalAudioTest.startFromPersistedPreferences('AC-3', presentation);
  const esplusState = await windowObject.MoonlightLocalAudioTest.state();
  assert.strictEqual(esplusState.engine, 'ESPLUSPLAYER');
  assert.strictEqual(esplusState.state, 2, 'ESPlus response payload must be normalized for UI polling');
  assert.strictEqual(opened.length, openedBeforeEsplusStart,
    'ESPlus must read shared assets in its native service, not copy them through the WebApp');
  const startCall = transportCalls.filter(call => typeof call === 'object' && call.start)[0];
  assert.ok(startCall);
  assert.strictEqual(startCall.start.audioCodec, 1);
  assert.strictEqual(startCall.start.audioPlaybackMode, 'WMP_DIRECT');
  assert.strictEqual(startCall.start.dolbyEnabled, true);
  assert.ok(!Object.prototype.hasOwnProperty.call(startCall.start, 'opticalOutputEnabled'));
  assert.ok(!Object.prototype.hasOwnProperty.call(startCall.start, 'dolbyPassthroughEnabled'));
  assert.strictEqual(startCall.start.dolbyChannelLayout, 'Back');
  assert.strictEqual(startCall.start.legacyModeEnabled, true);
  assert.strictEqual(startCall.start.videoSyncEnabled, false);
  assert.strictEqual(startCall.start.videoX, 720);
  assert.strictEqual(startCall.start.videoY, 360);
  assert.strictEqual(startCall.start.videoWidth, 480);
  assert.strictEqual(startCall.start.videoHeight, 360);
  assert.strictEqual(startCall.start.viewportWidth, 1920);
  assert.strictEqual(startCall.start.viewportHeight, 1080);
  transportState = 4;
  const terminalEsplusState = await windowObject.MoonlightLocalAudioTest.state();
  assert.strictEqual(terminalEsplusState.state, 4);
  assert.strictEqual(terminalEsplusState.engine, 'ESPLUSPLAYER',
    'natural completion must retain the WMP lease until explicit teardown');
  statusPollCount = 0;
  await windowObject.MoonlightLocalAudioTest.stop();
  assert.ok(transportCalls.includes('stop'));
  assert.ok(transportCalls.includes('end'));
  assert.ok(statusPollCount >= 3,
    'ESPlus stop must wait for the native worker to reach a terminal state');
  const endCallIndex = transportCalls.lastIndexOf('end');
  const finalStatusIndex = transportCalls.map(call => typeof call === 'object' && call.status === 4).lastIndexOf(true);
  assert.ok(finalStatusIndex !== -1 && finalStatusIndex < endCallIndex,
    'the WMP lifecycle lease must be released only after terminal worker status');

  console.log('Shared local-test asset loader and EMSS/ESPlus bridge tests passed.');
}

main().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
