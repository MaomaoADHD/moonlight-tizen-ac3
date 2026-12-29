'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const platformSource = fs.readFileSync(
  path.join(__dirname, '../wasm/platform/index.js'),
  'utf8'
);
const manifest = fs.readFileSync(
  path.join(__dirname, '../res/config.xml'),
  'utf8'
);

const applicationIdMatch = manifest.match(/<tizen:application\\b[^>]*\\bid="([^"]+)"/);
assert.ok(applicationIdMatch, 'Tizen application ID must be declared in res/config.xml');

const handoffIdMatch = platformSource.match(
  /const MOONLIGHT_APPLICATION_ID = '([^']+)';/
);
assert.ok(handoffIdMatch, 'TV-Store handoff must declare Moonlight application ID');

assert.equal(
  handoffIdMatch[1],
  applicationIdMatch[1],
  'TV-Store must receive the application ID declared in the Tizen manifest'
);

assert.match(
  platformSource,
  /new tizen\\.ApplicationControlData\\('app', \\[MOONLIGHT_APPLICATION_ID\\]\\)/,
  'TV-Store AppControl must pass the canonical Moonlight application ID'
);

console.log('TV-Store handoff regression tests passed.');
