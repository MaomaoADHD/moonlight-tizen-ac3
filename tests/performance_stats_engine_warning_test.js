'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const root = path.join(__dirname, '..');
const messages = fs.readFileSync(path.join(root, 'wasm/platform/messages.js'), 'utf8');
const css = fs.readFileSync(path.join(root, 'wasm/static/css/style.css'), 'utf8');

function extractFunction(name) {
  const signature = 'function ' + name + '(';
  const start = messages.indexOf(signature);
  assert.ok(start >= 0, 'function must exist: ' + name);
  const opening = messages.indexOf('{', start);
  let depth = 0;
  for (let index = opening; index < messages.length; index++) {
    if (messages[index] === '{') depth++;
    else if (messages[index] === '}') {
      depth--;
      if (depth === 0) return messages.slice(start, index + 1);
    }
  }
  throw new Error('unterminated function: ' + name);
}

const presentationSource = extractFunction('renderTvAudioCompatibilityPresentation');
const cpuSource = extractFunction('updatePerformanceStatsTvCpu');

assert.match(messages,
  /engineValue\.appendChild\(engineCpuText\);[\s\S]*engineValue\.appendChild\(engineWarningSeparator\);[\s\S]*engineValue\.appendChild\(engineWarning\);/,
  'CPU text and warning must occupy independent sibling nodes in the engine value');
assert.match(css,
  /\.performance-stats-tv-audio-warning\s*\{[^}]*color:\s*#d99b32/i,
  'the incompatibility warning must retain its amber text color');

function runCase(wrong, cpuAvailable) {
  const elements = {
    engineCpuText: {nodeValue: ''},
    tvAudioWarning: {style: {display: 'none'}},
    tvAudioWarningSeparator: {style: {display: 'none'}}
  };
  const windowObject = {
    tvAudioCompatibilityState: wrong ? 'WRONG' : 'OK',
    tvAudioCompatibilityChannelCount: 6,
    _performanceStatsTvCpuRequestId: 0
  };
  const context = {
    window: windowObject,
    performanceStatsOverlayElements: elements,
    document: {querySelectorAll: function() { return []; }},
    Array: Array,
    Number: Number,
    Math: Math,
    isFinite: isFinite,
    tizen: cpuAvailable ? {
      systeminfo: {
        getPropertyValue: function(property, success) {
          assert.strictEqual(property, 'CPU');
          success({load: 0.42});
        }
      }
    } : undefined
  };
  vm.createContext(context);
  vm.runInContext(presentationSource + '\n' + cpuSource, context);
  context.renderTvAudioCompatibilityPresentation();
  context.updatePerformanceStatsTvCpu();

  assert.strictEqual(elements.tvAudioWarning.style.display,
    wrong ? 'inline-flex' : 'none');
  assert.strictEqual(elements.tvAudioWarningSeparator.style.display,
    wrong ? 'inline-flex' : 'none');
  assert.strictEqual(elements.engineCpuText.nodeValue,
    cpuAvailable ? ' [CPU: 42%]' : '');
}

runCase(true, true);   // warning and CPU simultaneously
runCase(true, false);  // warning without CPU
runCase(false, true);  // CPU without warning
runCase(false, false); // neither indicator

console.log('PASS: TV CPU indicator and amber audio warning are independent.');
