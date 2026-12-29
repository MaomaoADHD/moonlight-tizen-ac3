'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const source = fs.readFileSync(path.join(__dirname, '../wasm/platform/index.js'), 'utf8');
const menuStart = source.indexOf('function streamMenuDialog() {');
const menuEnd = source.indexOf('\nfunction createStreamMenuDialog(', menuStart);
assert.ok(menuStart >= 0 && menuEnd > menuStart);
assert.ok(!/getSurroundUpmixStatus|sendMessage|ESPlusPlayerTransport/.test(source.slice(menuStart, menuEnd)),
  'opening the menu must never query either backend');
assert.ok(!source.includes('getSurroundUpmixStatus'),
  'JavaScript must not expose or call a backend status getter');

const handlerStart = source.indexOf('function resetSurroundUpmixSessionState() {');
const stopStart = source.indexOf('\nfunction requestManualStreamStop()', handlerStart);
assert.ok(handlerStart >= 0 && stopStart > handlerStart);
const handlers = source.slice(handlerStart, stopStart);

const button = {disabled: false, ariaDisabled: null, label: ''};
const snackbars = [];
const messageCalls = [];
const emssRequests = [];
function deferred() {
  let resolve, reject;
  const promise = new Promise((res, rej) => { resolve = res; reject = rej; });
  return {promise, resolve, reject};
}

const context = {
  surroundUpmixRequestPending: false,
  surroundUpmixRequestGeneration: 0,
  surroundUpmixLastStatus: 0,
  performanceStatsCollectionRequested: false,
  window: {
    _activeStreamingEngine: 'EMSS',
    MoonlightPlatformProbe: {getApplicationBackend: function() { return 'WASM'; }}
  },
  isNativeApplicationBackendRequired: function() { return false; },
  t: function(key) { return key; },
  snackbarLog: function(message) { snackbars.push(message); },
  sendKeysMenuOption: function(id, label) { return {id, text: label, action: function() {}}; },
  sendMessage: function(name, args) {
    messageCalls.push({name, args});
    if (name !== 'setSurroundUpmixEnabled')
      return Promise.reject(new Error('Unexpected backend message: ' + name));
    const request = deferred();
    emssRequests.push(request);
    return request.promise;
  },
  isPerformanceStatsOverlayVisible: function() { return false; },
  togglePerformanceStatsOverlay: function() {},
  console: {error: function() {}},
  $: function(selector) {
    assert.strictEqual(selector, '#streamMenuToggleSurroundUpmix');
    return {
      length: 1,
      prop: function(name, value) { button[name] = value; return this; },
      attr: function(name, value) {
        if (name === 'aria-disabled') button.ariaDisabled = value;
        else button[name] = value;
        return this;
      },
      find: function() { return {text: function(value) { button.label = value; }}; }
    };
  },
  Promise
};
vm.createContext(context);
vm.runInContext(handlers, context, {filename: 'wasm/platform/index.js'});

function upmixOption(audioConfig) {
  return context.getStreamMenuOptions(context.surroundUpmixLastStatus, audioConfig)
    .filter(item => item.group === 'upmix')[0]?.option;
}

async function run() {
  assert.strictEqual(upmixOption('51Surround'), undefined,
    'the control is hidden until the backend confirms a multichannel input');
  context.window.updateCachedSurroundUpmixStatus(1);
  let option = upmixOption('Stereo');
  assert.ok(option && option.disabled,
    'six or more input channels expose the control, but it stays disabled without FFmpeg');
  const unavailableAction = option.action();
  await unavailableAction;
  assert.strictEqual(messageCalls.length, 0,
    'an unavailable control must not dispatch a backend request');
  context.window.updateCachedSurroundUpmixStatus(3);
  option = upmixOption('51Surround');
  assert.ok(option && !option.disabled,
    'the control becomes enabled only after FFmpeg conversion availability is reported');

  context.window._activeStreamingEngine = 'WEBAUDIO';
  assert.strictEqual(upmixOption('51Surround'), undefined,
    'Web Audio must not expose an unsupported upmix control');

  context.window._activeStreamingEngine = 'EMSS';
  option = upmixOption('51Surround');

  const failedRequest = option.action();
  assert.strictEqual(context.surroundUpmixRequestPending, true,
    'JavaScript marks the request pending synchronously');
  assert.strictEqual(button.disabled, true,
    'the button is disabled before backend processing begins');
  assert.strictEqual(button.ariaDisabled, 'true');
  assert.strictEqual(upmixOption('51Surround').disabled, true,
    'reopening the menu during a request shows a disabled button');
  await Promise.resolve();
  assert.strictEqual(emssRequests.length, 1);
  assert.deepStrictEqual(messageCalls.map(call => call.name), ['setSurroundUpmixEnabled'],
    'the only backend message is the explicit user request');

  emssRequests[0].reject(new Error('simulated backend rejection'));
  await failedRequest;
  assert.strictEqual(context.surroundUpmixRequestPending, false);
  assert.strictEqual(context.surroundUpmixLastStatus & 4, 0,
    'a failed request leaves the previous confirmed state unchanged');
  assert.strictEqual(button.disabled, false);

  option = upmixOption('51Surround');
  const enableRequest = option.action();
  await Promise.resolve();
  assert.strictEqual(emssRequests.length, 2);
  emssRequests[1].resolve('applied');
  await enableRequest;
  assert.strictEqual(context.surroundUpmixLastStatus & 4, 4,
    'only the asynchronous success response changes the cached enabled state');
  assert.strictEqual(button.label, 'Disable surround upmix');

  const disableRequest = upmixOption('51Surround').action();
  await Promise.resolve();
  emssRequests[2].resolve('applied');
  await disableRequest;
  assert.strictEqual(context.surroundUpmixLastStatus & 4, 0);
  assert.strictEqual(button.label, 'Enable surround upmix');

  // A late response from a previous session must not overwrite the new session cache.
  const staleRequest = upmixOption('51Surround').action();
  await Promise.resolve();
  const staleIndex = emssRequests.length - 1;
  context.resetSurroundUpmixSessionState();
  assert.strictEqual(upmixOption('51Surround'), undefined,
    'a new session starts with no cached multichannel availability');
  context.window.updateCachedSurroundUpmixStatus(3);
  const currentRequest = context.setSurroundUpmixEnabled(true);
  await Promise.resolve();
  const currentIndex = emssRequests.length - 1;
  assert.ok(currentIndex > staleIndex);
  emssRequests[staleIndex].resolve('applied');
  await staleRequest;
  assert.strictEqual(context.surroundUpmixRequestPending, true);
  emssRequests[currentIndex].resolve('applied');
  await currentRequest;
  assert.strictEqual(context.surroundUpmixLastStatus & 4, 4);
  assert.strictEqual(context.surroundUpmixRequestPending, false);

  // WMP follows exactly the same JavaScript pending/cache contract.
  context.window._activeStreamingEngine = 'ESPLUSPLAYER';
  context.window.updateCachedSurroundUpmixStatus(3);
  const nativeResponse = deferred();
  context.window.ESPlusPlayerTransport = {
    setSurroundUpmixEnabled: function(enabled) {
      assert.strictEqual(enabled, false);
      return nativeResponse.promise;
    }
  };
  const nativeRequest = context.setSurroundUpmixEnabled(false);
  assert.strictEqual(context.surroundUpmixRequestPending, true,
    'WMP is also pending immediately after the user request');
  assert.strictEqual(button.disabled, true);
  nativeResponse.resolve({status: 'ok', payload: {enabled: false}});
  await nativeRequest;
  assert.strictEqual(context.surroundUpmixLastStatus & 4, 0,
    'WMP completion updates the same cached state from its single response');

  console.log('PASS: request-only upmix state, asynchronous result cache, pending menu lock and zero menu queries');
}

run().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
