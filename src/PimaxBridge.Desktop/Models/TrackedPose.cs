namespace PimaxBridge.Desktop.Models;

public enum TrackedDevice
{
    Unknown = 0,
    LeftController = 1,
    RightController = 2,
    Headset = 3
}

public sealed record TrackedPose(
    TrackedDevice Device,
    long LighthouseTimecode,
    long ReceivedMonotonicNanos,
    double X,
    double Y,
    double Z,
    double Qw,
    double Qx,
    double Qy,
    double Qz,
    DateTimeOffset ReceivedAt,
    long CaptureQpc = 0);
