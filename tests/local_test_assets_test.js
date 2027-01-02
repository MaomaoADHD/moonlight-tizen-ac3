#!/usr/bin/env node
'use strict';

const assert = require('assert');
const fs = require('fs');
const vm = require('vm');

const dialogHtml = fs.readFileSync('wasm/index.html', 'utf8');
const dialogScript = fs.readFileSync('wasm/platform/local_audio_test_dialog.js', 'utf8');
const dialogTitle = dialogHtml.indexOf('id="localAudioTestDialog"');
const warningPosition = dialogHtml.indexOf('id="localAudioTestAudioWarning"');
const errorPosition = dialogHtml.indexOf('id="localAudioTestError"');
const videoPosition = dialogHtml.indexOf('id="localAudioTestVideoSlot"');
const instructionsPosition = dialogHtml.indexOf('class="local-audio-test-instructions"');
const codecPosition = dialogHtml.indexOf('class="local-audio-test-track"');

const instructionText = "Select the audio format you want to test, then press Play to play it using your current Moonlight settings. Listen to check whether sound is reproduced through all the speakers connected to your TV. If some speakers are silent, adjust your audio settings and repeat the test until you get the correct surround sound output through your soundbar or other external audio device.";
assert.ok(dialogHtml.includes('data-i18n="' + instructionText + '">' + instructionText + '</p>'),
  'Sound-test instructions must explain format selection, Play, current settings and surround verification');
const localeFiles = ['en-US', 'de-DE', 'es-ES', 'fr-FR', 'it-IT', 'pt-BR', 'ru-RU'];
localeFiles.forEach(function(locale) {
  const messages = JSON.parse(fs.readFileSync('wasm/static/locales/' + locale + '.json', 'utf8'));
  assert.ok(messages[instructionText], 'Sound-test instructions must be translated in ' + locale);
});
const instructionCss = fs.readFileSync('wasm/static/css/style.css', 'utf8');
assert.ok(/\.local-audio-test-instructions\s*\{[^}]*font-size:\s*1\.45rem;/.test(instructionCss),
  'Sound-test instructions must use the slightly larger font size');
assert.ok(/\.local-audio-test-dialog\s*>\s*\.mdl-dialog__content\s*\{[^}]*padding-top:\s*5px;/.test(instructionCss),
  'Sound-test content must reduce the title-to-content spacing by at least 15px');
assert.ok(/\.local-audio-test-instructions\s*\{[^}]*width:\s*640px;[^}]*max-width:\s*100%;[^}]*text-align:\s*left;/.test(instructionCss),
  'Sound-test instructions must match the video width, remain responsive and align naturally to the left');

assert.ok(dialogTitle < warningPosition && warningPosition < errorPosition &&
  errorPosition < videoPosition && videoPosition < instructionsPosition &&
  instructionsPosition < codecPosition,
  'Sound-test warning and error messages must appear between the title and video, before instructions and codec selector');
assert.match(dialogScript, /var rect = videoSlot\.getBoundingClientRect\(\);/,
  'The native video presentation must use the video slot position after the message layout has been applied');

const remoteControllerSource = fs.readFileSync('wasm/platform/remote_controller.js', 'utf8');
const streamIndexSource = fs.readFileSync('wasm/platform/index.js', 'utf8');
const streamMessagesSource = fs.readFileSync('wasm/platform/messages.js', 'utf8');
assert.ok(remoteControllerSource.includes('if (window._streamTransitionHiddenForSession === true) {'),
  'media keys may enter the streaming menu only inside the transition-bounded active interval');
assert.ok(!/if\s*\(isInGame\s*===\s*true\)/.test(remoteControllerSource),
  'game-session state must not gate special remote-control actions');
assert.strictEqual((remoteControllerSource.match(/window\._streamTransitionHiddenForSession === true/g) || []).length, 3,
  'native key forwarding, media-menu access, and manual stream stop must share the transition-bounded control interval');
assert.ok(streamIndexSource.includes('window._streamTransitionHiddenForSession = false;') &&
  /hideStreamTransitionBackground\(function\(\)\s*\{[\s\S]{0,400}window\._streamTransitionHiddenForSession = true;/.test(streamIndexSource),
  'the controls become active only after the startup transition has fully disappeared');
assert.ok(streamMessagesSource.includes('window._streamTransitionHiddenForSession = false;') &&
  /var streamTransitionWasHiddenAtTermination = window\._streamTransitionHiddenForSession === true;[\s\S]{0,260}window\._streamTransitionHiddenForSession = false;/.test(streamMessagesSource),
  'the controls become inactive as soon as stream termination starts');

// WMP owns physical keyboard events; the remote-controller path must only
// translate Samsung remote events whose KeyboardEvent.code is absent/unknown.
const forwardedRemoteKeys = [];
const remoteControllerContext = {
  tvKey: {
    KEY_UP: 38, KEY_DOWN: 40, KEY_LEFT: 37, KEY_RIGHT: 39,
    KEY_ENTER: 13, KEY_REMOTE_ENTER: 32, KEY_RETURN: 10009
  },
  window: {
    _streamTransitionHiddenForSession: true,
    _activeStreamingEngine: 'ESPLUSPLAYER',
    ESPlusPlayerTransport: {
      sendKey: function(key, action, modifiers) {
        forwardedRemoteKeys.push([key, action, modifiers]);
      }
    }
  },
  isDialogOpen: false,
  console: {warn: function() {}}
};
vm.runInNewContext(remoteControllerSource, remoteControllerContext);
[ [32, 'Space'], [13, 'Enter'], [37, 'ArrowLeft'] ].forEach(function(input) {
  remoteControllerContext.remoteControllerHandler({
    keyCode: input[0],
    code: input[1],
    preventDefault: function() {}
  });
});
assert.deepStrictEqual(forwardedRemoteKeys, [],
  'physical Space, Enter and arrow keys must not be reinterpreted as Samsung remote keys by WMP');
remoteControllerContext.remoteControllerHandler({
  keyCode: 32,
  code: 'Unidentified',
  preventDefault: function() {}
});
assert.deepStrictEqual(forwardedRemoteKeys, [[13, 3, 0], [13, 4, 0]],
  'Samsung remote Enter must still be forwarded when the browser does not identify a physical key');

const videoData = Uint8Array.from([1, 2, 3, 4]);
const eac3Data = Uint8Array.from([5, 6, 7]);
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
  '/package/shared/res/local-test/LFE-SBR-audio.eac3': eac3Data,
  '/package/shared/res/local-test/LFE-SBR-audio.opus': opusData,
  '/package/shared/res/local-test/LFE-SBR-video-index.json': index('h264', videoData, false),
  '/package/shared/res/local-test/LFE-SBR-eac3-index.json': index('eac3', eac3Data, true),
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
  getCachedSurroundUpmixEnabled: function() { return true; },
  setTimeout: function(callback) { callback(); return 1; },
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

  const ac3 = await windowObject.MoonlightLocalAudioTest.load('E-AC-3');
  assert.strictEqual(ac3.audioCodec, 1);
  assert.deepStrictEqual(Array.from(ac3.audioData), Array.from(eac3Data));

  const openedBeforeEsplusStart = opened.length;
  windowObject.configSummarySnapshot = {
    streamingEngine: 'ESPLUSPLAYER',
    audioPlaybackMode: 'WMP_DIRECT',
    audioConfig: '51Surround',
    dolbyEnabled: true,
    dolbyChannelLayout: 'Back',
    legacyMode: true, gameMode: true, audioSync: true, videoSync: false,
    videoWindowPriority: true
  };
  const presentation = {
    x: 640, y: 360, width: 640, height: 360,
    viewportWidth: 1920, viewportHeight: 1080
  };
  await windowObject.MoonlightLocalAudioTest.startFromPersistedPreferences('E-AC-3', presentation);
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
  assert.strictEqual(startCall.start.surroundUpmixEnabled, true,
    'ESPlus local test must receive the JavaScript cached upmix state');
  assert.ok(!Object.prototype.hasOwnProperty.call(startCall.start, 'opticalOutputEnabled'));
  assert.ok(!Object.prototype.hasOwnProperty.call(startCall.start, 'dolbyPassthroughEnabled'));
  assert.strictEqual(startCall.start.dolbyChannelLayout, 'Back');
  assert.strictEqual(startCall.start.legacyModeEnabled, true);
  assert.strictEqual(startCall.start.videoSyncEnabled, false);
  assert.strictEqual(startCall.start.videoWindowPriority, true,
    'the persisted video-window priority setting must reach the ESPlus local-test service');
  assert.strictEqual(startCall.start.videoX, 640);
  assert.strictEqual(startCall.start.videoY, 360);
  assert.strictEqual(startCall.start.videoWidth, 640);
  assert.strictEqual(startCall.start.videoHeight, 360);
  assert.strictEqual(startCall.start.viewportWidth, 1920);
  assert.strictEqual(startCall.start.viewportHeight, 1080);
  transportState = 4;
  const terminalEsplusState = await windowObject.MoonlightLocalAudioTest.state();
  assert.strictEqual(terminalEsplusState.state, 4);
  assert.strictEqual(terminalEsplusState.engine, 'ESPLUSPLAYER',
    'natural completion must retain the WMP lease until explicit teardown');
  statusPollCount = 0;
  const esplusStopResult = await windowObject.MoonlightLocalAudioTest.stop();
  assert.strictEqual(esplusStopResult.state, 4,
    'ESPlus stop must preserve the terminal status after releasing its lease');
  assert.ok(transportCalls.includes('stop'));
  assert.ok(transportCalls.includes('end'));
  assert.ok(statusPollCount >= 3,
    'ESPlus stop must wait for the native worker to reach a terminal state');
  const endCallIndex = transportCalls.lastIndexOf('end');
  const finalStatusIndex = transportCalls.map(call => typeof call === 'object' && call.status === 4).lastIndexOf(true);
  assert.ok(finalStatusIndex !== -1 && finalStatusIndex < endCallIndex,
    'the WMP lifecycle lease must be released only after terminal worker status');

  function makeDialogElement(id) {
    const classes = new Set();
    return {
      id: id, disabled: false, hidden: false, textContent: '', onclick: null,
      listeners: {}, attributes: {},
      classList: {
        add: function(name) { classes.add(name); },
        remove: function(name) { classes.delete(name); },
        contains: function(name) { return classes.has(name); }
      },
      addEventListener: function(name, callback) { this.listeners[name] = callback; },
      setAttribute: function(name, value) { this.attributes[name] = value; },
      getAttribute: function(name) { return this.attributes[name] || null; },
      click: function() {
        if (typeof this.onclick === 'function') this.onclick();
        if (typeof this.listeners.click === 'function') this.listeners.click();
      }
    };
  }
  const dialogIds = [
    'localAudioTestBtn', 'localAudioTestDialog', 'localAudioTestOverlay',
    'selectLocalAudioTestCodec', 'localAudioTestInfo', 'localAudioTestInfoPanel',
    'localAudioTestPlay', 'localAudioTestStop',
    'localAudioTestClose', 'localAudioTestSpinner', 'localAudioTestSpinnerOverlay',
    'localAudioTestAudioWarning', 'localAudioTestError'
  ];
  const dialogElements = {};
  dialogIds.forEach(function(id) { dialogElements[id] = makeDialogElement(id); });
  dialogElements.selectLocalAudioTestCodec.setAttribute('data-value', 'E-AC-3');
  const dialogMenuItems = [
    makeDialogElement('ac3-option'),
    makeDialogElement('opus-option')
  ];
  dialogMenuItems[0].setAttribute('data-value', 'E-AC-3');
  dialogMenuItems[0].textContent = 'Dolby Digital (5.1)';
  dialogMenuItems[1].setAttribute('data-value', 'Opus');
  dialogMenuItems[1].textContent = 'Opus (5.1)';
  const dialogMenuContainer = {
    classList: {
      add: function(name) { dialogMenuContainer[name] = true; },
      contains: function(name) { return dialogMenuContainer[name] === true; }
    },
    parentNode: null
  };
  const dialogMenu = {parentNode: dialogMenuContainer};
  const dialogListeners = {};
  const dialogFocusCalls = [];
  const dialogAudioLifecycle = [];
  let capturedNavigationView = null;
  let dialogPlaybackState = 1;
  let dialogMonitorCallback = null;
  const dialogWindow = {
    isInGame: false, isDialogOpen: false,
    document: {
      getElementById: function(id) {
        if (id === 'localAudioTestVideoSlot') return {
          getBoundingClientRect: function() { return {left: 640, top: 360, width: 640, height: 360}; }
        };
        return dialogElements[id] || null;
      },
      documentElement: {clientWidth: 1920, clientHeight: 1080},
      querySelector: function(selector) {
        return selector === '.localAudioTestCodecMenu' ? dialogMenu : null;
      },
      querySelectorAll: function(selector) {
        return selector === '.localAudioTestCodecMenu .mdl-menu__item' ? dialogMenuItems : [];
      }
    },
    addEventListener: function(name, callback) { dialogListeners[name] = callback; },
    setTimeout: function(callback) { dialogMonitorCallback = callback; return 1; }, clearTimeout: function() {},
    fadeInUiElement: function() {},
    fadeOutUiElement: function(element, callback) { if (callback) callback(); },
    showUiDialog: function() {}, closeUiDialog: function() {},
    jQuery: function(element) { return element; },
    focusElement: function(id) { dialogFocusCalls.push(id); },
    mark: function() {}, unmark: function() {},
    t: function(key) { return key; },
    navigationSoundPreferenceEnabled: true,
    closeNavigationAudioEngine: function() { dialogAudioLifecycle.push('close'); return Promise.resolve(true); },
    setNavigationSoundEnabled: function(enabled) { dialogAudioLifecycle.push('restore:' + enabled); return Promise.resolve(true); },
    MoonlightLocalAudioTest: {
      startFromPersistedPreferences: function() { dialogAudioLifecycle.push('start'); return Promise.resolve({}); },
      state: function() { return Promise.resolve({state: dialogPlaybackState, error: ''}); },
      stop: function() { dialogAudioLifecycle.push('stop'); dialogPlaybackState = 0; return Promise.resolve({stopping: false}); }
    },
    Navigation: {
      push: function(view) { capturedNavigationView = view; view.enter(); },
      pop: function() {}, switch: function() {}
    }
  };
  vm.runInNewContext(fs.readFileSync('wasm/platform/local_audio_test_dialog.js', 'utf8'), {
    window: dialogWindow,
    Navigation: dialogWindow.Navigation,
    Promise: Promise,
    Date: Date
  });
  dialogListeners.load();
  dialogElements.localAudioTestBtn.click();
  assert.ok(capturedNavigationView, 'dialog open must register its navigation view');
  const nav = capturedNavigationView;
  assert.strictEqual(nav.view.current(), 'localAudioTestPlay',
    'the dialog must focus Play by default');
  assert.strictEqual(dialogFocusCalls[dialogFocusCalls.length - 1], 'localAudioTestPlay',
    'the initial remote focus must be placed on Play');
  assert.strictEqual(dialogWindow.MoonlightLocalAudioTestDialog.isOpen(), true,
    'the local dialog must expose its own open state to media-key handling');
  assert.strictEqual(dialogWindow.MoonlightLocalAudioTestDialog.play, dialogElements.localAudioTestPlay.onclick,
    'the remote media key must invoke the same action as the Play button');
  assert.strictEqual(dialogElements.localAudioTestSpinner.hidden, true,
    'the video spinner must be hidden when the dialog opens');
  nav.up();
  assert.strictEqual(nav.view.current(), 'selectLocalAudioTestCodec',
    'Up from Play must return to the codec selector');
  nav.down();
  assert.strictEqual(nav.view.current(), 'localAudioTestInfo',
    'Down from the selector must enter the action row on Info');
  nav.right();
  assert.strictEqual(nav.view.current(), 'localAudioTestPlay',
    'Right from Info must focus Play');
  nav.right();
  assert.strictEqual(nav.view.current(), 'localAudioTestClose',
    'Right at the end of the action row must not wrap');
  nav.left();
  assert.strictEqual(nav.view.current(), 'localAudioTestPlay');
  nav.up();
  assert.strictEqual(nav.view.current(), 'selectLocalAudioTestCodec');
  dialogElements.localAudioTestStop.disabled = false;
  nav.down();
  assert.strictEqual(nav.view.current(), 'localAudioTestInfo');
  nav.right();
  assert.strictEqual(nav.view.current(), 'localAudioTestPlay');
  nav.right();
  assert.strictEqual(nav.view.current(), 'localAudioTestStop',
    'Stop must join horizontal navigation when enabled');
  nav.right();
  assert.strictEqual(nav.view.current(), 'localAudioTestClose');
  nav.left();
  assert.strictEqual(nav.view.current(), 'localAudioTestStop');

  dialogElements.localAudioTestPlay.click();
  assert.strictEqual(dialogElements.localAudioTestSpinner.hidden, false,
    'the centered spinner must appear while the local engine starts');
  await Promise.resolve();
  await Promise.resolve();
  await Promise.resolve();
  await Promise.resolve();
  await Promise.resolve();
  assert.deepStrictEqual(dialogAudioLifecycle, ['close', 'start'],
    'the navigation audio context must be fully closed before the local playback backend starts');
  assert.strictEqual(dialogElements.localAudioTestSpinner.hidden, false,
    'the spinner must remain visible after engine initialization while native playback is still starting');
  assert.strictEqual(dialogElements.localAudioTestSpinnerOverlay.hidden, false,
    'the dark overlay must remain visible together with the spinner');
  for (let wait = 0; wait < 50 && typeof dialogMonitorCallback !== 'function'; wait++) {
    await Promise.resolve();
  }
  assert.strictEqual(typeof dialogMonitorCallback, 'function',
    'the dialog must continue polling the native playback state after engine initialization');
  dialogPlaybackState = 2;
  dialogMonitorCallback();
  await Promise.resolve();
  assert.strictEqual(dialogElements.localAudioTestSpinner.hidden, true,
    'the spinner must disappear after the first video packet is accepted by the native renderer');
  assert.strictEqual(dialogElements.localAudioTestSpinnerOverlay.hidden, true,
    'the dark overlay must disappear together with the spinner');

  dialogElements.localAudioTestStop.click();
  for (let wait = 0; wait < 50 && dialogAudioLifecycle.indexOf('restore:true') < 0; wait++) {
    await Promise.resolve();
  }
  assert.deepStrictEqual(dialogAudioLifecycle, ['close', 'start', 'stop', 'restore:true'],
    'stopping playback must restore the navigation audio context exactly once');
  dialogElements.localAudioTestClose.click();
  assert.deepStrictEqual(dialogAudioLifecycle, ['close', 'start', 'stop', 'restore:true'],
    'closing the dialog after Stop must not recreate an already restored audio context');

  const dialogCss = fs.readFileSync('wasm/static/css/style.css', 'utf8');
  assert.ok(dialogCss.includes('.mdl-layout__header .mdl-button--icon'),
    'all header icon buttons must use the same flex centering rule');
  assert.ok(dialogCss.includes('.navigation-button-icons') &&
    /\.navigation-button-icons\s*\{[^}]*margin:\s*0;/.test(dialogCss),
    'header icons must not inherit asymmetric margins');
  assert.ok(!/#settingsBtn\s+\.navigation-button-icons|#supportBtn\s+\.navigation-button-icons/.test(dialogCss),
    'header centering must not depend on per-button overrides');
  assert.ok(/\.local-audio-test-dialog\s*>\s*\.mdl-dialog__actions\s*\{[^}]*flex-direction:\s*row;/.test(dialogCss),
    'action buttons must follow DOM order so left/right navigation matches their visual positions');
  assert.ok(/\.local-audio-test-dialog\s*>\s*\.mdl-dialog__actions\s*>\s*button\.mdl-button--icon\s*\{[^}]*margin:\s*0 12px;/.test(dialogCss),
    'action buttons must have equal horizontal margins without flex gap');
  assert.ok(/\.local-audio-test-error\s*\{[^}]*border:\s*1px solid #d32f2f;/.test(dialogCss),
    'local sound test errors must be displayed with a visible red border');
  assert.ok(dialogCss.includes('.local-audio-test-spinner[hidden]'),
    'the spinner must be hidden outside startup');
  assert.ok(dialogCss.includes('@keyframes local-audio-test-spin'),
    'the local video spinner must animate without relying on unsupported flex gap');
  const dialogHtml = fs.readFileSync('wasm/index.html', 'utf8');
  assert.ok(dialogHtml.includes('poster="static/res/local-audio-test-poster.png"'),
    'the first processed video frame must be the dialog poster');
  assert.ok(!dialogHtml.includes('id="localAudioTestStatus"'),
    'the dialog must not render textual playback status');
  assert.ok(dialogHtml.includes('id="localAudioTestSpinner"'),
    'the spinner must be inside the video slot');
  assert.ok(dialogHtml.includes('id="localAudioTestSpinnerOverlay"'),
    'the black overlay must be inside the video slot behind the spinner');
  assert.ok(dialogHtml.includes('id="localAudioTestAudioWarning"'),
    'the PCM warning must be part of the local test dialog');

  assert.ok(dialogCss.includes('#selectLocalAudioTestCodec:hover:not(.hovered):not(:focus)'),
    'the selector must not stay highlighted from pointer hover alone');
  assert.ok(dialogCss.includes('.local-audio-test-menu-container.is-visible .mdl-menu__item:focus'),
    'menu-item focus styling must be scoped to the visible local codec menu');

  console.log('Shared local-test assets, engine bridge, dialog navigation and focus tests passed.');
}

main().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
