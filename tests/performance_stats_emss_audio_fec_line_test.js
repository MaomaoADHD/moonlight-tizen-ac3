'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const root = path.join(__dirname, '..');
const cpp = fs.readFileSync(path.join(root, 'wasm/wasmplayer.cpp'), 'utf8');
const messages = fs.readFileSync(path.join(root, 'wasm/platform/messages.js'), 'utf8');

// C++ must receive a single escaped newline (\n), not a literal backslash-n
// sequence (\\n), so Audio FEC remains a separate overlay source line.
assert.match(cpp,
  /append\("Audio bitrate: %\.0f kbps\\n", audioBitrate\);/,
  'the measured audio bitrate line must end with a newline');
assert.match(cpp,
  /append\("Audio bitrate: - kbps\\n"\);/,
  'the fallback audio bitrate line must end with a newline');
assert.doesNotMatch(cpp,
  /append\("Audio bitrate: %\.0f kbps\\\\n", audioBitrate\);/,
  'the measured bitrate must not append a literal backslash-n');
assert.doesNotMatch(cpp,
  /append\("Audio bitrate: - kbps\\\\n"\);/,
  'the fallback bitrate must not append a literal backslash-n');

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

const context = {};
vm.createContext(context);
vm.runInContext(extractFunction('getPerformanceStatsRowId'), context);

const emittedLines = [
  'Audio bitrate: 1200 kbps',
  'Audio FEC: 3 recovered · 1 failed · 0 out-of-order'
];
assert.deepStrictEqual(
  emittedLines.map(line => context.getPerformanceStatsRowId(line)),
  ['audioBitrate', 'audioFec'],
  'Audio bitrate and Audio FEC must be parsed as independent overlay rows');

console.log('PASS: EMSS audio bitrate newline preserves the independent Audio FEC overlay row.');
