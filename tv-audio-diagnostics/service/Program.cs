using System;
using System.Threading;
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
        private MessagePort _port;

        protected override void OnCreate()
        {
            base.OnCreate();
            _port = new MessagePort(PortName, true);
            _port.MessageReceived += OnMessage;
            _port.Listen();
        }

        private static string Item(Bundle bundle, string key)
        {
            return bundle != null && bundle.Contains(key) ? bundle.GetItem<string>(key) : null;
        }

        private void OnMessage(object sender, MessageReceivedEventArgs e)
        {
            if (e == null || e.Remote == null || e.Remote.Trusted != true ||
                e.Remote.AppId != WebAppId) return;
            Bundle request = e.Message;
            string id = Item(request, "id");
            if (Item(request, "protocol") != Protocol ||
                Item(request, "command") != "query" || String.IsNullOrEmpty(id)) return;
            int channels;
            if (!Int32.TryParse(Item(request, "expectedChannels"), out channels) ||
                (channels != 6 && channels != 8)) channels = 0;
            string remotePort = e.Remote.PortName;
            ThreadPool.QueueUserWorkItem(delegate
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
                    _port.SendMessage(response, WebAppId, remotePort);
                }
                catch { }
            });
        }

        protected override void OnTerminate()
        {
            if (_port != null)
            {
                try { _port.StopListening(); } catch { }
                try { _port.Dispose(); } catch { }
                _port = null;
            }
            base.OnTerminate();
        }

        static void Main(string[] args)
        {
            var app = new App();
            app.Run(args);
            app.Exit();
        }
    }
}