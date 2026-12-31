using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Tizen.Applications;

namespace MoonlightTvAudioDiagnostics
{
    // One managed loader for the shared native reader. Both WMP and the
    // standalone EMSS diagnostic service call the same ELF implementation.
    public static class TvAudioDiagnosticsNative
    {
        private const int RTLD_NOW = 2;
        private const int BufferCapacity = 8192;
        private static readonly object Gate = new object();
        private static IntPtr _library;
        private static QueryDelegate _query;

        [DllImport("libdl.so.2", CharSet = CharSet.Ansi)]
        private static extern IntPtr dlopen(string path, int flags);
        [DllImport("libdl.so.2", CharSet = CharSet.Ansi)]
        private static extern IntPtr dlsym(IntPtr handle, string symbol);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        private delegate int QueryDelegate(
            [MarshalAs(UnmanagedType.LPStr)] StringBuilder buffer,
            UIntPtr capacity, int expectedChannels);

        private static bool EnsureLoaded()
        {
            if (_query != null) return true;
            string assemblyDirectory = Path.GetDirectoryName(typeof(TvAudioDiagnosticsNative).Assembly.Location);
            string[] candidates = {
                Path.Combine(assemblyDirectory ?? String.Empty, "res", "lib", "libmoonlight_tv_audio_diagnostics.so"),
                Path.Combine(assemblyDirectory ?? String.Empty, "..", "lib", "libmoonlight_tv_audio_diagnostics.so"),
                Path.Combine(Application.Current.DirectoryInfo.Resource, "lib", "libmoonlight_tv_audio_diagnostics.so")
            };
            string path = Array.Find(candidates, File.Exists);
            if (path == null) return false;
            _library = dlopen(path, RTLD_NOW);
            if (_library == IntPtr.Zero) return false;
            IntPtr address = dlsym(_library, "moonlight_tv_audio_diagnostics_query_json");
            if (address == IntPtr.Zero) return false;
            _query = (QueryDelegate)Marshal.GetDelegateForFunctionPointer(address, typeof(QueryDelegate));
            return true;
        }

#if DEBUG
        private static bool EnsureLoaded(out string detail)
        {
            detail = null;
            if (_query != null) return true;
            string assemblyDirectory = Path.GetDirectoryName(typeof(TvAudioDiagnosticsNative).Assembly.Location);
            string[] candidates = {
                Path.Combine(assemblyDirectory ?? String.Empty, "res", "lib", "libmoonlight_tv_audio_diagnostics.so"),
                Path.Combine(assemblyDirectory ?? String.Empty, "..", "lib", "libmoonlight_tv_audio_diagnostics.so"),
                Path.Combine(Application.Current.DirectoryInfo.Resource, "lib", "libmoonlight_tv_audio_diagnostics.so")
            };
            string path = Array.Find(candidates, File.Exists);
            if (path == null)
            {
                detail = "Native diagnostics library not found. Searched: " + String.Join("; ", candidates);
                return false;
            }
            _library = dlopen(path, RTLD_NOW);
            if (_library == IntPtr.Zero)
            {
                detail = "dlopen failed for " + path;
                return false;
            }
            IntPtr address = dlsym(_library, "moonlight_tv_audio_diagnostics_query_json");
            if (address == IntPtr.Zero)
            {
                detail = "Native diagnostics entry point not found in " + path;
                return false;
            }
            _query = (QueryDelegate)Marshal.GetDelegateForFunctionPointer(address, typeof(QueryDelegate));
            detail = "Loaded " + path;
            return true;
        }
#endif

        public static string QueryJson(int expectedChannels)
        {
            lock (Gate)
            {
                try
                {
                    if (!EnsureLoaded()) return "{}";
                    var buffer = new StringBuilder(BufferCapacity);
                    if (_query(buffer, (UIntPtr)BufferCapacity, expectedChannels) == 0)
                        return "{}";
                    return buffer.ToString();
                }
                catch { return "{}"; }
            }
        }

#if DEBUG
        public static bool TryQueryJson(int expectedChannels, out string payload, out string detail)
        {
            lock (Gate)
            {
                payload = "{}";
                try
                {
                    if (!EnsureLoaded(out detail)) return false;
                    var buffer = new StringBuilder(BufferCapacity);
                    if (_query(buffer, (UIntPtr)BufferCapacity, expectedChannels) == 0)
                    {
                        detail = "Native diagnostics query returned failure (JSON buffer unavailable or too small)";
                        return false;
                    }
                    payload = buffer.ToString();
                    detail = "Native diagnostics query completed";
                    return true;
                }
                catch (Exception ex)
                {
                    detail = ex.GetType().FullName + ": " + ex.Message;
                    return false;
                }
            }
        }
#endif
    }
}