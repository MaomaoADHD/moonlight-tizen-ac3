using System;
using System.Collections.Generic;
using System.Threading;
using MoonlightWmpHost;

namespace MoonlightWmpHost
{
    // The test harness exercises only the injected cache-flush policy; it does
    // not execute the device-specific logging or ARM syscalls.
    internal static class Log
    {
        internal static void Trace(string message) { }
        internal static void Info(string message) { }
        internal static void Error(string message) { }
    }
}

internal static class Program
{
    private static int _assertions;

    private static void Check(bool condition, string message)
    {
        _assertions++;
        if (!condition) throw new Exception("FAIL: " + message);
    }

    private static void TestRequestResult()
    {
        Check(SurroundUpmixRequestResult.IsSuccessful(1, 1, 1),
            "an acknowledged enable request succeeds");
        Check(SurroundUpmixRequestResult.IsSuccessful(1, 0, 0),
            "an acknowledged disable request succeeds");
        Check(!SurroundUpmixRequestResult.IsSuccessful(0, 1, 1),
            "a rejected native operation cannot update the cache");
        Check(!SurroundUpmixRequestResult.IsSuccessful(1, 0, 1),
            "a mismatched applied state cannot be reported as success");
        Check(!SurroundUpmixRequestResult.IsSuccessful(1, 1, 0),
            "a failed-to-enable operation cannot be reported as success");
    }

    private static void TestCacheFlushRecovery()
    {
        int prepares = 0;
        int calls = 0;
        ManualLoader.FlushWithRecovery(
            delegate { calls++; return calls == 1 ? -1 : 0; },
            delegate { return 14; },
            delegate { prepares++; });
        Check(calls == 2 && prepares == 2,
            "EFAULT triggers a fresh page preparation and one retry");

        prepares = 0;
        calls = 0;
        bool failed = false;
        try
        {
            ManualLoader.FlushWithRecovery(
                delegate { calls++; return -1; },
                delegate { return 14; },
                delegate { prepares++; });
        }
        catch (InvalidOperationException ex)
        {
            failed = ex.Message == "cacheflush failed: errno 14";
        }
        Check(failed, "persistent EFAULT is surfaced after bounded retries");
        Check(calls == 3 && prepares == 3,
            "persistent EFAULT is limited to three attempts");

        prepares = 0;
        calls = 0;
        failed = false;
        try
        {
            ManualLoader.FlushWithRecovery(
                delegate { calls++; return -1; },
                delegate { return 22; },
                delegate { prepares++; });
        }
        catch (InvalidOperationException ex)
        {
            failed = ex.Message == "cacheflush failed: errno 22";
        }
        Check(failed, "non-EFAULT errors are preserved");
        Check(calls == 1 && prepares == 1,
            "non-EFAULT errors are not retried");

        prepares = 0;
        calls = 0;
        ManualLoader.FlushWithRecovery(
            delegate { calls++; return 0; },
            delegate { return 0; },
            delegate { prepares++; });
        Check(calls == 1 && prepares == 1,
            "successful cache flush does not retry");
    }

    private static int Main()
    {
        TestRequestResult();
        TestCacheFlushRecovery();
        Console.WriteLine("PASS: " + _assertions + " host request-result assertions");
        return 0;
    }
}
