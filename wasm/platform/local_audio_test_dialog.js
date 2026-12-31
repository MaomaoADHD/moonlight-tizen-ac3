(function(global) {
  'use strict';
  var dialog, overlay, videoSpinner, spinnerOverlay, codecButton, infoButton, infoPanel, playButton, stopButton, closeButton, errorPanel, audioWarning;
  var opened = false, busy = false, startPromise = null, monitorTimer = null;
  var operationPromise = null, closeRequested = false;
  var navigationAudioClosedForTest = false, navigationAudioRestorePromise = null;

  function t(key) { return typeof global.t === 'function' ? global.t(key) : key; }
  function hideInfoPanel() {
    if (infoPanel) infoPanel.hidden = true;
  }
  function toggleInfoPanel() {
    if (infoPanel) infoPanel.hidden = !infoPanel.hidden;
  }
  function handleDirectionalKey(event) {
    if (!opened || !infoPanel || infoPanel.hidden) return;
    var code = event.keyCode || event.which;
    if (event.key === 'ArrowUp' || event.key === 'ArrowDown' ||
        event.key === 'ArrowLeft' || event.key === 'ArrowRight' ||
        (code >= 37 && code <= 40)) hideInfoPanel();
  }
  global.addEventListener('keydown', handleDirectionalKey, true);
  global.addEventListener('gamepadinputchanged', hideInfoPanel);
  function setSpinner(visible) {
    if (videoSpinner) videoSpinner.hidden = !visible;
    if (spinnerOverlay) spinnerOverlay.hidden = !visible;
  }
  function showError(error) {
    var detail = error && error.message ? error.message : String(error || t('The local sound test could not be completed.'));
    errorPanel.textContent = t('Technical error:') + ' ' + detail;
    errorPanel.hidden = false;
    setSpinner(false);
  }
  function clearError() { errorPanel.textContent = ''; errorPanel.hidden = true; }
  function setBusy(value) {
    busy = value;
    playButton.disabled = value || !!startPromise;
    stopButton.disabled = value || !startPromise;
    codecButton.disabled = value || !!startPromise;
    closeButton.disabled = false;
  }
  function delay(ms) { return new Promise(function(resolve) { global.setTimeout(resolve, ms); }); }

  // Keep the Web Audio navigation context out of the system mixer during local playback.
  // Await the close before handing control to EMSS, WMP or ESPlus Player.
  function closeNavigationAudioForTest() {
    if (typeof global.closeNavigationAudioEngine !== 'function') {
      return Promise.reject(new Error('The local navigation audio engine cannot be closed.'));
    }
    return Promise.resolve().then(function() {
      return global.closeNavigationAudioEngine();
    }).then(function() {
      navigationAudioClosedForTest = true;
    });
  }

  function restoreNavigationAudioAfterTest() {
    if (!navigationAudioClosedForTest) return Promise.resolve(false);
    if (navigationAudioRestorePromise) return navigationAudioRestorePromise;

    navigationAudioClosedForTest = false;
    var restoreEnabled = typeof global.navigationSoundPreferenceEnabled === 'boolean'
      ? global.navigationSoundPreferenceEnabled : true;
    var restorePromise = Promise.resolve().then(function() {
      if (typeof global.setNavigationSoundEnabled !== 'function') return false;
      return global.setNavigationSoundEnabled(restoreEnabled);
    }).catch(function(error) {
      // Restoration is best-effort: a failure leaves navigation sounds unavailable
      // until the application is restarted, but must not interrupt the dialog.
      if (global.console && typeof global.console.error === 'function') {
        global.console.error('[local_audio_test_dialog] Could not restore navigation audio:', error);
      }
      return false;
    }).then(function(result) {
      navigationAudioRestorePromise = null;
      return result;
    });
    navigationAudioRestorePromise = restorePromise;
    return restorePromise;
  }

  function pollUntilStopped(deadline) {
    return global.MoonlightLocalAudioTest.state().then(function(result) {
      var state = result && typeof result.state === 'number' ? result.state : 0;
      if (state === 0 || state === 4 || state === 5)
        return {state: state, error: result && result.error ? result.error : ''};
      if (Date.now() >= deadline)
        throw new Error('Timed out waiting for the local audio/video worker to release its resources (state ' + state + ')');
      return delay(100).then(function() { return pollUntilStopped(deadline); });
    });
  }

  function finishClose() {
    if (!opened) return;
    opened = false;
    if (monitorTimer !== null) { global.clearTimeout(monitorTimer); monitorTimer = null; }
    Navigation.pop();
    global.isDialogOpen = false;
    global.fadeOutUiElement(global.jQuery(overlay), function() {
      global.closeUiDialog(dialog);
    });
    global.setTimeout(function() {
      Navigation.switch();
      var trigger = global.document.getElementById('localAudioTestBtn');
      if (trigger && typeof global.focusElement === 'function') global.focusElement(trigger);
    }, 250);
  }

  function stopPlayback(closeAfter) {
    if (operationPromise) { closeRequested = closeRequested || closeAfter; return operationPromise; }
    closeRequested = !!closeAfter;
    setBusy(true);
    setSpinner(false);
    if (monitorTimer !== null) { global.clearTimeout(monitorTimer); monitorTimer = null; }
    var waitForStart = startPromise ? startPromise.catch(function() {}) : Promise.resolve();
    operationPromise = waitForStart.then(function() {
      return global.MoonlightLocalAudioTest.stop();
    }).then(function(stopResult) {
      return pollUntilStopped(Date.now() + 20000).then(function(result) {
        // ESPlus releases its WMP lease only after terminal status, so the
        // subsequent state query is idle. Preserve that terminal result here.
        if (result.state === 0 && stopResult && typeof stopResult.state === 'number')
          return stopResult;
        return result;
      });
    }).then(function(result) {
      return restoreNavigationAudioAfterTest().then(function() { return result; });
    }).then(function(result) {
      startPromise = null;
      if (result.state === 5 || result.error) showError(result.error || t('The local sound test could not be completed.'));
      else clearError();
      setBusy(false);
      if (closeRequested) finishClose();
      else focusNavigationControl(2);
      return result;
    }).catch(function(error) {
      return restoreNavigationAudioAfterTest().then(function() {
        showError(error);
        setBusy(false);
        focusNavigationControl(startPromise ? 3 : 2);
        throw error;
      });
    }).then(function(result) {
      operationPromise = null;
      return result;
    }, function(error) {
      operationPromise = null;
      throw error;
    });
    return operationPromise;
  }

  function monitorPlayback() {
    if (!opened || !startPromise || busy) return;
    global.MoonlightLocalAudioTest.state().then(function(result) {
      if (!opened || !startPromise) return;
      if (result && result.state === 2) setSpinner(false);
      if (result && (result.state === 4 || result.state === 5)) {
        setSpinner(false);
        var terminalError = result.state === 5 || !!result.error
          ? (result.error || t('The local sound test could not be completed.')) : '';
        // ESPlus keeps its WMP lifecycle lease after natural playback completion.
        // Route terminal states through the same stop + lease-release teardown
        // used by the Stop and Close buttons.
        stopPlayback(false).then(function() {
          if (terminalError) showError(terminalError);
        }).catch(function() {});
        return;
      }
      // Poll the startup hand-off more frequently so the spinner disappears
      // promptly after the first video packet is accepted by the native renderer.
      monitorTimer = global.setTimeout(monitorPlayback, result && result.state === 1 ? 50 : 250);
    }).catch(function(error) {
      setSpinner(false);
      showError(error);
      monitorTimer = global.setTimeout(monitorPlayback, 500);
    });
  }

  function play() {
    if (busy || startPromise) return;
    clearError(); setBusy(true); setSpinner(true);
    var videoSlot = global.document.getElementById('localAudioTestVideoSlot');
    if (!videoSlot) {
      setBusy(false); setSpinner(false);
      showError(new Error('The local video presentation surface is unavailable.'));
      return;
    }
    var rect = videoSlot.getBoundingClientRect();
    var root = global.document.documentElement;
    var presentation = {
      x: Math.round(rect.left),
      y: Math.round(rect.top),
      width: Math.round(rect.width),
      height: Math.round(rect.height),
      viewportWidth: root.clientWidth || global.innerWidth,
      viewportHeight: root.clientHeight || global.innerHeight
    };
    startPromise = closeNavigationAudioForTest().then(function() {
      return global.MoonlightLocalAudioTest.startFromPersistedPreferences(
        codecButton.getAttribute('data-value'), presentation);
    });
    startPromise.then(function() {
      if (!opened) return;
      setBusy(false); stopButton.disabled = false; codecButton.disabled = true;
      focusNavigationControl(3);
      monitorPlayback();
    }).catch(function(error) {
      restoreNavigationAudioAfterTest().then(function() {
        startPromise = null; setBusy(false); setSpinner(false); codecButton.disabled = false; showError(error);
        focusNavigationControl(2);
      });
    });
  }

  function close() {
    if (operationPromise) { closeRequested = true; return; }
    // Closing an idle dialog must not stop a backend or recreate an audio
    // context that was never destroyed (or was already restored by Stop).
    if (!navigationAudioClosedForTest && !startPromise) {
      finishClose();
      return;
    }
    stopPlayback(true).catch(function() {});
  }

  function focusNavigationControl(index) {
    if (index !== 1) hideInfoPanel();
    var id = navigationView.controls[index];
    var element = global.document.getElementById(id);
    if (!element || element.disabled) return false;
    navigationView.view.index = index;
    global.mark(id);
    global.focusElement(id);
    return true;
  }

  function moveAcrossActionRow(step) {
    var index = navigationView.view.index;
    if (index === 0) return;
    for (var candidate = index + step; candidate >= 1 && candidate <= 4; candidate += step) {
      if (focusNavigationControl(candidate)) return;
    }
  }

  function focusCurrentOrFirstAvailable() {
    if (focusNavigationControl(navigationView.view.index)) return;
    for (var index = 0; index < navigationView.controls.length; index++) {
      if (focusNavigationControl(index)) return;
    }
  }

  var navigationView = {
    controls: ['selectLocalAudioTestCodec', 'localAudioTestInfo', 'localAudioTestPlay', 'localAudioTestStop', 'localAudioTestClose'],
    view: {current: function() { return navigationView.controls[navigationView.view.index]; }, index: 0},
    up: function() {
      if (this.view.index > 0) focusNavigationControl(0);
    },
    down: function() {
      if (this.view.index !== 0) return;
      for (var index = 1; index <= 4; index++) {
        if (focusNavigationControl(index)) return;
      }
    },
    left: function() { moveAcrossActionRow(-1); },
    right: function() { moveAcrossActionRow(1); },
    accept: function() {
      var element = global.document.getElementById(this.view.current());
      if (element && !element.disabled) element.click();
    },
    back: close, press: function() {},
    switch: focusCurrentOrFirstAvailable,
    enter: function() {
      // The dialog is re-entered when a popup menu closes. Preserve the
      // previously focused control instead of resetting navigation to Play.
      focusCurrentOrFirstAvailable();
    },
    leave: function() { global.unmark(); }
  };

  function prepareCodecMenuContainer() {
    var menu = global.document.querySelector('.localAudioTestCodecMenu');
    var container = menu && menu.parentNode;
    while (container && container !== global.document.body &&
           !(container.classList && container.classList.contains('mdl-menu__container'))) {
      container = container.parentNode;
    }
    if (container && container.classList) {
      container.classList.add('local-audio-test-menu-container');
    }
  }

  function open() {
    if (opened || global.isInGame) return;
    dialog = global.document.getElementById('localAudioTestDialog');
    overlay = global.document.getElementById('localAudioTestOverlay');
    codecButton = global.document.getElementById('selectLocalAudioTestCodec');
    infoButton = global.document.getElementById('localAudioTestInfo');
    infoPanel = global.document.getElementById('localAudioTestInfoPanel');
    playButton = global.document.getElementById('localAudioTestPlay');
    stopButton = global.document.getElementById('localAudioTestStop');
    closeButton = global.document.getElementById('localAudioTestClose');
    videoSpinner = global.document.getElementById('localAudioTestSpinner');
    spinnerOverlay = global.document.getElementById('localAudioTestSpinnerOverlay');
    audioWarning = global.document.getElementById('localAudioTestAudioWarning');
    errorPanel = global.document.getElementById('localAudioTestError');
    if (!dialog || !overlay || !infoButton || !infoPanel || !global.MoonlightLocalAudioTest) return;
    opened = true; closeRequested = false; startPromise = null; operationPromise = null;
    hideInfoPanel();
    setBusy(false); clearError(); setSpinner(false);
    if (audioWarning) {
      var outputMode = typeof global.getTvAudioOutputMode === 'function'
        ? global.getTvAudioOutputMode() : null;
      audioWarning.hidden = String(outputMode || '').trim().toUpperCase() !== 'PCM';
    }
    global.fadeInUiElement(global.jQuery(overlay), 'flex');
    global.showUiDialog(dialog); global.isDialogOpen = true;
    navigationView.view.index = 2;
    Navigation.push(navigationView);
    prepareCodecMenuContainer();
    global.document.querySelectorAll('.localAudioTestCodecMenu .mdl-menu__item').forEach(function(item) {
      item.onclick = function() {
        codecButton.setAttribute('data-value', item.getAttribute('data-value'));
        codecButton.textContent = item.textContent;
      };
    });
    infoButton.onclick = toggleInfoPanel;
    if (!dialog._localAudioTestInfoDismissHandler) {
      dialog.addEventListener('click', function(event) {
        if (infoPanel && !infoPanel.hidden && !infoButton.contains(event.target)) hideInfoPanel();
      });
      dialog.addEventListener('focusin', function(event) {
        if (infoPanel && !infoPanel.hidden && !infoButton.contains(event.target)) hideInfoPanel();
      });
      dialog._localAudioTestInfoDismissHandler = true;
    }
    playButton.onclick = play;
    stopButton.onclick = function() { stopPlayback(false).catch(function() {}); };
    closeButton.onclick = close;
  }

  global.addEventListener('load', function() {
    var trigger = global.document.getElementById('localAudioTestBtn');
    if (trigger) trigger.addEventListener('click', open);
  });

  // Expose only the local dialog's own playback action to the TV media-key handler.
  // This keeps media-key handling independent from the streaming menu and lifecycle.
  global.MoonlightLocalAudioTestDialog = {
    isOpen: function() { return opened; },
    play: play
  };
})(window);
