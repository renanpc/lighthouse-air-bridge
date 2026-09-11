namespace PimaxBridge.Desktop.Models;

public sealed record WifiBootstrapResult(
    string Serial,
    string Model,
    string Endpoint,
    bool SecureAdb,
    bool Persistent,
    string IpAddress);
