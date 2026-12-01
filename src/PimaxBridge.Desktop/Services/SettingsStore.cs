using System.Text.Json;
using PimaxBridge.Desktop.Models;

namespace PimaxBridge.Desktop.Services;

public sealed class SettingsStore
{
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase
    };

    private readonly string _directory = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "PimaxLighthouseBridge");

    public string SettingsPath => Path.Combine(_directory, "settings.json");
    public string RoomProfilePath => Path.Combine(_directory, "room-profile.json");
    public string CalibrationBackupPath => Path.Combine(_directory, "libsurvive-config.backup.json");

    public async Task<BridgeSettings> LoadAsync(CancellationToken cancellationToken = default)
    {
        if (!File.Exists(SettingsPath))
        {
            return new BridgeSettings();
        }

        await using var stream = File.OpenRead(SettingsPath);
        return await JsonSerializer.DeserializeAsync<BridgeSettings>(stream, JsonOptions, cancellationToken)
            ?? new BridgeSettings();
    }

    public async Task SaveAsync(BridgeSettings settings, CancellationToken cancellationToken = default)
    {
        Directory.CreateDirectory(_directory);
        settings.RoomProfile.ModifiedAt = DateTimeOffset.UtcNow;
        await WriteAtomicallyAsync(SettingsPath, settings, cancellationToken);
        await WriteAtomicallyAsync(RoomProfilePath, settings.RoomProfile, cancellationToken);
    }

    private static async Task WriteAtomicallyAsync<T>(string path, T value, CancellationToken cancellationToken)
    {
        var temporaryPath = path + ".new";
        await using (var stream = new FileStream(temporaryPath, FileMode.Create, FileAccess.Write, FileShare.None))
        {
            await JsonSerializer.SerializeAsync(stream, value, JsonOptions, cancellationToken);
            await stream.FlushAsync(cancellationToken);
        }

        File.Move(temporaryPath, path, true);
    }
}
