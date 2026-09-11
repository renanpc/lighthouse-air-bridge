namespace PimaxBridge.Desktop.Models;

public sealed record AdbDevice(
    string Endpoint,
    string State,
    string? Product,
    string? Model,
    string? DeviceName,
    bool IsUsb)
{
    public string DisplayName =>
        $"{(string.IsNullOrWhiteSpace(Model) ? "Android device" : Model.Replace('_', ' '))} — {Endpoint} ({State})";
}
