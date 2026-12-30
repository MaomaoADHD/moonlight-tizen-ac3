using MoonlightTvAudioDiagnostics;

namespace MoonlightWmpHost
{
    // Compatibility adapter retained at the WMP host boundary. The actual
    // firmware reads live in the shared native library used by both services.
    internal static class TvAudioNativeDiagnostics
    {
        public static string QueryJson(int expectedChannels)
        {
            return TvAudioDiagnosticsNative.QueryJson(expectedChannels);
        }
    }
}