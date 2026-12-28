'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const source = fs.readFileSync(path.join(__dirname, '../wasm/platform/index.js'), 'utf8');
const menuStart = source.indexOf('function streamMenuDialog() {');
const menuEnd = source.indexOf('\nfunction createStreamMenuDialog(', menuStart);
assert.ok(menuStart >= 0 && menuEnd > menuStart, 'the stream menu entry point must remain present');
assert.ok(!/getSurroundUpmixStatus|sendMessage|ESPlusPlayerTransport/.test(source.slice(menuStart, menuEnd)),
  'opening the stream menu must consume the cached status without querying either backend');
const handlerStart = source.indexOf('function resetSurroundUpmixFailureState() {');
const stopStart = source.indexOf('\nfunction requestManualStreamStop()', handlerStart);
assert.ok(handlerStart >= 0 && stopStart > handlerStart,
  'the surround-upmix UI handlers must remain present');

const upmixFunctions = source.slice(handlerStart, stopStart);
const buttonState = {disabled: false, ariaDisabled: null, label: ''};
const snackbars = [];
const messageCalls = [];
const requests = [];

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((res, rej) => { resolve = res; reject = rej; });
  return {promise, resolve, reject};
}

const context = {
  surroundUpmixFailed: false,
  surroundUpmixRequestPending: false,
  surroundUpmixRequestGeneration: 0,
  surroundUpmixLastStatus: 3,
  surroundUpmixStatusInitialized: true,
  surroundUpmixFailureReason: null,
  surroundUpmixFailureDiagnostic: null,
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
    if (name === 'getSurroundUpmixStatus') return Promise.resolve(3);
    if (name === 'setSurroundUpmixEnabled') {
      const request = deferred();
      requests.push(request);
      return request.promise;
    }
    return Promise.reject(new Error('Unexpected message: ' + name));
  },
  isPerformanceStatsOverlayVisible: function() { return false; },
  togglePerformanceStatsOverlay: function() {},
  console: {error: function() {}},
  $: function(selector) {
    assert.strictEqual(selector, '#streamMenuToggleSurroundUpmix');
    return {
      length: 1,
      prop: function(name, value) { buttonState[name] = value; return this; },
      attr: function(name, value) {
        if (name === 'aria-disabled') buttonState.ariaDisabled = value;
        else buttonState[name] = value;
        return this;
      },
      find: function() {
        return {text: function(value) { buttonState.label = value; }};
      }
    };
  },
  Promise: Promise,
  Number: Number
};

vm.createContext(context);
vm.runInContext(upmixFunctions, context, {filename: 'wasm/platform/index.js'});

function findUpmixOption(status, requestedAudioConfig) {
  const group = context.getStreamMenuOptions(status, requestedAudioConfig)
    .filter(item => item.group === 'upmix')[0];
  return group && group.option;
}

async function run() {
  context.window._activeStreamingEngine = 'WEBAUDIO';
  assert.strictEqual(findUpmixOption(3, '51Surround'), undefined,
    'Web Audio must not expose an unsupported upmix control');

  context.window._activeStreamingEngine = 'EMSS';
  let option = findUpmixOption(3, '51Surround');
  assert.ok(option && !option.disabled,
    'EMSS exposes an available multichannel upmix control');

  const failedAttempt = option.action();
  assert.strictEqual(context.surroundUpmixRequestPending, true,
    'the request guard is set synchronously when the user activates the control');
  assert.strictEqual(buttonState.disabled, true,
    'the open menu button is disabled before backend processing begins');
  assert.strictEqual(buttonState.ariaDisabled, 'true',
    'the disabled state is exposed to assistive technology');

  await Promise.resolve();
  assert.strictEqual(requests.length, 1,
    'one backend request is dispatched for the first activation');
  const duplicate = context.setSurroundUpmixEnabled(false);
  await assert.rejects(duplicate, /already pending/,
    'a second request is rejected while the first is in flight');
  assert.strictEqual(requests.length, 1,
    'duplicate requests are not sent to the backend');

  requests[0].reject(new Error('simulated backend rejection'));
  await failedAttempt;
  assert.strictEqual(context.surroundUpmixRequestPending, false,
    'a negative response clears the pending state');
  assert.strictEqual(buttonState.disabled, false,
    'a negative response re-enables the menu button for retry');
  assert.strictEqual(buttonState.ariaDisabled, 'false');

  option = findUpmixOption(3, '51Surround');
  const retry = option.action();
  assert.strictEqual(context.surroundUpmixRequestPending, true,
    'the same control can start a fresh request after rejection');
  await Promise.resolve();
  assert.strictEqual(requests.length, 2);
  requests[1].resolve(true);
  await retry;
  assert.strictEqual(context.surroundUpmixRequestPending, false);
  assert.strictEqual(buttonState.disabled, false);
  assert.strictEqual(buttonState.label, 'Disable surround upmix',
    'successful activation updates the visible menu state');

  const disableOption = findUpmixOption(7, '51Surround');
  assert.strictEqual(disableOption.text, 'Disable surround upmix');
  const disableRequest = disableOption.action();
  await Promise.resolve();
  assert.strictEqual(requests.length, 3,
    'deactivation is also handled as one asynchronous request');
  requests[2].resolve(true);
  await disableRequest;
  assert.strictEqual(buttonState.label, 'Enable surround upmix');

  const passthroughOption = findUpmixOption(1, '51Surround');
  assert.ok(passthroughOption && passthroughOption.disabled,
    'EMSS passthrough keeps the visible control disabled');
  assert.strictEqual(findUpmixOption(0, '51Surround'), undefined,
    'the control is hidden when the host sends fewer than six channels');

  context.surroundUpmixFailed = true;
  context.handleSurroundUpmixFailure(4);
  assert.strictEqual(buttonState.disabled, true,
    'a terminal session failure keeps the control disabled');
  assert.strictEqual(buttonState.ariaDisabled, 'true');
  assert.deepStrictEqual(snackbars, [
    'Surround upmix failed', 'Audio upmix enabled', 'Audio upmix disabled',
    'Surround upmix failed (4)'
  ]);

  context.handleSurroundUpmixStatus(3);
  assert.strictEqual(context.surroundUpmixLastStatus, 3,
    'backend status events replace the complete cached snapshot');
  assert.strictEqual(context.surroundUpmixStatusInitialized, true);
  context.handleSurroundUpmixStatus(1);
  assert.strictEqual(context.surroundUpmixLastStatus, 1,
    'availability loss is published without a menu-open query');
  assert.strictEqual(buttonState.disabled, true,
    'the cached UI disables the control when the backend withdraws availability');
  context.handleSurroundUpmixStatus(11);
  assert.strictEqual(context.surroundUpmixRequestPending, true,
    'pending state is consumed from backend snapshots');
  context.handleSurroundUpmixStatus(3);
  assert.strictEqual(context.surroundUpmixRequestPending, false,
    'completion snapshots clear the pending state');

  context.resetSurroundUpmixFailureState();
  assert.strictEqual(context.surroundUpmixFailed, false);
  assert.strictEqual(context.surroundUpmixStatusInitialized, false,
    'a new session invalidates the previous session snapshot');

  // A completion from an old stream must not clear a newer stream's pending
  // request or display a stale success notification.
  context.window._activeStreamingEngine = 'EMSS';
  context.surroundUpmixLastStatus = 3;
  const staleAction = findUpmixOption(3, '51Surround').action();
  await Promise.resolve();
  const staleIndex = requests.length - 1;
  context.resetSurroundUpmixFailureState();
  context.surroundUpmixLastStatus = 3;
  const currentRequest = context.setSurroundUpmixEnabled(true);
  await Promise.resolve();
  const currentIndex = requests.length - 1;
  assert.ok(currentIndex > staleIndex);
  requests[staleIndex].resolve(true);
  await staleAction;
  assert.strictEqual(context.surroundUpmixRequestPending, true,
    'a stale response cannot clear the current session request');
  requests[currentIndex].resolve(true);
  await currentRequest;
  assert.strictEqual(context.surroundUpmixRequestPending, false);

  // The pending-request UI contract is scoped to WASM/EMSS. Native WMP keeps
  // its existing transport-owned request lifecycle.
  context.window._activeStreamingEngine = 'ESPLUSPLAYER';
  const nativeResponse = deferred();
  context.window.ESPlusPlayerTransport = {
    setSurroundUpmixEnabled: function() { return nativeResponse.promise; }
  };
  const nativeRequest = context.setSurroundUpmixEnabled(true);
  assert.strictEqual(context.surroundUpmixRequestPending, false,
    'the EMSS request guard must not alter the native WMP lifecycle');
  nativeResponse.resolve({status: 'ok', payload: {status: 7}});
  await nativeRequest;

  context.window._activeStreamingEngine = 'EMSS';
  const status = await context.getSurroundUpmixStatus();
  assert.strictEqual(status, 3,
    'EMSS status remains available through the WASM message bridge');

  console.log('PASS: asynchronous Surround Upmix pending guard, rejection retry and menu state');
}

run().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
