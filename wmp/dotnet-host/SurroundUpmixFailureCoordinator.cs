namespace MoonlightWmpHost
{
    // A native callback is the sole completion signal for a user-issued toggle.
    // Success is valid only when the processing route confirms the requested value.
    internal static class SurroundUpmixRequestResult
    {
        internal static bool IsSuccessful(int nativeSuccess, int requestedEnabled, int appliedEnabled)
        {
            return nativeSuccess != 0 &&
                (requestedEnabled != 0) == (appliedEnabled != 0);
        }
    }
}
