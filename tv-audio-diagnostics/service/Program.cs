using System;
using System.IO;
using System.Text;
using System.Threading;
using System.Diagnostics;
using System.Globalization;
using Tizen.Applications;
using Tizen.Applications.Messages;
using MoonlightTvAudioDiagnostics;

namespace MoonlightTvAudioDiagnosticsService
{
    internal sealed class App : ServiceApplication
    {
        private const string WebAppId = "MoonLightS.MoonlightWasm";
        private const string Protocol = "moonlight-tv-audio-diagnostics/1";
        private const string PortName = "MoonlightTvAudioDiagnosticsControl";
        private readonly object _gate = new object();
        private MessagePort _port;
#if DEBUG
        private const long MaxLogBytes = 2 * 1024 * 1024;
        private static readonly object LogGate = new object();
        private static string _logPath;
        private static string _activeSession;
#endif

        [Conditional("DEBUG")]
        private static void DebugError(string message)
        {
#if DEBUG
            Tizen.Log.Error("TV_AUDIO_DIAGNOSTICS", message);
#endif
        }

        [Conditional("DEBUG")]
        private static void DebugLog(string message)
        {
#if DEBUG
            string line = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture) +
                " pid=" + Process.GetCurrentProcess().Id.ToString(CultureInfo.InvariantCulture) +
                " " + message + Environment.NewLine;
            lock (LogGate)
            {
                try
                {
                    if (String.IsNullOrEmpty(_logPath))
                        throw new InvalidOperationException("Diagnostic log path is not initialized");
                    Directory.CreateDirectory(Path.GetDirectoryName(_logPath));
                    FileInfo info = new FileInfo(_logPath);
                    if (info.Exists && info.Length + Encoding.UTF8.GetByteCount(line) > MaxLogBytes)
                        File.WriteAllText(_logPath,
                            "=== Earlier diagnostic log truncated at 2 MiB ===" + Environment.NewLine,
                            Encoding.UTF8);
                    using (var stream = new FileStream(_logPath, FileMode.Append,
                        FileAccess.Write, FileShare.Read))
                    {
                        byte[] bytes = Encoding.UTF8.GetBytes(line);
                        stream.Write(bytes, 0, bytes.Length);
                        stream.Flush();
                    }
                }
                catch (Exception ex)
                {
                    DebugError("TV audio diagnostics persistent log write failed: " + ex);
                }
            }
#endif
        }

        [Conditional("DEBUG")]
        private static void InitializeDebugLogStorage()
        {
#if DEBUG
            try
            {
                string dataDirectory = Application.Current.DirectoryInfo.Data;
                if (String.IsNullOrEmpty(dataDirectory))
                    throw new InvalidOperationException("Tizen returned an empty application data directory");
                string directory = Path.Combine(dataDirectory, "audio-diagnostics");
                Directory.CreateDirectory(directory);
                _logPath = Path.Combine(directory, "audio-diag.log");
            }
            catch (Exception ex)
            {
                _logPath = null;
                DebugError("TV audio diagnostics persistent log path initialization failed: " + ex);
            }
#endif
        }

        [Conditional("DEBUG")]
        private static void BeginDebugSession(string sessionId, int channels)
        {
#if DEBUG
            lock (LogGate)
            {
                try
                {
                    string dataDirectory = Application.Current.DirectoryInfo.Data;
                    if (String.IsNullOrEmpty(dataDirectory))
                        throw new InvalidOperationException("Tizen returned an empty application data directory");
                    string directory = Path.Combine(dataDirectory, "audio-diagnostics");
                    Directory.CreateDirectory(directory);
                    _logPath = Path.Combine(directory, "audio-diag.log");
                    File.WriteAllText(_logPath,
                        "=== TV audio diagnostics session " + sessionId +
                        " utc=" + DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture) +
                        " pid=" + Process.GetCurrentProcess().Id.ToString(CultureInfo.InvariantCulture) +
                        " expectedChannels=" + channels.ToString(CultureInfo.InvariantCulture) +
                        " ===" + Environment.NewLine, Encoding.UTF8);
                    _activeSession = sessionId;
                }
                catch (Exception ex)
                {
                    _logPath = null;
                    DebugError("TV audio diagnostics persistent log initialization failed: " + ex);
                }
            }
#endif
        }

#if DEBUG
        private static void DebugLogJsonField(string payload, string key)
        {
            string marker = "\"" + key + "\":";
            int start = payload == null ? -1 : payload.IndexOf(marker, StringComparison.Ordinal);
            string value = "<missing>";
            if (start >= 0)
            {
                start += marker.Length;
                int end = payload.IndexOf(',', start);
                int objectEnd = payload.IndexOf('}', start);
                if (end < 0 || (objectEnd >= 0 && objectEnd < end)) end = objectEnd;
                if (end < 0) end = payload.Length;
                value = payload.Substring(start, end - start).Trim();
            }
            string availability = value == "null" || value == "<missing>"
                ? "unavailable-or-rejected" : "read";
            DebugLog("native key read key=" + key + " status=" + availability + " value=" + value);
        }

        private static void DebugLogTvSidReadings(string payload)
        {
            DebugLogJsonField(payload, "tvSidAudioOutOptical");
            DebugLogJsonField(payload, "tvSidOptical");
            DebugLogJsonField(payload, "tvSidAudioOut");
        }
#endif

        protected override void OnCreate()
        {
            base.OnCreate();
            InitializeDebugLogStorage();
            DebugLog("service OnCreate entered");
            try
            {
                _port = new MessagePort(PortName, true);
                _port.MessageReceived += OnMessage;
                _port.Listen();
                DebugLog("control MessagePort listening name=" + PortName);
            }
            catch (Exception ex)
            {
                DebugLog("control MessagePort initialization failed: " + ex);
                DebugError("TV audio diagnostics MessagePort initialization failed: " + ex);
                throw;
            }
        }

        private static string Item(Bundle bundle, string key)
        {
            return bundle != null && bundle.Contains(key)
                ? bundle.GetItem<string>(key) : null;
        }

        private void OnMessage(object sender, MessageReceivedEventArgs e)
        {
            if (e == null || e.Remote == null)
            {
                DebugLog("message rejected: missing remote metadata");
                return;
            }
            if (e.Remote.Trusted != true || e.Remote.AppId != WebAppId)
            {
                DebugLog("message rejected: untrusted caller appId=" + e.Remote.AppId +
                    " trusted=" + e.Remote.Trusted);
                return;
            }

            Bundle request = e.Message;
            string id = Item(request, "id");
#if DEBUG
            string sessionId = Item(request, "sessionId");
#endif
            if (Item(request, "protocol") != Protocol ||
                Item(request, "command") != "query" ||
                String.IsNullOrEmpty(id))
            {
                DebugLog("message rejected: invalid protocol/command/request id=" + (id ?? "<null>"));
                return;
            }
#if DEBUG
            if (String.IsNullOrEmpty(sessionId))
            {
                DebugLog("message rejected: missing debug session id request=" + id);
                return;
            }
#endif

            int channels;
            if (!Int32.TryParse(Item(request, "expectedChannels"), out channels) ||
                (channels != 6 && channels != 8)) channels = 0;
            string remotePort = e.Remote.PortName;
#if DEBUG
            lock (_gate)
            {
                if (_activeSession != sessionId)
                    BeginDebugSession(sessionId, channels);
            }
#endif
#if DEBUG
            DebugLog("request accepted id=" + id + " session=" + sessionId +
                " expectedChannels=" + channels + " remotePort=" + remotePort);
#endif

            try
            {
                bool queued = ThreadPool.QueueUserWorkItem(delegate(object state)
                {
                    string payload;
#if DEBUG
                    string detail;
                    bool nativeOk = TvAudioDiagnosticsNative.TryQueryJson(channels, out payload, out detail);
                    DebugLog("native query " + (nativeOk ? "completed" : "failed") +
                        " id=" + id + " session=" + sessionId + " detail=" + detail +
                        " payload=" + payload);
                    DebugLogTvSidReadings(payload);
#else
                    payload = TvAudioDiagnosticsNative.QueryJson(channels);
#endif
                    try
                    {
                        var response = new Bundle();
                        response.AddItem("protocol", Protocol);
                        response.AddItem("id", id);
                        response.AddItem("type", "response");
                        response.AddItem("status", "ok");
                        response.AddItem("payload", payload);
                        lock (_gate)
                        {
                            if (_port == null)
                                throw new InvalidOperationException("Control MessagePort is unavailable during response");
                            _port.Send(response, WebAppId, remotePort, true);
                        }
#if DEBUG
                        DebugLog("response sent id=" + id + " session=" + sessionId +
                            " nativeOk=" + nativeOk);
#endif
                    }
                    catch (Exception ex)
                    {
#if DEBUG
                        DebugLog("response send failed id=" + id + " session=" + sessionId + " error=" + ex);
#endif
                        DebugError("TV audio diagnostics response send failed: " + ex);
                    }
                });
                if (!queued)
                {
#if DEBUG
                    DebugLog("native query worker was not queued id=" + id + " session=" + sessionId);
#endif
                    DebugError("TV audio diagnostics worker was not queued for request " + id);
                }
            }
            catch (Exception ex)
            {
#if DEBUG
                DebugLog("native query worker scheduling failed id=" + id + " session=" + sessionId +
                    " error=" + ex);
#endif
                DebugError("TV audio diagnostics worker scheduling failed: " + ex);
            }
        }

        protected override void OnTerminate()
        {
            DebugLog("service OnTerminate entered");
            lock (_gate)
            {
                if (_port != null)
                {
                    try { _port.StopListening(); }
                    catch (Exception ex) { DebugLog("MessagePort StopListening failed: " + ex); }
                    try { _port.Dispose(); }
                    catch (Exception ex) { DebugLog("MessagePort Dispose failed: " + ex); }
                    _port = null;
                }
            }
            DebugLog("service OnTerminate completed");
            base.OnTerminate();
        }

        private static void Main(string[] args)
        {
            var app = new App();
            try
            {
                app.Run(args);
#if DEBUG
                if (!String.IsNullOrEmpty(_logPath))
                    DebugLog("ServiceApplication.Run returned");
#endif
            }
            catch (Exception ex)
            {
#if DEBUG
                if (!String.IsNullOrEmpty(_logPath))
                    DebugLog("ServiceApplication.Run threw: " + ex);
#endif
                DebugError("TV audio diagnostics service terminated with exception: " + ex);
                throw;
            }
        }
    }
}