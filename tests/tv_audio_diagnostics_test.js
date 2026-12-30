'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const source = fs.readFileSync(path.join(__dirname, '../wasm/platform/tv_audio_diagnostics.js'), 'utf8');

function create(audioBackend, audioConfig, outputMode, options) {
  options = options || {};
  let publicCalls = 0, nativeCalls = 0;
  const nativeResolvers = [], timers = [];
  const windowObject = {setTimeout: function(callback) { timers.push(callback); }};
  if (!options.missingApi) windowObject.tizen = {tvaudiocontrol: {
    getOutputMode: function() {
      publicCalls++;
      if (options.throwApi) throw new Error('simulated TV API failure');
      return outputMode;
    }
  }};
  if (options.nativePayload !== undefined || options.nativeReject || options.nativePending) {
    windowObject.ESPlusPlayerTransport = {getTvAudioDiagnostics: function() {
      nativeCalls++;
      if (options.nativeReject) return Promise.reject(new Error('simulated native failure'));
      if (options.nativePending) return new Promise(function(resolve) { nativeResolvers.push(resolve); });
      return Promise.resolve({status:'ok',payload:options.nativePayload || {}});
    }};
  }
  const context = {window:windowObject,Promise:Promise};
  vm.createContext(context);
  vm.runInContext(source, context, {filename:'tv_audio_diagnostics.js'});
  const api = windowObject.MoonlightTvAudioDiagnostics;
  const state = api.beginSession(audioBackend,audioConfig,options.engine || 'ESPLUSPLAYER',options.layout || 'Stereo');
  if ((options.engine || 'ESPLUSPLAYER') === 'EMSS')
    api.setNativeSession('EMSS',1,api.getSessionToken());
  return {
    window:windowObject,api:api,state:state,
    publicCalls:function(){return publicCalls;},
    nativeCalls:function(){return nativeCalls;},
    runTimer:function(i){if(timers[i])timers[i]();},
    timerCount:function(){return timers.length;},
    resolveNativeAt:function(i,v){if(nativeResolvers[i])nativeResolvers[i](v);}
  };
}

(async function() {
  let r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal'});
  assert.strictEqual(r.state,'PENDING');
  assert.strictEqual(r.publicCalls(),0,'no query before first accepted audio');
  assert.strictEqual(r.api.audioStarted('EMSS',1,r.api.getSessionToken()),true);
  assert.strictEqual(r.publicCalls(),0,'TV API query is deferred');
  assert.strictEqual(r.timerCount(),1);
  r.runTimer(0);
  assert.strictEqual(r.api.getState(),'WRONG');
  assert.strictEqual(r.window.tvAudioOutputModeForSession,'PCM');

  r=create('EMSS','51Surround','DOLBY',{engine:'EMSS',layout:'Back'});
  r.api.audioStarted('EMSS',1,r.api.getSessionToken()); r.runTimer(0);
  assert.strictEqual(r.api.getState(),'OK');

  r=create('EMSS','71Surround','PCM',{engine:'EMSS',layout:'Stereo'});
  assert.strictEqual(r.state,'NOT_APPLICABLE');
  assert.strictEqual(r.api.audioStarted('EMSS',1,r.api.getSessionToken()),false);
  assert.strictEqual(r.publicCalls(),0);
  ['Surround','3_1'].forEach(function(layout) {
    r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:layout});
    assert.strictEqual(r.state,'NOT_APPLICABLE');
  });
  ['Normal','Back','7_1','Discrete'].forEach(function(layout) {
    r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:layout});
    assert.strictEqual(r.state,'PENDING');
  });

  r=create('EMSS','71Surround','PCM',{engine:'EMSS',layout:'Discrete'});
  assert.strictEqual(r.api.audioStarted('ESPLUSPLAYER'),false);
  assert.strictEqual(r.api.audioStarted('EMSS',1,r.api.getSessionToken()),true);
  r.api.finalize(); r.runTimer(0);
  assert.strictEqual(r.api.getState(),'UNKNOWN','late EMSS result ignored');

  // A delayed accepted-audio event from the previous native track is rejected.
  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal'});
  r.api.finalize();
  r.api.beginSession('EMSS','51Surround','EMSS','Normal');
  assert.strictEqual(r.api.setNativeSession('EMSS',1,r.api.getSessionToken()),false,'retired native ID cannot bind to a new stream');
  assert.strictEqual(r.api.audioStarted('EMSS',1,r.api.getSessionToken()),false,'late event from retired native ID ignored');
  assert.strictEqual(r.timerCount(),0);
  assert.strictEqual(r.api.setNativeSession('EMSS',2,r.api.getSessionToken()),true);
  assert.strictEqual(r.api.audioStarted('EMSS',2,r.api.getSessionToken()),true);
  assert.strictEqual(r.timerCount(),1);

  // The inverse arrival order is valid when both events carry the same ID.
  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal'});
  r.api.finalize();
  r.api.beginSession('EMSS','51Surround','EMSS','Normal');
  assert.strictEqual(r.api.audioStarted('EMSS',14,r.api.getSessionToken()),true);
  assert.strictEqual(r.timerCount(),0);
  assert.strictEqual(r.api.setNativeSession('EMSS',14,r.api.getSessionToken()),true);
  assert.strictEqual(r.timerCount(),1,'matching native ID releases pending audio-start');

  // A queued notification from an earlier session is rejected by its diagnostic token,
  // even when its native SessionId was never observed by JavaScript.
  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal'});
  const oldDiagnosticToken=r.api.getSessionToken();
  r.api.finalize();
  r.api.beginSession('EMSS','51Surround','EMSS','Normal');
  assert.notStrictEqual(r.api.getSessionToken(),oldDiagnosticToken);
  assert.strictEqual(r.api.setNativeSession('EMSS',21,oldDiagnosticToken),false);
  assert.strictEqual(r.api.audioStarted('EMSS',21,oldDiagnosticToken),false);
  assert.strictEqual(r.timerCount(),0);

  // If audio-start arrives first, wait for the matching native ID; discard mismatches.
  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal'});
  r.api.finalize();
  r.api.beginSession('EMSS','51Surround','EMSS','Normal');
  assert.strictEqual(r.api.audioStarted('EMSS',12,r.api.getSessionToken()),true);
  assert.strictEqual(r.timerCount(),0);
  assert.strictEqual(r.api.setNativeSession('EMSS',13,r.api.getSessionToken()),true);
  assert.strictEqual(r.timerCount(),0,'mismatched pending event discarded');
  assert.strictEqual(r.api.setNativeSession('EMSS',12,r.api.getSessionToken()),false,'retired pending ID cannot be rebound');
  assert.strictEqual(r.api.audioStarted('EMSS',13,r.api.getSessionToken()),true);
  assert.strictEqual(r.timerCount(),1);

  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal',missingApi:true});
  r.api.audioStarted('EMSS',1,r.api.getSessionToken()); r.runTimer(0);
  assert.strictEqual(r.api.getState(),'UNKNOWN');
  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal',throwApi:true});
  r.api.audioStarted('EMSS',1,r.api.getSessionToken()); r.runTimer(0);
  assert.strictEqual(r.api.getState(),'UNKNOWN');

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{
    avocAudioFormat:null,passThroughAvailable:false,opticalOutputSelected:true
  }});
  r.api.audioStarted('ESPLUSPLAYER'); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'UNKNOWN','null native fields are not evidence of compatibility');

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{avocAudioFormat:3}});
  assert.strictEqual(r.nativeCalls(),0,'native query waits for audio acceptance');
  r.api.audioStarted('ESPLUSPLAYER');
  await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.nativeCalls(),1);
  assert.strictEqual(r.api.getState(),'WRONG');

  r=create('EMSS','71Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{avocAudioFormat:7,passThroughAvailable:false}});
  r.api.audioStarted('ESPLUSPLAYER'); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'WRONG');
  r=create('EMSS','71Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{avocAudioFormat:8,opticalOutputSelected:true}});
  r.api.audioStarted('ESPLUSPLAYER'); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'WRONG');
  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{avocAudioFormat:8,opticalOutputSelected:true}});
  r.api.audioStarted('ESPLUSPLAYER'); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK');

  r=create('Disabled','71Surround','DOLBY',{engine:'ESPLUSPLAYER'});
  assert.strictEqual(r.state,'NOT_APPLICABLE');

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePending:true});
  r.api.audioStarted('ESPLUSPLAYER'); r.api.finalize();
  r.api.beginSession('EMSS','51Surround','ESPLUSPLAYER','Stereo');
  r.resolveNativeAt(0,{status:'ok',payload:{avocAudioFormat:3}});
  await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'PENDING','previous session result must not alter the new session');
  console.log('PASS: TV audio diagnostics gated by first accepted audio and session eligibility');
})().catch(function(error) { console.error(error); process.exitCode=1; });
