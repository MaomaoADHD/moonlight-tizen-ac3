using System;
using System.Threading;
using Tizen.Applications;
using Tizen.Applications.Messages;
using MoonlightTvAudioDiagnostics;

namespace MoonlightWmpHost
{
    // Separate Tizen service application for WebApp/EMSS diagnostics.
    // It never initializes the WMP engine or any playback component.
    internal static class TvAudioDiagnosticsService
    {
        private const string WebAppId = "MoonLightS.MoonlightWasm";
        private const string Protocol = "moonlight-tv-audio-diagnostics/1";
        private const string PortName = "MoonlightTvAudioDiagnosticsControl";
        private static readonly object Gate = new object();
        private static MessagePort _port;

        internal static void Start()
        {
            lock (Gate)
            {
                if (_port != null) return;
                _port = new MessagePort(PortName, true);
                _port.MessageReceived += OnMessage;
                _port.Listen();
            }
        }

        internal static void Shutdown()
        {
            lock (Gate)
            {
                if (_port == null) return;
                try { _port.StopListening(); } catch { }
                try { _port.Dispose(); } catch { }
                _port = null;
            }
        }

        private static string Item(Bundle bundle, string key)
        {
            return bundle != null && bundle.Contains(key)
                ? bundle.GetItem<string>(key) : null;
        }

        private static void OnMessage(object sender, MessageReceivedEventArgs e)
        {
            if (e == null || e.Remote == null || e.Remote.Trusted != true ||
                e.Remote.AppId != WebAppId) return;
            Bundle request = e.Message;
            string id = Item(request, "id");
            if (Item(request, "protocol") != Protocol ||
                Item(request, "command") != "query" ||
                String.IsNullOrEmpty(id)) return;
            int channels;
            if (!Int32.TryParse(Item(request, "expectedChannels"), out channels) ||
                (channels != 6 && channels != 8)) channels = 0;
            string remotePort = e.Remote.PortName;
            ThreadPool.QueueUserWorkItem(delegate(object state)
            {
                string payload = TvAudioDiagnosticsNative.QueryJson(channels);
                try
                {
                    var response = new Bundle();
                    response.AddItem("protocol", Protocol);
                    response.AddItem("id", id);
                    response.AddItem("type", "response");
                    response.AddItem("status", "ok");
                    response.AddItem("payload", payload);
                    lock (Gate)
                    {
                        if (_port != null) _port.Send(response, WebAppId, remotePort, true);
                    }
                }
                catch { }
            });
        }
    }
}