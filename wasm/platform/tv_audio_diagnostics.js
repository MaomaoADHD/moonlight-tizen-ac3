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
  var sessionToken = 0;
  var nativeSessionId = null;
  var pendingAudioStartedSessionId = null;
  var retiredNativeSessionIds = Object.create(null);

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
  function markResult(state) {
    if (finalized || !eligible || compatibilityState !== 'PENDING') return;
    compatibilityState = state;
    publishState();
  }
  function applyNativeDiagnostics(payload, token) {
    if (token !== sessionToken || finalized || compatibilityState !== 'PENDING' ||
        !payload || typeof payload !== 'object') return;
    nativeDiagnostics = payload;
    // Auxiliary capability flags cannot establish the active output format by
    // themselves. Without a recognized AVOC format, compatibility is unknown.
    var hasEvidence = payload.avocAudioFormat === 3 ||
      payload.avocAudioFormat === 7 || payload.avocAudioFormat === 8;
    if (!hasEvidence) {
      markResult('UNKNOWN');
      return;
    }
    var avocAudioFormat = Number(payload.avocAudioFormat);
    if (avocAudioFormat === 3 ||
        (avocAudioFormat === 7 && payload.passThroughAvailable === false) ||
        (compatibilityChannelCount >= 8 && payload.opticalOutputSelected === true)) {
      markResult('WRONG');
      return;
    }
    markResult('OK');
  }
  function runNativeDiagnostics(token) {
    if (token !== sessionToken || finalized || !eligible ||
        sessionEngine !== 'ESPLUSPLAYER' || queryStarted) return Promise.resolve(null);
    queryStarted = true;
    var transport = global.ESPlusPlayerTransport;
    if (!transport || typeof transport.getTvAudioDiagnostics !== 'function') {
      markResult('UNKNOWN');
      return Promise.resolve(null);
    }
    var request;
    try {
      request = transport.getTvAudioDiagnostics(compatibilityChannelCount);
    } catch (error) {
      markResult('UNKNOWN');
      return Promise.resolve(null);
    }
    nativeQueryPromise = Promise.resolve(request).then(function(response) {
      if (token !== sessionToken || finalized) return null;
      if (!response || response.status !== 'ok') {
        markResult('UNKNOWN');
        return null;
      }
      var payload = response.payload && typeof response.payload === 'object'
        ? response.payload : {};
      applyNativeDiagnostics(payload, token);
      return payload;
    }).catch(function() {
      if (token === sessionToken && !finalized) markResult('UNKNOWN');
      return null;
    });
    return nativeQueryPromise;
  }
  function runEmssDiagnostics(token) {
    if (token !== sessionToken || finalized || !eligible ||
        sessionEngine !== 'EMSS' || queryStarted) return;
    queryStarted = true;
    // TVAudioControl.getOutputMode() is synchronous. Defer it out of the
    // native audio callback; it must never execute on the audio delivery path.
    global.setTimeout(function() {
      if (token !== sessionToken || finalized) return;
      try {
        var tvAudioControl = global.tizen && global.tizen.tvaudiocontrol;
        if (!tvAudioControl || typeof tvAudioControl.getOutputMode !== 'function') {
          markResult('UNKNOWN');
          return;
        }
        var mode = tvAudioControl.getOutputMode();
        if (typeof mode !== 'string' || !mode.trim()) {
          markResult('UNKNOWN');
          return;
        }
        outputMode = mode.trim().toUpperCase();
        markResult(outputMode === 'PCM' ? 'WRONG' : 'OK');
      } catch (error) {
        outputMode = null;
        markResult('UNKNOWN');
      }
    }, 0);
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
    if (nativeSessionId !== null)
      retiredNativeSessionIds[String(nativeSessionId)] = true;
    if (pendingAudioStartedSessionId !== null)
      retiredNativeSessionIds[String(pendingAudioStartedSessionId)] = true;
    nativeQueryPromise = null;
    nativeDiagnostics = null;
    nativeSessionId = null;
    pendingAudioStartedSessionId = null;
    if (eligible) compatibilityState = 'PENDING';
    publishState();
    return compatibilityState;
  }
  function startEmssDiagnosticsForSession(sessionId) {
    if (sessionEngine !== 'EMSS' || sessionId !== nativeSessionId ||
        !eligible || finalized || queryStarted || compatibilityState !== 'PENDING')
      return false;
    runEmssDiagnostics(sessionToken);
    return true;
  }
  function setNativeSession(engine, sessionId, diagnosticSessionToken) {
    if (engine !== 'EMSS' || sessionEngine !== 'EMSS' || finalized ||
        Number(diagnosticSessionToken) !== sessionToken) return false;
    var id = Number(sessionId);
    if (!isFinite(id) || Math.floor(id) !== id || id <= 0 ||
        retiredNativeSessionIds[String(id)]) return false;
    if (nativeSessionId !== null && nativeSessionId !== id)
      retiredNativeSessionIds[String(nativeSessionId)] = true;
    nativeSessionId = id;
    if (pendingAudioStartedSessionId !== null) {
      if (pendingAudioStartedSessionId === nativeSessionId) {
        startEmssDiagnosticsForSession(nativeSessionId);
      } else {
        retiredNativeSessionIds[String(pendingAudioStartedSessionId)] = true;
      }
      pendingAudioStartedSessionId = null;
    }
    return true;
  }
  function audioStarted(engine, sessionId, diagnosticSessionToken) {
    if (!eligible || finalized || queryStarted || engine !== sessionEngine ||
        compatibilityState !== 'PENDING') return false;
    if (sessionEngine === 'EMSS' && Number(diagnosticSessionToken) !== sessionToken)
      return false;
    var token = sessionToken;
    if (sessionEngine === 'ESPLUSPLAYER') {
      runNativeDiagnostics(token);
      return true;
    }
    if (sessionEngine === 'EMSS') {
      var id = Number(sessionId);
      if (!isFinite(id) || Math.floor(id) !== id || id <= 0 ||
          retiredNativeSessionIds[String(id)]) return false;
      if (nativeSessionId === null) {
        pendingAudioStartedSessionId = id;
        return true;
      }
      if (id !== nativeSessionId) return false;
      return startEmssDiagnosticsForSession(id);
    }
    return false;
  }
  function finalize() {
    if (nativeSessionId !== null)
      retiredNativeSessionIds[String(nativeSessionId)] = true;
    if (pendingAudioStartedSessionId !== null)
      retiredNativeSessionIds[String(pendingAudioStartedSessionId)] = true;
    finalized = true;
    if (compatibilityState === 'PENDING') compatibilityState = 'UNKNOWN';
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
    setNativeSession: setNativeSession,
    finalize: finalize,
    getState: getState,
    getSessionToken: getSessionToken
  };
  publishState();
})(window);
