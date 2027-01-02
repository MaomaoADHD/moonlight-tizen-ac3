(function(global) {
  'use strict';
  var FILES = {
    video: 'LFE-SBR-video.h264',
    eac3: 'LFE-SBR-audio.eac3',
    opus: 'LFE-SBR-audio.opus',
    videoIndex: 'LFE-SBR-video-index.json',
    eac3Index: 'LFE-SBR-eac3-index.json',
    opusIndex: 'LFE-SBR-opus-index.json'
  };
  var activeEngine = null;
  var activeWmpLease = null;

  function sharedRoot() {
    if (!global.tizen || !global.tizen.application ||
        typeof global.tizen.application.getAppSharedURI !== 'function' ||
        !global.tizen.filesystem || typeof global.tizen.filesystem.openFile !== 'function')
      throw new Error('Tizen shared-resource filesystem API is unavailable');
    var uri = global.tizen.application.getAppSharedURI(null);
    if (typeof uri !== 'string' || uri.indexOf('file://') !== 0)
      throw new Error('Tizen returned an invalid application shared-resource URI');
    var path = decodeURI(uri.substring(7));
    if (path.charAt(path.length - 1) !== '/') path += '/';
    return path + 'res/local-test/';
  }

  function readFile(path, binary) {
    return new Promise(function(resolve, reject) {
      var handle = null;
      var settled = false;
      function finish(error, value) {
        if (settled) return;
        settled = true;
        if (handle) {
          try { handle.close(); } catch (closeError) {
            if (!error) error = closeError;
          }
        }
        if (error) reject(error);
        else if (binary ? (!(value instanceof Uint8Array) || !value.length)
                        : (typeof value !== 'string' || !value.length))
          reject(new Error('Shared local-test resource is empty or has an invalid type: ' + path));
        else resolve(value);
      }
      try {
        handle = global.tizen.filesystem.openFile(path, 'r');
        if (binary) {
          if (typeof handle.readDataNonBlocking !== 'function')
            throw new Error('Tizen 5.0 binary file reader is unavailable');
          handle.readDataNonBlocking(function(value) { finish(null, value); },
            function(error) { finish(error); });
        } else {
          if (typeof handle.readStringNonBlocking !== 'function')
            throw new Error('Tizen 5.0 text file reader is unavailable');
          handle.readStringNonBlocking(function(value) { finish(null, value); },
            function(error) { finish(error); });
        }
      } catch (error) {
        finish(error);
      }
    });
  }

  function audioCodecId(codec) {
    if (codec === 'E-AC-3' || codec === 'eac3' || codec === 1) return 1;
    if (codec === 'Opus' || codec === 'opus' || codec === 2) return 2;
    throw new Error('Unsupported local-test audio codec');
  }

  function load(codec) {
    var codecId;
    try { codecId = audioCodecId(codec); }
    catch (error) { return Promise.reject(error); }
    var key = codecId === 1 ? 'eac3' : 'opus';
    try {
      var root = sharedRoot();
      return Promise.all([
        readFile(root + FILES.video, true),
        readFile(root + FILES[key], true),
        readFile(root + FILES.videoIndex, false),
        readFile(root + FILES[key + 'Index'], false)
      ]).then(function(values) {
        var assets = {
          videoData: values[0], audioData: values[1],
          videoIndex: values[2], audioIndex: values[3],
          audioCodec: codecId
        };
        var vi = JSON.parse(assets.videoIndex);
        var ai = JSON.parse(assets.audioIndex);
        if (vi.codec !== 'h264' || vi.media_size !== assets.videoData.length ||
            vi.packet_count !== vi.packets.length)
          throw new Error('Shared H.264 media and packet index do not match');
        if (ai.codec !== key || ai.media_size !== assets.audioData.length ||
            ai.packet_count !== ai.packets.length || ai.channels !== 6 || ai.sample_rate !== 48000)
          throw new Error('Selected audio media and packet index do not match');
        return assets;
      });
    } catch (error) {
      return Promise.reject(error);
    }
  }

  function requestedChannels(config) {
    if (config === 'Stereo') return 2;
    if (config === '51Surround') return 6;
    if (config === '71Surround') return 8;
    throw new Error('Unknown persisted audio channel configuration: ' + config);
  }

  function emssBackend(settings) {
    if (settings.audioBackend === 'EMSS') return 0;
    if (settings.audioBackend === 'WebAudio') return 1;
    if (settings.audioBackend === 'Disabled') return 2;
    throw new Error('Unknown persisted EMSS audio backend: ' + settings.audioBackend);
  }

  function alloc(Module, bytes) {
    var ptr = Module._malloc(bytes.length);
    if (!ptr) throw new Error('WASM allocation failed for a local-test resource');
    Module.HEAPU8.set(bytes, ptr);
    return ptr;
  }

  function emssError(Module) {
    if (typeof Module._ml_local_emss_test_get_error !== 'function')
      throw new Error('EMSS local-test error API is unavailable');
    var capacity = 1024;
    var pointer = Module._malloc(capacity);
    if (!pointer) throw new Error('WASM allocation failed for the EMSS error buffer');
    try {
      var length = Module._ml_local_emss_test_get_error(pointer, capacity);
      var count = Math.max(0, Math.min(Number(length) || 0, capacity - 1));
      return new TextDecoder('utf-8').decode(Module.HEAPU8.slice(pointer, pointer + count));
    } finally {
      Module._free(pointer);
    }
  }

  function startEmss(assets, settings) {
    var Module = global.Module;
    if (!Module || typeof Module._ml_local_emss_test_start !== 'function' ||
        typeof Module._malloc !== 'function' || typeof Module._free !== 'function')
      throw new Error('EMSS local-test entry points are unavailable');
    var encoder = new TextEncoder();
    var pointers = [];
    try {
      var videoPtr = alloc(Module, assets.videoData); pointers.push(videoPtr);
      var audioPtr = alloc(Module, assets.audioData); pointers.push(audioPtr);
      var videoIndexPtr = alloc(Module, encoder.encode(assets.videoIndex + '\0')); pointers.push(videoIndexPtr);
      var audioIndexPtr = alloc(Module, encoder.encode(assets.audioIndex + '\0')); pointers.push(audioIndexPtr);
      var layoutPtr = alloc(Module, encoder.encode(String(settings.dolbyChannelLayout || '') + '\0')); pointers.push(layoutPtr);
      var playbackModePtr = alloc(Module, encoder.encode(String(settings.audioPlaybackMode || '') + '\0')); pointers.push(playbackModePtr);
      var result = Module._ml_local_emss_test_start(
        videoPtr, assets.videoData.length, videoIndexPtr,
        audioPtr, assets.audioData.length, audioIndexPtr,
        assets.audioCodec, emssBackend(settings), 6, requestedChannels(settings.audioConfig),
        layoutPtr, playbackModePtr,
        settings.dolbyEnabled ? 1 : 0);
      if (result !== 0) throw new Error('EMSS local-test start failed: ' + result);
      activeEngine = 'EMSS';
      return {engine: activeEngine, state: 1};
    } finally {
      pointers.forEach(function(ptr) { Module._free(ptr); });
    }
  }

  function startEsplus(codec, settings, presentation) {
    var codecId;
    if (!presentation || !Number.isInteger(presentation.x) ||
        !Number.isInteger(presentation.y) || presentation.width !== 640 ||
        presentation.height !== 360 || !Number.isInteger(presentation.viewportWidth) ||
        !Number.isInteger(presentation.viewportHeight) ||
        presentation.x < 0 || presentation.y < 0 ||
        presentation.viewportWidth <= 0 || presentation.viewportHeight <= 0 ||
        presentation.x + presentation.width > presentation.viewportWidth ||
        presentation.y + presentation.height > presentation.viewportHeight)
      return Promise.reject(new Error('The ESPlus local video rectangle is invalid'));
    try { codecId = audioCodecId(codec); }
    catch (error) { return Promise.reject(error); }
    var transport = global.ESPlusPlayerTransport;
    if (!transport || typeof transport.beginLocalTest !== 'function' ||
        typeof transport.startLocalTest !== 'function')
      throw new Error('ESPlus local-test transport is unavailable');
    if (typeof global.getCachedSurroundUpmixEnabled !== 'function')
      return Promise.reject(new Error('The cached surround upmix state is unavailable'));
    var surroundUpmixEnabled = !!global.getCachedSurroundUpmixEnabled();
    return transport.beginLocalTest().then(function(result) {
      activeWmpLease = result.lease;
      return transport.startLocalTest({
        audioCodec: codecId,
        audioPlaybackMode: settings.audioPlaybackMode,
        audioConfig: settings.audioConfig,
        surroundUpmixEnabled: surroundUpmixEnabled,
        dolbyEnabled: !!settings.dolbyEnabled,
        dolbyChannelLayout: settings.dolbyChannelLayout,
        legacyModeEnabled: !!(settings.legacyModeEnabled != null ? settings.legacyModeEnabled : settings.legacyMode),
        gameModeEnabled: !!(settings.gameModeEnabled != null ? settings.gameModeEnabled : settings.gameMode),
        audioSyncEnabled: !!(settings.audioSyncEnabled != null ? settings.audioSyncEnabled : settings.audioSync),
        videoSyncEnabled: !!(settings.videoSyncEnabled != null ? settings.videoSyncEnabled : settings.videoSync),
        videoWindowPriority: !!settings.videoWindowPriority,
        videoX: presentation.x,
        videoY: presentation.y,
        videoWidth: presentation.width,
        videoHeight: presentation.height,
        viewportWidth: presentation.viewportWidth,
        viewportHeight: presentation.viewportHeight
      });
    }).then(function(result) {
      activeEngine = 'ESPLUSPLAYER';
      return result;
    }).catch(function(error) {
      if (!activeWmpLease) throw error;
      var lease = activeWmpLease;
      activeWmpLease = null;
      return transport.endLocalTest(lease).catch(function() {}).then(function() { throw error; });
    });
  }

  function waitForEsplusLocalTestStop(transport, deadline) {
    return transport.localTestStatus().then(function(response) {
      if (!response || response.status !== 'ok' || !response.payload ||
          typeof response.payload.state !== 'number') {
        throw new Error('ESPlus local-test status response is invalid');
      }
      var state = response.payload.state;
      if (state === 0 || state === 4 || state === 5) return response;
      if (Date.now() >= deadline) {
        throw new Error('Timed out waiting for the local audio/video worker to release its resources (state ' + state + ')');
      }
      return new Promise(function(resolve) {
        global.setTimeout(resolve, 100);
      }).then(function() {
        return waitForEsplusLocalTestStop(transport, deadline);
      });
    });
  }

  global.MoonlightLocalAudioTest = {
    load: load,
    start: function(codec, settings, presentation) {
      settings = settings || {};
      if (activeEngine) return Promise.reject(new Error('A local audio test is already active'));
      var engine = settings.streamingEngine === 'WMP' ? 'ESPLUSPLAYER' : settings.streamingEngine;
      if (engine === 'EMSS')
        return load(codec).then(function(assets) { return startEmss(assets, settings); });
      if (engine === 'ESPLUSPLAYER') return startEsplus(codec, settings, presentation);
      return Promise.reject(new Error('Unsupported selected streaming engine: ' + engine));
    },
    startFromPersistedPreferences: function(codec, presentation) {
      return Promise.resolve(global.configSummaryRefreshPromise || null).then(function() {
        var settings = global.configSummarySnapshot;
        if (!settings || !settings.streamingEngine || !settings.audioPlaybackMode ||
            !settings.audioConfig || !settings.dolbyChannelLayout)
          throw new Error('The persisted streaming settings snapshot is not ready');
        return global.MoonlightLocalAudioTest.start(codec, settings, presentation);
      });
    },
    stop: function() {
      if (activeEngine === 'EMSS') {
        if (global.Module && typeof global.Module._ml_local_emss_test_stop === 'function')
          global.Module._ml_local_emss_test_stop();
        return Promise.resolve({stopping: true});
      }
      if (activeEngine === 'ESPLUSPLAYER') {
        var transport = global.ESPlusPlayerTransport;
        var lease = activeWmpLease;
        return transport.stopLocalTest().then(function(result) {
          // The native stop command only requests cancellation. Keep the WMP
          // lifecycle lease until the worker has completed its Wayland/player
          // teardown; releasing the service while that worker is still active
          // would race its cleanup.
          return waitForEsplusLocalTestStop(transport, Date.now() + 20000).then(function(status) {
            return transport.endLocalTest(lease).then(function() {
              activeEngine = null;
              activeWmpLease = null;
              return {
                engine: 'ESPLUSPLAYER',
                state: status.payload.state,
                error: typeof status.payload.error === 'string' ? status.payload.error : ''
              };
            });
          });
        }, function(error) {
          // Even if the stop command fails, release the test-owned WMP lifecycle.
          // Keep the lease intact if release itself fails so a later Close attempt
          // can retry cleanup instead of losing ownership of a live service.
          return transport.endLocalTest(lease).then(function() {
            activeEngine = null;
            activeWmpLease = null;
            throw error;
          });
        });
      }
      return Promise.resolve({stopping: false});
    },
    state: function() {
      if (activeEngine === 'EMSS') {
        var Module = global.Module;
        if (!Module || typeof Module._ml_local_emss_test_state !== 'function')
          throw new Error('EMSS local-test state API is unavailable');
        var state = Module._ml_local_emss_test_state();
        var error = emssError(Module);
        if (state === 4 || state === 5) activeEngine = null;
        return Promise.resolve({engine: activeEngine, state: state, error: error});
      }
      if (activeEngine === 'ESPLUSPLAYER') {
        return global.ESPlusPlayerTransport.localTestStatus().then(function(response) {
          if (!response || response.status !== 'ok' || !response.payload ||
              typeof response.payload.state !== 'number') {
            throw new Error('ESPlus local-test status response is invalid');
          }
          var state = response.payload.state;
          var error = typeof response.payload.error === 'string' ? response.payload.error : '';
          // Keep the WMP lifecycle lease until stop() has stopped the player and
          // endLocalTest() has released the service. A terminal playback state
          // alone does not release the auxiliary service.
          return {engine: activeEngine, state: state, error: error};
        });
      }
      return Promise.resolve({engine: null, state: 0});
    }
  };
})(window);
