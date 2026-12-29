'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const path = require('node:path');

const source = fs.readFileSync(
  path.join(__dirname, '../wasm/platform/index.js'),
  'utf8'
);
const start = source.indexOf('function extractReleaseNotes(releaseNotes) {');
const end = source.indexOf('// Format the update timestamp into a readable string as', start);
assert.notStrictEqual(start, -1, 'Release-notes extraction function must exist');
assert.notStrictEqual(end, -1, 'Release-notes extraction function must have a stable end marker');

const extractReleaseNotes = vm.runInNewContext(
  source.slice(start, end) + '\nextractReleaseNotes'
);

const highlights = [
  '## 🔥 Highlights',
  '',
  '- **Improved audio:** Better playback.',
  '- More reliable streaming.',
  '',
  '## Download the installer',
  '',
  'Installer information must not be shown.',
  '| Platform | Download |',
  '|---|---|',
  '',
  '<details>',
  '<summary>Changelog details</summary>',
  'Technical changes must not be shown.',
  '</details>'
].join('\n');

assert.equal(
  extractReleaseNotes(highlights),
  '- **Improved audio:** Better playback.\n- More reliable streaming.',
  'Keep Highlights and discard the installer section and everything after it'
);

assert.equal(
  extractReleaseNotes('## Highlights\n\nSummary only.'),
  'Summary only.',
  'Keep all available content when the installer section is absent'
);

assert.equal(
  extractReleaseNotes('## Highlights\n\nSummary.\n## download the installer   \nHidden.'),
  'Summary.',
  'Match the installer heading case-insensitively and tolerate trailing whitespace'
);

assert.equal(
  extractReleaseNotes('## Highlights\n\n## Download the installer\nHidden.'),
  null,
  'Return null when no public summary remains'
);

assert.equal(extractReleaseNotes(null), null, 'Handle missing release notes');

console.log('Release-notes parser regression tests passed.');
