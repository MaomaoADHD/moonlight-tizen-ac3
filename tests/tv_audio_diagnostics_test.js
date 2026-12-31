'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const source = fs.readFileSync(path.join(__dirname, '../wasm/platform/tv_audio_diagnostics.js'), 'utf8');

function create(audioBackend, audioConfig, outputMode, options) {
  options = options || {};
  let publicCalls = 0, nativeCalls = 0;
  const nativeResolvers = [], timers = [], debugEntries = [];
  const windowObject = {
    setTimeout: function(callback) {
      if (options.throwTimer) throw new Error('simulated timer scheduling failure');
      timers.push(callback);
    },
    console: {debug: function() { debugEntries.push(Array.prototype.slice.call(arguments)); }}
  };
  if (!options.missingApi) windowObject.tizen = {tvaudiocontrol: {
    getOutputMode: function() {
      publicCalls++;
      if (options.throwApi) throw new Error('simulated TV API failure');
      return outputMode;
    }
  }};
  if (options.nativePayload !== undefined || options.nativeReject || options.nativePending) {
    var nativeTransport = {getTvAudioDiagnostics: function() {
      nativeCalls++;
      if (options.nativeReject) return Promise.reject(new Error('simulated native failure'));
      if (options.nativePending) return new Promise(function(resolve) { nativeResolvers.push(resolve); });
      return Promise.resolve({status:'ok',payload:options.nativePayload || {}});
    }};
    if (options.engine === 'EMSS')
      windowObject.MoonlightTvAudioDiagnosticsTransport = nativeTransport;
    else
      windowObject.ESPlusPlayerTransport = nativeTransport;
  }
  const context = {window:windowObject,Promise:Promise,DEBUG_MODE:options.debug === true};
  vm.createContext(context);
  vm.runInContext(source, context, {filename:'tv_audio_diagnostics.js'});
  const api = windowObject.MoonlightTvAudioDiagnostics;
  const state = api.beginSession(audioBackend,audioConfig,options.engine || 'ESPLUSPLAYER',options.layout || 'Stereo');
  return {
    window:windowObject,api:api,state:state,
    publicCalls:function(){return publicCalls;},
    nativeCalls:function(){return nativeCalls;},
    runTimer:function(i){if(timers[i])timers[i]();},
    timerCount:function(){return timers.length;},
    debugEntries:function(){return debugEntries;},
    resolveNativeAt:function(i,v){if(nativeResolvers[i])nativeResolvers[i](v);}
  };
}

(async function() {
  let r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal'});
  assert.strictEqual(r.state,'PENDING');
  assert.strictEqual(r.publicCalls(),0,'no query before first accepted audio');
  assert.strictEqual(r.api.audioStarted('EMSS',r.api.getSessionToken()),true);
  assert.strictEqual(r.publicCalls(),0,'TV API query is deferred');
  assert.strictEqual(r.timerCount(),1);
  r.runTimer(0);
  assert.strictEqual(r.api.getState(),'WRONG');
  assert.strictEqual(r.window.tvAudioOutputModeForSession,'PCM');
  assert.strictEqual(r.debugEntries().length,0,'non-debug builds must emit no diagnostic instrumentation');

  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal',debug:true,nativePayload:{
    avocAudioFormat:3,spdifOutFormat:3,passThroughAvailable:false
  }});
  r.api.audioStarted('EMSS',r.api.getSessionToken());
  r.runTimer(0);
  await Promise.resolve(); await Promise.resolve();
  const debugEvents=r.debugEntries().map(function(entry){return entry[1];});
  assert.ok(debugEvents.indexOf('session initialized') !== -1);
  assert.ok(debugEvents.indexOf('native readings received') !== -1);
  assert.ok(debugEvents.indexOf('Tizen output-mode received') !== -1);
  const evaluationEntry=r.debugEntries().filter(function(entry){return entry[1] === 'evaluation completed';})[0];
  assert.ok(evaluationEntry,'debug build must log the final evidence evaluation');
  assert.strictEqual(evaluationEntry[2].result,'WRONG');
  assert.strictEqual(evaluationEntry[2].score,-4);
  assert.deepStrictEqual(evaluationEntry[2].nativeReadings,
    {avocAudioFormat:3,spdifOutFormat:3,passThroughAvailable:false});

  r=create('EMSS','51Surround','DOLBY',{engine:'EMSS',layout:'Back'});
  r.api.audioStarted('EMSS',r.api.getSessionToken()); r.runTimer(0);
  assert.strictEqual(r.api.getState(),'OK');

  r=create('EMSS','71Surround','PCM',{engine:'EMSS',layout:'Stereo'});
  assert.strictEqual(r.state,'NOT_APPLICABLE');
  assert.strictEqual(r.api.audioStarted('EMSS',r.api.getSessionToken()),false);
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
  assert.strictEqual(r.api.audioStarted('EMSS',r.api.getSessionToken()),true);
  r.api.finalize(); r.runTimer(0);
  assert.strictEqual(r.api.getState(),'OK','late EMSS result ignored');

  // A delayed notification from a previous stream is rejected by its diagnostic token.
  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal'});
  const oldDiagnosticToken=r.api.getSessionToken();
  r.api.finalize();
  r.api.beginSession('EMSS','51Surround','EMSS','Normal');
  assert.notStrictEqual(r.api.getSessionToken(),oldDiagnosticToken);
  assert.strictEqual(r.api.audioStarted('EMSS',oldDiagnosticToken),false);
  assert.strictEqual(r.timerCount(),0);
  assert.strictEqual(r.api.audioStarted('EMSS',r.api.getSessionToken()),true);
  assert.strictEqual(r.timerCount(),1);

  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal',missingApi:true});
  r.api.audioStarted('EMSS',r.api.getSessionToken()); r.runTimer(0);
  assert.strictEqual(r.api.getState(),'OK');
  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal',throwApi:true});
  r.api.audioStarted('EMSS',r.api.getSessionToken()); r.runTimer(0);
  assert.strictEqual(r.api.getState(),'OK');
  r=create('EMSS','51Surround','PCM',{engine:'EMSS',layout:'Normal',throwTimer:true,debug:true});
  r.api.audioStarted('EMSS',r.api.getSessionToken());
  assert.strictEqual(r.api.getState(),'OK','timer scheduling failure must not escape diagnostics');
  assert.ok(r.debugEntries().some(function(entry){return entry[1] === 'Tizen output-mode scheduling failed';}));

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{
    avocAudioFormat:null,passThroughAvailable:false,opticalOutputSelected:true
  }});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK','null native fields are not evidence of compatibility');

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{
    avocAudioFormat:8,spdifOutFormat:3
  }});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'WRONG','effective SPDIF PCM overrides AVOC AUTO');

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{
    avocAudioFormat:3,spdifOutFormat:2
  }});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK','favourable SPDIF and Tizen output evidence outweigh AVOC PCM');

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{
    avocAudioFormat:8,spdifOutFormat:2
  }});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK','effective AC-3 output confirms multichannel output');

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{
    avocAudioFormat:7,passThroughAvailable:false,spdifOutFormat:5
  }});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK','effective DDPlus output overrides pass-through eligibility');

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{
    avocAudioFormat:null,spdifOutFormat:5
  }});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK','SPDIF evidence remains useful when AVOC is unavailable');

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{avocAudioFormat:3}});
  assert.strictEqual(r.nativeCalls(),0,'native query waits for audio acceptance');
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0);
  await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.nativeCalls(),1);
  assert.strictEqual(r.api.getState(),'OK','AVOC PCM is neutralized by a conflicting Dolby output mode');

  r=create('EMSS','71Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{avocAudioFormat:7,passThroughAvailable:false}});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK','pass-through check alone is not negative evidence');
  r=create('EMSS','71Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{avocAudioFormat:8,opticalOutputSelected:true}});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'WRONG');
  r=create('EMSS','71Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{
    avocAudioFormat:8,speakerSelection:0,opticalOutputSelected:false
  }});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK','7.1 must not be rejected when the selected route is not SPDIF');
  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{avocAudioFormat:8}});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0); await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK','AUTO alone does not establish the active output format');

  r=create('EMSS','51Surround','DOLBY',{engine:'EMSS',layout:'Normal',nativePayload:{
    avocAudioFormat:8,spdifOutFormat:2
  }});
  r.api.audioStarted('EMSS',r.api.getSessionToken());
  r.runTimer(0);
  await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.nativeCalls(),1,'EMSS must use the independent TV diagnostics service');
  assert.strictEqual(r.window.ESPlusPlayerTransport,undefined,'EMSS must never request diagnostics from WMP');
  assert.strictEqual(r.api.getState(),'OK','EMSS uses the same native evidence evaluator as WMP');

  r=create('EMSS','51Surround','DOLBY',{engine:'ESPLUSPLAYER',nativePayload:{
    avocAudioFormat:3,spdifOutFormat:5
  }});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0);
  await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK','direct compressed output outweighs AVOC PCM evidence');

  r=create('EMSS','51Surround','PCM',{engine:'ESPLUSPLAYER',nativePayload:{
    avocAudioFormat:8,spdifOutFormat:3
  }});
  r.api.audioStarted('ESPLUSPLAYER'); r.runTimer(0);
  await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'WRONG','SPDIF PCM remains negative despite a conflicting public mode');

  // The startup transition may finish while native diagnostics are still pending.
  // Its UI boundary must not finalize the independent diagnostic session.
  r=create('EMSS','51Surround','DOLBY',{engine:'EMSS',layout:'Normal',nativePending:true});
  r.api.audioStarted('EMSS',r.api.getSessionToken());
  assert.strictEqual(r.api.getState(),'PENDING');
  assert.strictEqual(r.nativeCalls(),1);
  r.runTimer(0);
  assert.strictEqual(r.api.getState(),'PENDING','the independent native read remains pending after the public Tizen read');
  r.resolveNativeAt(0,{status:'ok',payload:{avocAudioFormat:3,spdifOutFormat:2}});
  await Promise.resolve(); await Promise.resolve();
  assert.strictEqual(r.api.getState(),'OK','a valid native response must still be evaluated after the startup transition has completed');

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
