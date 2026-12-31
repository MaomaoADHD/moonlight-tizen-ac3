'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const source = fs.readFileSync(path.join(__dirname, '../wasm/platform/tv_audio_diagnostics_transport.js'), 'utf8');

function create(options) {
  options = options || {};
  let listener = null;
  let nextTimerId = 0;
  const timers = [];
  const debugEntries = [];
  const sentMessages = [];
  const localPort = {
    addMessagePortListener: function(callback) { listener = callback; return 7; },
    removeMessagePortListener: function() {},
    close: function() {}
  };
  const remotePort = {
    isTrusted:true,
    sendMessage:function(items) {
      sentMessages.push(items);
      if (options.sendError) throw new Error('simulated send failure');
      if (options.response) {
        const request = {};
        items.forEach(function(item) { request[item.key] = item.value; });
        listener([
          {key:'protocol',value:'moonlight-tv-audio-diagnostics/1'},
          {key:'type',value:'response'},
          {key:'id',value:request.id},
          {key:'status',value:options.responseStatus || 'ok'},
          {key:'payload',value:options.responsePayload === undefined ? '{}' : options.responsePayload}
        ]);
      }
    }
  };
  const windowObject = {
    console:{debug:function() { debugEntries.push(Array.prototype.slice.call(arguments)); }},
    setTimeout:function(callback, delay) {
      const timer = {id:++nextTimerId,callback:callback,delay:delay,active:true};
      timers.push(timer);
      return timer.id;
    },
    clearTimeout:function(id) {
      timers.forEach(function(timer) { if (timer.id === id) timer.active = false; });
    },
    tizen:{
      application:{
        launch:function(appId, success, failure) {
          if (options.launchError) failure(new Error('simulated launch failure'));
          else if (options.launchSuccess) success();
        }
      },
      messageport:{
        requestTrustedLocalMessagePort:function() {
          if (options.localPortError) throw new Error('simulated local port failure');
          return localPort;
        },
        requestTrustedRemoteMessagePort:function() {
          if (options.remotePortError) throw new Error('simulated remote port failure');
          return remotePort;
        }
      }
    }
  };
  const context = {window:windowObject,DEBUG_MODE:options.debug === true,Promise:Promise,Array:Array,Error:Error,String:String,Object:Object};
  vm.createContext(context);
  vm.runInContext(source, context, {filename:'tv_audio_diagnostics_transport.js'});
  return {
    transport:windowObject.MoonlightTvAudioDiagnosticsTransport,
    debugEntries:debugEntries,
    sentMessages:sentMessages,
    runDelay:function(delay) {
      const timer = timers.find(function(item) { return item.active && item.delay === delay; });
      assert.ok(timer,'expected active timer with delay ' + delay);
      timer.active = false;
      timer.callback();
    },
    activeTimers:function(delay) {
      return timers.filter(function(item) { return item.active && (delay === undefined || item.delay === delay); }).length;
    }
  };
}
function events(instance) {
  return instance.debugEntries.map(function(entry) { return entry[1]; });
}
async function rejected(promise) {
  let error = null;
  try { await promise; } catch (caught) { error = caught; }
  assert.ok(error,'expected promise rejection');
  return error;
}

(async function() {
  let r = create({debug:true});
  const launchPending = r.transport.getTvAudioDiagnostics(6);
  assert.ok(events(r).indexOf('application launch requested') !== -1);
  r.runDelay(5000);
  await rejected(launchPending);
  assert.ok(events(r).indexOf('application launch timed out') !== -1);

  r = create({debug:true,launchError:true});
  await rejected(r.transport.getTvAudioDiagnostics(6));
  assert.ok(events(r).indexOf('application launch callback reported an error') !== -1);

  r = create({debug:true,launchSuccess:true,remotePortError:true});
  const portPending = r.transport.getTvAudioDiagnostics(6);
  for (let i=0;i<39;i++) r.runDelay(100);
  await rejected(portPending);
  assert.ok(events(r).indexOf('service port publication timed out') !== -1);

  r = create({debug:true,launchSuccess:true,sendError:true});
  await rejected(r.transport.getTvAudioDiagnostics(6));
  assert.ok(events(r).indexOf('sending service request failed') !== -1);

  r = create({debug:true,launchSuccess:true});
  const responsePending = r.transport.getTvAudioDiagnostics(6);
  await Promise.resolve();
  r.runDelay(5000);
  await rejected(responsePending);
  assert.ok(events(r).indexOf('service response timed out') !== -1);

  r = create({debug:true,launchSuccess:true,response:true,responsePayload:'not-json'});
  await rejected(r.transport.getTvAudioDiagnostics(6));
  assert.ok(events(r).indexOf('service response payload is invalid') !== -1);

  r = create({debug:true,launchSuccess:true,response:true,responsePayload:'{"spdifOutFormat":2}'});
  const response = await r.transport.getTvAudioDiagnostics(6, 42);
  assert.strictEqual(response.payload.spdifOutFormat,2);
  const debugRequest = {};
  r.sentMessages[0].forEach(function(item) { debugRequest[item.key] = item.value; });
  assert.ok(/-42$/.test(debugRequest.sessionId),'debug requests carry a unique playback session token');
  assert.ok(events(r).indexOf('service response received') !== -1);

  r = create({debug:false,launchSuccess:true,response:true,responsePayload:'{}'});
  const releaseResponse = await r.transport.getTvAudioDiagnostics(6);
  assert.strictEqual(releaseResponse.status,'ok','release transport requests must complete normally');
  assert.strictEqual(r.sentMessages.length,1,'release transport must send a service request');
  const releaseRequest = {};
  r.sentMessages[0].forEach(function(item) { releaseRequest[item.key] = item.value; });
  assert.strictEqual(releaseRequest.sessionId,undefined,'release requests must not carry debug-only session metadata');
  assert.strictEqual(r.debugEntries.length,0,'release builds must not emit transport diagnostics');

  const serviceSource = fs.readFileSync(path.join(__dirname, '../tv-audio-diagnostics/service/Program.cs'), 'utf8');
  assert.ok(serviceSource.indexOf('[Conditional("DEBUG")]') !== -1,
    'persistent service logging must be compile-time conditional on DEBUG');
  assert.ok(serviceSource.indexOf('#if DEBUG') !== -1,
    'persistent log storage and session correlation must be excluded from Release builds');
  assert.ok(serviceSource.indexOf('audio-diag.log') !== -1,
    'debug service log filename must remain stable for sdb pull');
  assert.ok(/#if DEBUG[\s\S]*DebugLogSpeakerRouteReadings\(payload\);[\s\S]*#endif/.test(serviceSource),
    'speaker-route diagnostic logging must be compiled only in Debug builds');
  ['speakerSelection','opticalOutputSelected'].forEach(function(key) {
    assert.ok(serviceSource.indexOf('DebugLogJsonField(payload, "' + key + '")') !== -1,
      'Debug service log must report the individual result for ' + key);
  });
  assert.strictEqual(serviceSource.indexOf('TV_SID_'), -1,
    'service must not retain the invalid TV SID FMS-key diagnostics');
  assert.ok(serviceSource.indexOf('status=" + availability + " value=" + value') !== -1,
    'Debug service log must distinguish explicit false values from null/unavailable reads');
  assert.ok(serviceSource.indexOf('Tizen.Log.Error("TV_AUDIO_DIAGNOSTICS", message);') !== -1,
    'debug service errors must use the Tizen logging API with its required tag and message arguments');
  assert.strictEqual(serviceSource.indexOf('Log.Error(message);'), -1,
    'debug service must not use the invalid one-argument logging call');
  assert.ok(/#if DEBUG\s+string sessionId = Item\(request, "sessionId"\);\s+#endif/.test(serviceSource),
    'debug session metadata must not even be read by Release service builds');

  console.log('PASS: TV diagnostics transport logs launch, port, request and response anomalies only in debug builds');
})().catch(function(error) { console.error(error); process.exitCode = 1; });
