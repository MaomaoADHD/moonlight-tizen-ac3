'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');

const platform = fs.readFileSync(
  path.join(__dirname, '../wasm/platform/index.js'),
  'utf8'
);
const scanner = fs.readFileSync(
  path.join(__dirname, '../wasm/static/js/mdns-browser/main.js'),
  'utf8'
);

const certCallback = platform.indexOf('function loadHTTPCertsCb()');
const hostsRead = platform.indexOf("getData('hosts', function(previousValue)", certCallback);
const hostsRestore = platform.indexOf('function restoreSavedHosts(previousValue)', hostsRead);
assert.notStrictEqual(hostsRead, -1, 'Saved-host loading must exist');
assert.notStrictEqual(hostsRestore, -1, 'Saved-host restoration must exist');

const readinessGate = platform.slice(hostsRead, hostsRestore);
assert.match(
  readinessGate,
  /startupHttpReadyPromise\.then\(function\(\)\s*\{\s*restoreSavedHosts\(previousValue\);/,
  'Normal saved-host restoration must wait for certificate and HTTP initialization'
);

const discoveryStart = platform.indexOf('function runInitialHostDiscovery(hasConfiguredHosts)');
const discoveryEnd = platform.indexOf('\nfunction classifyBackendStartupError', discoveryStart);
const startup = platform.slice(discoveryStart, discoveryEnd);
const scanIndex = startup.indexOf('return startSubnetScanner(knownHostIPs, true)');
const refreshIndex = startup.indexOf('host.pollServer(function()');
const pollingIndex = startup.indexOf('return startPollingHosts(undefined, true)');
assert(scanIndex !== -1, 'Initial subnet discovery must be present');
assert.match(
  scanner,
  /if \(trackDiscoveryResults && pendingDiscoveryChecks\.length > 0\)[\s\S]*?Promise\.all\(pendingDiscoveryChecks\)/,
  'The subnet scan must await every asynchronous host-registration handshake'
);
assert(refreshIndex > scanIndex, 'Initial host refresh must follow discovery');
assert(pollingIndex > refreshIndex, 'Recurring polling must start after the initial host refresh');

assert.match(
  startup,
  /if \(!hasConfiguredHosts\)[\s\S]*?discoveryEnabled = true;/,
  'Discovery must be forced when no hosts are configured'
);
assert.match(
  platform,
  /function startPollingHosts\(excludedHost, initialStatusAlreadyVerified\)[\s\S]*?beginBackgroundPollingOfHost\(host, initialStatusAlreadyVerified === true\)/,
  'Recurring polling must reuse the completed initial status check'
);
assert.match(
  platform,
  /function beginBackgroundPollingOfHost\(host, initialStatusAlreadyVerified\)[\s\S]*?if \(!isInitialHostStartupComplete && initialStatusAlreadyVerified !== true\) return Promise\.resolve\(\);/,
  'Direct polling callers must also be blocked during initial startup'
);
assert.match(
  startup,
  /isInitialHostStartupComplete = true;[\s\S]*?return startPollingHosts\(undefined, true\);/,
  'The global polling gate must open only after discovery and initial refresh'
);
assert.match(
  scanner,
  /if \(initialHostStartupInProgress !== true\)\s*\{\s*beginBackgroundPollingOfHost\(returnedDiscoveredHost, true\);/,
  'Hosts found during startup must not start recurring polling before the final startup phase'
);

console.log('Initial host startup ordering regression test passed.');
