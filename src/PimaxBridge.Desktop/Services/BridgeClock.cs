using System.Diagnostics;

namespace PimaxBridge.Desktop.Services;

internal sealed class BridgeClock
{
    private long _pendingProbe;
    private long _measuredAt;
    private long _lowerOffset;

    public long BeginProbe()
    {
        var sent = Stopwatch.GetTimestamp();
        Interlocked.Exchange(ref _pendingProbe, sent);
        return sent;
    }

    public void ObserveReply(long sent, long androidNanos, long received)
    {
        if (sent <= 0 || sent != Interlocked.CompareExchange(ref _pendingProbe, 0, sent) ||
            androidNanos <= 0 || received < sent || received - sent > Stopwatch.Frequency / 10)
            return;

        // Android sampled after the request was sent. This offset maps a capture
        // to the earliest plausible PC time, so buffering can only increase its age.
        _lowerOffset = sent - ToQpcTicks(androidNanos);
        _measuredAt = received;
    }

    public bool TryMapCapture(long androidNanos, long now, out long captureQpc)
    {
        captureQpc = 0;
        if (androidNanos <= 0 || _measuredAt == 0 || now < _measuredAt ||
            now - _measuredAt > 5 * Stopwatch.Frequency)
            return false;

        // Allow 2 ms of drift across the short lifetime of a clock measurement.
        var mapped = ToQpcTicks(androidNanos) + _lowerOffset - Stopwatch.Frequency / 500;
        if (mapped <= 0 || mapped > now || now - mapped > Stopwatch.Frequency / 4)
            return false;
        captureQpc = mapped;
        return true;
    }

    private static long ToQpcTicks(long nanos) =>
        (long)((Int128)nanos * Stopwatch.Frequency / 1_000_000_000);
}
