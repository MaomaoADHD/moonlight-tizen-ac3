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
    // themselves. Missing or unrecognized AVOC/SPDIF readings remain optional.
    var avocAudioFormat = payload.avocAudioFormat;
    var spdifOutFormat = payload.spdifOutFormat;
    var hasSpdifOutFormat = Number.isInteger(spdifOutFormat) &&
      spdifOutFormat >= 0 && spdifOutFormat <= 6;
    var hasAvocEvidence = payload.avocAudioFormat === 3 ||
      payload.avocAudioFormat === 7 || payload.avocAudioFormat === 8;
    var hasSpdifEvidence = hasSpdifOutFormat &&
      (spdifOutFormat === 2 || spdifOutFormat === 3 || spdifOutFormat === 5);
    if (!hasAvocEvidence && !hasSpdifEvidence) {
      markResult('UNKNOWN');
      return;
    }

    // The selected digital output format is the most direct observation of
    // what the TV is emitting now. PCM is negative evidence; AC-3 and DDPlus
    // are positive evidence for a multichannel 5.1 stream. AVOC PCM remains
    // conclusive even if another optional source appears favourable.
    if (avocAudioFormat === 3 || spdifOutFormat === 3) {
      markResult('WRONG');
      return;
    }
    if (spdifOutFormat === 2 || spdifOutFormat === 5) {
      markResult('OK');
      return;
    }
    if (avocAudioFormat === 7 && payload.passThroughAvailable === false) {
      markResult('WRONG');
      return;
    }
    if (compatibilityChannelCount >= 8 && payload.opticalOutputSelected === true) {
      markResult('WRONG');
      return;
    }
    // AUTO is only a preference. Without the selected SPDIF format, it does
    // not tell us whether this active session is emitting PCM or bitstream.
    if (avocAudioFormat === 7) {
      markResult('OK');
      return;
    }
    markResult('UNKNOWN');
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
    nativeQueryPromise = null;
    nativeDiagnostics = null;
    if (eligible) compatibilityState = 'PENDING';
    publishState();
    return compatibilityState;
  }
  function audioStarted(engine, diagnosticSessionToken) {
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
      runEmssDiagnostics(token);
      return true;
    }
    return false;
  }
  function finalize() {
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
    finalize: finalize,
    getState: getState,
    getSessionToken: getSessionToken
  };
  publishState();
})(window);
