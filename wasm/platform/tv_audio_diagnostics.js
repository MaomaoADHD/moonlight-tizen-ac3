(function(global) {
  'use strict';
  var compatibilityState = 'NOT_APPLICABLE';
  var compatibilityChannelCount = 0;
  var outputMode = null;
  var sessionBackend = null;
  var sessionEngine = null;
  var sessionSpeakerLayout = null;
  var eligible = false;
  var finalized = true;
  var queryStarted = false;
  var nativeQueryPromise = null;
  var nativeDiagnostics = null;
  var pendingReads = 0;
  var sessionToken = 0;

  // Terser defines DEBUG_MODE=false in release builds, stripping these calls.
  // In debug builds this is the only path that emits TV diagnostic details.
  function debugLog(event, details) {
    if (typeof DEBUG_MODE !== 'undefined' && DEBUG_MODE === true &&
        global.console && typeof global.console.debug === 'function') {
      global.console.debug('[TV audio diagnostics]', event, details || {});
    }
  }
  function refreshPresentation() {
    try {
      if (typeof global.refreshTvAudioCompatibilityPresentation === 'function')
        global.refreshTvAudioCompatibilityPresentation();
    } catch (error) {}
  }
  function publishState() {
    global.tvAudioCompatibilityState = compatibilityState;
    global.tvAudioCompatibilityChannelCount = compatibilityChannelCount;
    global.tvAudioOutputModeForSession = outputMode;
    global.tvAudioNativeDiagnosticsForSession = nativeDiagnostics;
    refreshPresentation();
  }
  function getExpectedChannelCount(audioConfig) {
    if (audioConfig === '51Surround') return 6;
    if (audioConfig === '71Surround') return 8;
    return 0;
  }
  function evaluateEvidence(payload, mode) {
    payload = payload && typeof payload === 'object' ? payload : {};
    var avoc = payload.avocAudioFormat;
    var spdif = payload.spdifOutFormat;
    var normalizedMode = typeof mode === 'string' ? mode.trim().toUpperCase() : '';
    var score = 0;
    var evidence = [];
    if (spdif === 2 || spdif === 5) {
      score += 2;
      evidence.push({source:'spdifOutFormat', value:spdif, points:2, meaning:spdif === 2 ? 'AC-3' : 'DDPlus'});
    } else if (spdif === 3) {
      score -= 2;
      evidence.push({source:'spdifOutFormat', value:spdif, points:-2, meaning:'PCM'});
    }
    if (normalizedMode === 'DOLBY' || normalizedMode === 'DOLBY_DIGITAL_PLUS' || normalizedMode === 'DTS') {
      score += 1;
      evidence.push({source:'tizenOutputMode', value:normalizedMode, points:1});
    } else if (normalizedMode === 'PCM') {
      score -= 1;
      evidence.push({source:'tizenOutputMode', value:normalizedMode, points:-1});
    }
    if (avoc === 3) {
      score -= 1;
      evidence.push({source:'avocAudioFormat', value:avoc, points:-1, meaning:'PCM'});
    }
    if (compatibilityChannelCount >= 8 && payload.opticalOutputSelected === true) {
      return {state:'WRONG', score:score, evidence:evidence, forcedReason:'optical output cannot carry the requested 7.1 layout'};
    }
    return {state:score < 0 ? 'WRONG' : 'OK', score:score, evidence:evidence, forcedReason:null};
  }
  function finishRead(token) {
    if (token !== sessionToken || finalized || compatibilityState !== 'PENDING')
      return;
    if (pendingReads > 0) pendingReads--;
    if (pendingReads !== 0) return;
    var evaluation = evaluateEvidence(nativeDiagnostics, outputMode);
    compatibilityState = evaluation.state;
    debugLog('evaluation completed', {
      sessionToken:token,
      engine:sessionEngine,
      expectedChannels:compatibilityChannelCount,
      nativeReadings:nativeDiagnostics,
      tizenOutputMode:outputMode,
      evidence:evaluation.evidence,
      score:evaluation.score,
      forcedReason:evaluation.forcedReason,
      result:evaluation.state
    });
    publishState();
  }
  function applyNativeDiagnostics(payload, token) {
    if (token !== sessionToken || finalized || compatibilityState !== 'PENDING' ||
        !payload || typeof payload !== 'object') return;
    nativeDiagnostics = payload;
    debugLog('native readings received', {sessionToken:token, engine:sessionEngine, readings:payload});
  }
  function runSessionDiagnostics(token) {
    if (token !== sessionToken || finalized || !eligible || queryStarted) return;
    queryStarted = true;
    pendingReads = 2;
    debugLog('diagnostic reads starting', {
      sessionToken:token, engine:sessionEngine, backend:sessionBackend,
      expectedChannels:compatibilityChannelCount, speakerLayout:sessionSpeakerLayout
    });

    // EMSS uses its own minimal diagnostics service; WMP reads the same
    // shared native library directly through its existing host.
    var transport = sessionEngine === 'EMSS'
      ? global.MoonlightTvAudioDiagnosticsTransport
      : global.ESPlusPlayerTransport;
    if (!transport || typeof transport.getTvAudioDiagnostics !== 'function') {
      debugLog('native transport unavailable', {sessionToken:token, engine:sessionEngine});
      finishRead(token);
    } else {
      var request;
      var requestFailed = false;
      try { request = transport.getTvAudioDiagnostics(compatibilityChannelCount, token); }
      catch (error) {
        requestFailed = true;
        debugLog('native request threw synchronously', {sessionToken:token, error:String(error)});
        finishRead(token);
      }
      if (!requestFailed) {
        if (request) {
          nativeQueryPromise = Promise.resolve(request).then(function(response) {
            if (token !== sessionToken || finalized) return null;
            if (response && response.status === 'ok' &&
                response.payload && typeof response.payload === 'object') {
              applyNativeDiagnostics(response.payload, token);
            } else {
              debugLog('native service returned an unusable response', {
                sessionToken:token,
                status:response && response.status,
                hasPayload:!!(response && response.payload)
              });
            }
            finishRead(token);
            return nativeDiagnostics;
          }).catch(function(error) {
            debugLog('native request failed', {sessionToken:token, engine:sessionEngine, error:String(error)});
            finishRead(token);
            return null;
          });
        } else {
          debugLog('native transport returned no request', {sessionToken:token, engine:sessionEngine});
          finishRead(token);
        }
      }
    }

    // Public Tizen output-mode read is independent and runs outside the audio callback.
    try {
      global.setTimeout(function() {
        if (token !== sessionToken || finalized) return;
        try {
          var control = global.tizen && global.tizen.tvaudiocontrol;
          if (control && typeof control.getOutputMode === 'function') {
            var mode = control.getOutputMode();
            if (typeof mode === 'string' && mode.trim()) outputMode = mode.trim().toUpperCase();
          }
        } catch (error) {
          outputMode = null;
          debugLog('Tizen output-mode read failed', {sessionToken:token, error:String(error)});
        }
        if (outputMode === null) {
          debugLog('Tizen output-mode unavailable', {sessionToken:token});
        } else {
          debugLog('Tizen output-mode received', {sessionToken:token, outputMode:outputMode});
        }
        finishRead(token);
      }, 0);
    } catch (error) {
      outputMode = null;
      debugLog('Tizen output-mode scheduling failed', {sessionToken:token, error:String(error)});
      finishRead(token);
    }
  }
  function beginSession(audioBackend, audioConfig, streamingEngine, speakerLayout) {
    sessionToken++;
    compatibilityState = 'NOT_APPLICABLE';
    compatibilityChannelCount = getExpectedChannelCount(audioConfig);
    outputMode = null;
    sessionBackend = typeof audioBackend === 'string' ? audioBackend : null;
    sessionEngine = streamingEngine === 'WMP' ? 'ESPLUSPLAYER' : streamingEngine;
    sessionSpeakerLayout = typeof speakerLayout === 'string' ? speakerLayout : null;
    finalized = false;
    eligible = sessionBackend !== 'Disabled' && compatibilityChannelCount >= 6 &&
      (sessionEngine === 'ESPLUSPLAYER' ||
       (sessionEngine === 'EMSS' &&
        ['Normal', 'Back', '7_1', 'Discrete'].indexOf(sessionSpeakerLayout) !== -1));
    queryStarted = false;
    nativeQueryPromise = null;
    nativeDiagnostics = null;
    pendingReads = 0;
    if (eligible) compatibilityState = 'PENDING';
    debugLog('session initialized', {
      sessionToken:sessionToken, backend:sessionBackend, engine:sessionEngine,
      audioConfig:audioConfig, expectedChannels:compatibilityChannelCount,
      speakerLayout:sessionSpeakerLayout, eligible:eligible, initialState:compatibilityState
    });
    publishState();
    return compatibilityState;
  }
  function audioStarted(engine, diagnosticSessionToken) {
    if (!eligible || finalized || queryStarted || engine !== sessionEngine ||
        compatibilityState !== 'PENDING') return false;
    if (sessionEngine === 'EMSS' && Number(diagnosticSessionToken) !== sessionToken)
      return false;
    var token = sessionToken;
    debugLog('first audio accepted', {sessionToken:token, engine:engine});
    if (sessionEngine === 'ESPLUSPLAYER' || sessionEngine === 'EMSS') {
      runSessionDiagnostics(token);
      return true;
    }
    return false;
  }
  function finalize() {
    if (compatibilityState === 'PENDING' && queryStarted && pendingReads > 0) {
      debugLog('session finalized while diagnostic reads were pending', {
        sessionToken:sessionToken, engine:sessionEngine, pendingReads:pendingReads,
        nativeRequestPending:!!nativeQueryPromise
      });
    }
    finalized = true;
    if (compatibilityState === 'PENDING') compatibilityState = 'OK';
    publishState();
    return compatibilityState;
  }
  function getState() { return compatibilityState; }
  function getSessionToken() { return sessionToken; }

  global.tvAudioCompatibilityState = 'NOT_APPLICABLE';
  global.tvAudioCompatibilityChannelCount = 0;
  global.tvAudioOutputModeForSession = null;
  global.tvAudioNativeDiagnosticsForSession = null;
  global.MoonlightTvAudioDiagnostics = {
    beginSession: beginSession,
    audioStarted: audioStarted,
    finalize: finalize,
    getState: getState,
    getSessionToken: getSessionToken
  };
  publishState();
})(window);
