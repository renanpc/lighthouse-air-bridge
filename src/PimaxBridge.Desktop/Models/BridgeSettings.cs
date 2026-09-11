namespace PimaxBridge.Desktop.Models;

public sealed class BridgeSettings
{
    public string AdbPath { get; set; } = @"C:\Android\android-sdk\platform-tools\adb.exe";
    public string ExpectedSerial { get; set; } = string.Empty;
    public string LastWifiEndpoint { get; set; } = string.Empty;
    public bool PermanentAdbConfigured { get; set; }
    public RoomProfile RoomProfile { get; set; } = new();
}
