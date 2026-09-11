namespace PimaxBridge.Desktop.Models;

public sealed record BridgeStreamStats(
    bool Connected,
    long LeftPackets,
    long RightPackets,
    long HmdPackets,
    long LeftPoses,
    long RightPoses,
    long HmdPoses,
    long LeftInputs,
    long RightInputs,
    int LastSequence,
    DateTimeOffset? LastPacketAt,
    string ProtocolDescription);
