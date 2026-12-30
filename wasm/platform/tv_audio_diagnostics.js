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
    // Accumulate independent evidence. SPDIF is the most specific observation
    // of the selected digital output; the public Tizen mode and AVOC add context.
    var score = 0;
    if (spdif === 2 || spdif === 5) score += 2;       // AC-3 / DDPlus
    else if (spdif === 3) score -= 2;                 // PCM
    if (normalizedMode === 'DOLBY' ||
        normalizedMode === 'DOLBY_DIGITAL_PLUS' ||
        normalizedMode === 'DTS') score += 1;
    else if (normalizedMode === 'PCM') score -= 1;
    if (avoc === 3) score -= 1;

    // Optical can carry AC-3 5.1; it cannot carry the requested 7.1 layout.
    if (compatibilityChannelCount >= 8 && payload.opticalOutputSelected === true)
      return 'WRONG';

    // AVOC 7, pass-through availability, CEC codec support and ARC/eARC state
    // describe selection/capability/route, not the format actually emitted.
    // Neutral, positive, absent or contradictory evidence maps to OK.
    return score < 0 ? 'WRONG' : 'OK';
  }
  function finishRead(token) {
    if (token !== sessionToken || finalized || compatibilityState !== 'PENDING')
      return;
    if (pendingReads > 0) pendingReads--;
    if (pendingReads !== 0) return;
    compatibilityState = evaluateEvidence(nativeDiagnostics, outputMode);
    publishState();
  }
  function applyNativeDiagnostics(payload, token) {
    if (token !== sessionToken || finalized || compatibilityState !== 'PENDING' ||
        !payload || typeof payload !== 'object') return;
    nativeDiagnostics = payload;
  }
  function runSessionDiagnostics(token) {
    if (token !== sessionToken || finalized || !eligible || queryStarted) return;
    queryStarted = true;
    pendingReads = 2;

    // WMP and EMSS use the same read-only firmware bridge. For EMSS the
    // transport may start a short-lived diagnostic-only WMP service; it never
    // starts WMP playback and does not alter the active EMSS audio path.
    var transport = global.ESPlusPlayerTransport;
    if (!transport || typeof transport.getTvAudioDiagnostics !== 'function') {
      finishRead(token);
    } else {
      var request;
      var requestFailed = false;
      try { request = transport.getTvAudioDiagnostics(compatibilityChannelCount); }
      catch (error) { requestFailed = true; finishRead(token); }
      if (!requestFailed) {
        if (request) {
          nativeQueryPromise = Promise.resolve(request).then(function(response) {
            if (token !== sessionToken || finalized) return null;
            if (response && response.status === 'ok' &&
                response.payload && typeof response.payload === 'object')
              applyNativeDiagnostics(response.payload, token);
            finishRead(token);
            return nativeDiagnostics;
          }).catch(function() { finishRead(token); return null; });
        } else finishRead(token);
      }
    }

    // Public Tizen output-mode read is independent and runs outside the audio callback.
    global.setTimeout(function() {
      if (token !== sessionToken || finalized) return;
      try {
        var control = global.tizen && global.tizen.tvaudiocontrol;
        if (control && typeof control.getOutputMode === 'function') {
          var mode = control.getOutputMode();
          if (typeof mode === 'string' && mode.trim()) outputMode = mode.trim().toUpperCase();
        }
      } catch (error) { outputMode = null; }
      finishRead(token);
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
    pendingReads = 0;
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
    if (sessionEngine === 'ESPLUSPLAYER' || sessionEngine === 'EMSS') {
      runSessionDiagnostics(token);
      return true;
    }
    return false;
  }
  function finalize() {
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
