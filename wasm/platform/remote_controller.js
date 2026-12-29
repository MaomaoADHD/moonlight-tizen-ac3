function remoteControllerHandler(e) {
  isGamepadActive = false;
  const keyCode = e.keyCode;

  // Temporary diagnostics for the native-engine Play/Pause -> browser keyboard path.
  if (keyCode === 53 || keyCode === tvKey.KEY_PLAY_PAUSE ||
      keyCode === tvKey.KEY_PAUSE || keyCode === tvKey.KEY_PLAY) {
    console.warn('[InputDiag][remoteControllerHandler]', JSON.stringify({
      keyCode: keyCode,
      key: e.key,
      code: e.code,
      repeat: e.repeat,
      target: e.target && (e.target.id || e.target.tagName),
      defaultPrevented: e.defaultPrevented,
      engine: window._activeStreamingEngine || null,
      menuVisible: !!document.getElementById('streamMenuDialogOverlay')
    }));
  }

  // In native-engine mode the WASM input loop does not own the stream.
  // Forward TV remote navigation keys directly to Moonlight Common C instead.
  if (window._streamTransitionHiddenForSession === true && isDialogOpen !== true && window._activeStreamingEngine === 'ESPLUSPLAYER' &&
      window.ESPlusPlayerTransport &&
      typeof window.ESPlusPlayerTransport.sendKey === 'function') {
    // WMP forwards physical KeyboardEvents itself. Their keyCodes can collide
    // with Samsung remote codes (Space=32, Enter=13, arrows=37-40); only
    // events without a physical code belong to the TV remote handler.
    if (e.code && e.code !== 'Unidentified' && (
        keyCode === tvKey.KEY_UP || keyCode === tvKey.KEY_DOWN ||
        keyCode === tvKey.KEY_LEFT || keyCode === tvKey.KEY_RIGHT ||
        keyCode === tvKey.KEY_ENTER || keyCode === tvKey.KEY_REMOTE_ENTER ||
        keyCode === tvKey.KEY_RETURN
    )) {
      return;
    }

    let virtualKey = 0;
    switch (keyCode) {
      case tvKey.KEY_UP: virtualKey = 0x26; break;
      case tvKey.KEY_DOWN: virtualKey = 0x28; break;
      case tvKey.KEY_LEFT: virtualKey = 0x25; break;
      case tvKey.KEY_RIGHT: virtualKey = 0x27; break;
      case tvKey.KEY_ENTER:
      case tvKey.KEY_REMOTE_ENTER: virtualKey = 0x0D; break;
      case tvKey.KEY_RETURN: virtualKey = 0x1B; break;
      default: break;
    }
    if (virtualKey !== 0) {
      e.preventDefault();
      window.ESPlusPlayerTransport.sendKey(virtualKey, 3, 0);
      window.ESPlusPlayerTransport.sendKey(virtualKey, 4, 0);
      return;
    }
  }

  switch (keyCode) {
    case tvKey.KEY_UP:
      // These keys are handled by the application's remote navigation. Prevent
      // the browser from also scrolling the focused settings pane or page.
      e.preventDefault();
      Navigation.up();
      break;
    case tvKey.KEY_DOWN:
      e.preventDefault();
      Navigation.down();
      break;
    case tvKey.KEY_LEFT:
      e.preventDefault();
      Navigation.left();
      break;
    case tvKey.KEY_RIGHT:
      e.preventDefault();
      Navigation.right();
      break;
    case tvKey.KEY_ENTER:
    case tvKey.KEY_REMOTE_ENTER:
      e.preventDefault(); // Prevent native asynchronous click
      // Select the current item
      Navigation.accept();
      break;
    case tvKey.KEY_RETURN:
      // Go back or cancel the operation
      Navigation.back();
      break;
    case tvKey.KEY_PLAY_PAUSE:
    case tvKey.KEY_PAUSE:
    case tvKey.KEY_PLAY:
      // The local sound-test dialog owns its own playback action. Handle it before
      // the streaming-menu path so this key never changes a streaming session.
      if (window.MoonlightLocalAudioTestDialog &&
          typeof window.MoonlightLocalAudioTestDialog.isOpen === 'function' &&
          window.MoonlightLocalAudioTestDialog.isOpen()) {
        e.preventDefault();
        window.MoonlightLocalAudioTestDialog.play();
        break;
      }
      // Special streaming controls are enabled only after the startup transition
      // has fully disappeared, and are disabled as soon as the closing transition begins.
      if (window._streamTransitionHiddenForSession === true) {
        e.preventDefault();
        toggleStreamMenuDialog();
      }
      break;
    case tvKey.KEY_VOLUME_UP:
      // Increase the volume
      tizen.tvaudiocontrol.setVolumeUp();
      break;
    case tvKey.KEY_VOLUME_DOWN:
      // Decrease the volume
      tizen.tvaudiocontrol.setVolumeDown();
      break;
    case tvKey.KEY_VOLUME_MUTE:
      // Mute the volume
      tizen.tvaudiocontrol.setMute();
      break;
    case tvKey.KEY_CHANNEL_UP:
      // Triggers the press action
      Navigation.press();
      break;
    case tvKey.KEY_CHANNEL_DOWN:
      // Triggers the switch action
      Navigation.switch();
      break;
    case tvKey.KEY_RED:
      // Terminate the connection
      if (window._streamTransitionHiddenForSession === true) {
        requestManualStreamStop();
      }
      break;
    default:
      break;
  }
}
