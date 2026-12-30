(function(global) {
  'use strict';
  var APP_ID = 'MoonLightS.TvAudioDiagnostics';
  var PORT_NAME = 'MoonlightTvAudioDiagnosticsControl';
  var PROTOCOL = 'moonlight-tv-audio-diagnostics/1';
  var REPLY_PORT = 'MoonlightTvAudioDiagnosticsReply';
  var LAUNCH_TIMEOUT_MS = 5000;
  var PORT_POLL_INTERVAL_MS = 100;
  var PORT_POLL_ATTEMPTS = 40;
  var REQUEST_TIMEOUT_MS = 5000;
  var localPort = null;
  var remotePort = null;
  var listenerId = null;
  var connectPromise = null;
  var launchTimeoutId = null;
  var connectionGeneration = 0;
  var nextId = 0;
  var pending = Object.create(null);

  function errorText(error) {
    if (error && error.message) return String(error.message);
    try { return String(error); } catch (ignored) { return 'Unknown error'; }
  }
  function debugLog(event, details) {
    if (typeof DEBUG_MODE !== 'undefined' && DEBUG_MODE === true &&
        global.console && typeof global.console.debug === 'function') {
      global.console.debug('[TV audio diagnostics transport]', event, details || {});
    }
  }
  function makeError(message) { return new Error(message); }
  function clearLaunchTimeout() {
    if (launchTimeoutId !== null) {
      global.clearTimeout(launchTimeoutId);
      launchTimeoutId = null;
    }
  }
  function readMessage(items) {
    var result = {};
    if (!Array.isArray(items)) return result;
    items.forEach(function(item) {
      if (item && typeof item.key === 'string') result[item.key] = item.value;
    });
    return result;
  }
  function handleMessage(items) {
    var message = readMessage(items);
    if (message.protocol !== PROTOCOL || message.type !== 'response') {
      debugLog('unexpected message received', {
        protocol:message.protocol, type:message.type, hasItems:Array.isArray(items)
      });
      return;
    }
    var id = String(message.id || '');
    var request = pending[id];
    if (!request) {
      debugLog('response has no matching pending request', {requestId:id});
      return;
    }
    delete pending[id];
    global.clearTimeout(request.timeoutId);
    if (message.status !== 'ok') {
      debugLog('service rejected request', {requestId:id, status:message.status});
      request.reject(makeError('TV audio diagnostics service rejected the request: ' +
        String(message.status)));
      return;
    }
    try {
      var payload = JSON.parse(message.payload || '{}');
      if (!payload || typeof payload !== 'object' || Array.isArray(payload))
        throw makeError('Response payload is not an object');
      debugLog('service response received', {requestId:id, payload:payload});
      request.resolve({status:'ok', payload:payload});
    } catch (error) {
      debugLog('service response payload is invalid', {
        requestId:id, error:errorText(error), payload:message.payload
      });
      request.reject(makeError('TV audio diagnostics service returned invalid JSON: ' +
        errorText(error)));
    }
  }
  function resetConnection() {
    clearLaunchTimeout();
    if (localPort && listenerId !== null) {
      try { localPort.removeMessagePortListener(listenerId); }
      catch (error) {
        debugLog('reply listener cleanup failed', {error:errorText(error)});
      }
    }
    if (localPort) {
      try { localPort.close(); }
      catch (error) {
        debugLog('local reply port cleanup failed', {error:errorText(error)});
      }
    }
    localPort = null;
    remotePort = null;
    listenerId = null;
    connectPromise = null;
    connectionGeneration++;
  }
  function connect() {
    if (remotePort && localPort) return Promise.resolve(true);
    if (connectPromise) return connectPromise;
    var attempt = ++connectionGeneration;
    connectPromise = new Promise(function(resolve, reject) {
      if (!global.tizen || !global.tizen.application ||
          typeof global.tizen.application.launch !== 'function' ||
          !global.tizen.messageport ||
          typeof global.tizen.messageport.requestTrustedLocalMessagePort !== 'function' ||
          typeof global.tizen.messageport.requestTrustedRemoteMessagePort !== 'function') {
        var unavailable = makeError('Tizen MessagePort and application APIs are unavailable');
        debugLog('required Tizen APIs unavailable', {error:errorText(unavailable)});
        reject(unavailable);
        return;
      }

      function failConnection(event, error, details) {
        if (attempt !== connectionGeneration) return;
        var info = details || {};
        info.error = errorText(error);
        debugLog(event, info);
        resetConnection();
        reject(error instanceof Error ? error : makeError(errorText(error)));
      }

      try {
        debugLog('creating trusted local reply port', {replyPort:REPLY_PORT});
        localPort = global.tizen.messageport.requestTrustedLocalMessagePort(REPLY_PORT);
        if (!localPort) throw makeError('Trusted local diagnostics reply port is unavailable');
        listenerId = localPort.addMessagePortListener(handleMessage);
        debugLog('trusted local reply port ready', {replyPort:REPLY_PORT, listenerId:listenerId});

        launchTimeoutId = global.setTimeout(function() {
          launchTimeoutId = null;
          failConnection('application launch timed out', makeError(
            'TV audio diagnostics service launch timed out'), {
              appId:APP_ID, timeoutMs:LAUNCH_TIMEOUT_MS
            });
        }, LAUNCH_TIMEOUT_MS);
        debugLog('application launch requested', {appId:APP_ID, timeoutMs:LAUNCH_TIMEOUT_MS});
        global.tizen.application.launch(APP_ID, function() {
          if (attempt !== connectionGeneration) {
            debugLog('late application launch success ignored', {appId:APP_ID});
            return;
          }
          clearLaunchTimeout();
          debugLog('application launch callback succeeded', {appId:APP_ID});
          var attempts = 0;
          var lastPortError = null;
          function openRemotePort() {
            if (attempt !== connectionGeneration) return;
            attempts++;
            try {
              var candidate = global.tizen.messageport.requestTrustedRemoteMessagePort(APP_ID, PORT_NAME);
              if (!candidate || candidate.isTrusted !== true)
                throw makeError('Trusted diagnostics service port is unavailable');
              remotePort = candidate;
              debugLog('trusted remote service port connected', {
                appId:APP_ID, portName:PORT_NAME, attempts:attempts
              });
              resolve(true);
            } catch (error) {
              lastPortError = errorText(error);
              if (attempts >= PORT_POLL_ATTEMPTS) {
                failConnection('service port publication timed out', makeError(
                  'TV audio diagnostics service did not publish its port'), {
                    appId:APP_ID, portName:PORT_NAME, attempts:attempts,
                    pollIntervalMs:PORT_POLL_INTERVAL_MS, lastPortError:lastPortError
                  });
                return;
              }
              try {
                global.setTimeout(openRemotePort, PORT_POLL_INTERVAL_MS);
              } catch (scheduleError) {
                failConnection('service port retry scheduling failed', scheduleError, {
                  appId:APP_ID, portName:PORT_NAME, attempts:attempts,
                  lastPortError:lastPortError
                });
              }
            }
          }
          openRemotePort();
        }, function(error) {
          if (attempt !== connectionGeneration) {
            debugLog('late application launch error ignored', {
              appId:APP_ID, launchError:errorText(error)
            });
            return;
          }
          failConnection('application launch callback reported an error', makeError(
            'Could not launch TV audio diagnostics service: ' + errorText(error)), {
              appId:APP_ID, launchError:errorText(error)
            });
        });
      } catch (error) {
        failConnection('connection setup or application launch threw', error, {appId:APP_ID});
      }
    });
    return connectPromise;
  }
  function query(expectedChannels, sessionToken) {
    return connect().then(function() {
      var id = String(++nextId);
      return new Promise(function(resolve, reject) {
        var timeoutId;
        try {
          timeoutId = global.setTimeout(function() {
            delete pending[id];
            debugLog('service response timed out', {
              requestId:id, expectedChannels:expectedChannels, timeoutMs:REQUEST_TIMEOUT_MS
            });
            reject(makeError('TV audio diagnostics request timed out'));
          }, REQUEST_TIMEOUT_MS);
        } catch (error) {
          debugLog('service response timeout could not be scheduled', {
            requestId:id, expectedChannels:expectedChannels, error:errorText(error)
          });
          reject(error);
          return;
        }
        pending[id] = {resolve:resolve, reject:reject, timeoutId:timeoutId};
        try {
          debugLog('sending service request', {requestId:id, expectedChannels:expectedChannels});
          var message = [
            {key:'protocol', value:PROTOCOL},
            {key:'command', value:'query'},
            {key:'id', value:id},
            {key:'expectedChannels', value:String(expectedChannels || 0)}
          ];
          if (typeof DEBUG_MODE !== 'undefined' && DEBUG_MODE === true)
            message.push({key:'sessionId', value:String(new Date().getTime()) + '-' + String(sessionToken || id)});
          remotePort.sendMessage(message, localPort);
        } catch (error) {
          delete pending[id];
          global.clearTimeout(timeoutId);
          debugLog('sending service request failed', {
            requestId:id, expectedChannels:expectedChannels, error:errorText(error)
          });
          reject(error);
        }
      });
    }).catch(function(error) {
      resetConnection();
      throw error;
    });
  }
  global.MoonlightTvAudioDiagnosticsTransport = {
    getTvAudioDiagnostics: query
  };
})(window);
