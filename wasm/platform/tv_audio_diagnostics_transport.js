(function(global) {
  'use strict';
  var APP_ID = 'MoonLightS.TvAudioDiagnostics';
  var PORT_NAME = 'MoonlightTvAudioDiagnosticsControl';
  var PROTOCOL = 'moonlight-tv-audio-diagnostics/1';
  var REPLY_PORT = 'MoonlightTvAudioDiagnosticsReply';
  var localPort = null;
  var remotePort = null;
  var listenerId = null;
  var connectPromise = null;
  var nextId = 0;
  var pending = Object.create(null);

  function makeError(message) { return new Error(message); }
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
    if (message.protocol !== PROTOCOL || message.type !== 'response') return;
    var id = String(message.id || '');
    var request = pending[id];
    if (!request) return;
    delete pending[id];
    global.clearTimeout(request.timeoutId);
    if (message.status !== 'ok') {
      request.reject(makeError('TV audio diagnostics service rejected the request'));
      return;
    }
    try {
      var payload = JSON.parse(message.payload || '{}');
      request.resolve({status:'ok', payload:payload});
    } catch (error) {
      request.reject(makeError('TV audio diagnostics service returned invalid JSON'));
    }
  }
  function resetConnection() {
    if (localPort && listenerId !== null) {
      try { localPort.removeMessagePortListener(listenerId); } catch (error) {}
    }
    if (localPort) {
      try { localPort.close(); } catch (error) {}
    }
    localPort = null;
    remotePort = null;
    listenerId = null;
    connectPromise = null;
  }
  function connect() {
    if (remotePort && localPort) return Promise.resolve(true);
    if (connectPromise) return connectPromise;
    connectPromise = new Promise(function(resolve, reject) {
      if (!global.tizen || !tizen.application ||
          typeof tizen.application.launch !== 'function' ||
          !tizen.messageport ||
          typeof tizen.messageport.requestTrustedLocalMessagePort !== 'function' ||
          typeof tizen.messageport.requestTrustedRemoteMessagePort !== 'function') {
        reject(makeError('Tizen MessagePort and application APIs are unavailable'));
        return;
      }
      try {
        localPort = tizen.messageport.requestTrustedLocalMessagePort(REPLY_PORT);
        if (!localPort) throw makeError('Trusted local diagnostics reply port is unavailable');
        listenerId = localPort.addMessagePortListener(handleMessage);
        tizen.application.launch(APP_ID, function() {
          var attempts = 0;
          function openRemotePort() {
            attempts++;
            try {
              var candidate = tizen.messageport.requestTrustedRemoteMessagePort(APP_ID, PORT_NAME);
              if (!candidate || candidate.isTrusted !== true)
                throw makeError('Trusted diagnostics service port is unavailable');
              remotePort = candidate;
              resolve(true);
            } catch (error) {
              if (attempts >= 40) {
                resetConnection();
                reject(makeError('TV audio diagnostics service did not publish its port'));
                return;
              }
              global.setTimeout(openRemotePort, 100);
            }
          }
          openRemotePort();
        }, function(error) {
          resetConnection();
          reject(makeError('Could not launch TV audio diagnostics service: ' +
            (error && error.message ? error.message : String(error))));
        });
      } catch (error) {
        resetConnection();
        reject(error);
      }
    });
    return connectPromise;
  }
  function query(expectedChannels) {
    return connect().then(function() {
      var id = String(++nextId);
      return new Promise(function(resolve, reject) {
        var timeoutId = global.setTimeout(function() {
          delete pending[id];
          reject(makeError('TV audio diagnostics request timed out'));
        }, 5000);
        pending[id] = {resolve:resolve, reject:reject, timeoutId:timeoutId};
        try {
          remotePort.sendMessage([
            {key:'protocol', value:PROTOCOL},
            {key:'command', value:'query'},
            {key:'id', value:id},
            {key:'expectedChannels', value:String(expectedChannels || 0)}
          ], localPort);
        } catch (error) {
          delete pending[id];
          global.clearTimeout(timeoutId);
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
