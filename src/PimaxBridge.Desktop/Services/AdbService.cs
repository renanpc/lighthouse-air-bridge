using System.Diagnostics;
using System.Net;
using System.Text.RegularExpressions;
using PimaxBridge.Desktop.Models;

namespace PimaxBridge.Desktop.Services;

public sealed partial class AdbService
{
    private const string SupportedAirlinkVersion = "1.0.0.08";
    private const string SupportedAirlinkSha256 = "adf2bc8a54e519378b2316617159744da3472dee72075ada78a24d11ee90d96b";
    private readonly string _adbPath;

    public AdbService(string adbPath)
    {
        _adbPath = ResolveAdbPath(adbPath);
    }

    public string AdbPath => _adbPath;

    public async Task<IReadOnlyList<AdbDevice>> GetDevicesAsync(CancellationToken cancellationToken = default)
    {
        var output = await RunAsync(["devices", "-l"], TimeSpan.FromSeconds(10), cancellationToken);
        return ParseDevices(output);
    }

    public async Task<AdbDevice?> FindUsbCrystalAsync(CancellationToken cancellationToken = default)
    {
        var devices = await GetDevicesAsync(cancellationToken);
        foreach (var candidate in devices.Where(device => device.IsUsb && device.State == "device"))
        {
            var model = await GetPropertyAsync(candidate.Endpoint, "ro.product.model", cancellationToken);
            if (IsCrystalModel(model))
            {
                return candidate with { Model = model };
            }
        }

        return null;
    }

    public async Task<WifiBootstrapResult> EnablePermanentWifiAdbAsync(
        string usbSerial,
        int port = 5555,
        CancellationToken cancellationToken = default)
    {
        if (usbSerial.Contains(':'))
        {
            throw new AdbException("First-time setup must target the USB connection, not an existing network endpoint.");
        }

        if (port is < 1024 or > 65535)
        {
            throw new ArgumentOutOfRangeException(nameof(port));
        }

        var state = await RunForDeviceAsync(usbSerial, ["get-state"], cancellationToken);
        if (!string.Equals(state.Trim(), "device", StringComparison.Ordinal))
        {
            throw new AdbException("The USB device is not ready. Unlock the headset and approve the computer's RSA key.");
        }

        var serial = await GetPropertyAsync(usbSerial, "ro.serialno", cancellationToken);
        var model = await GetPropertyAsync(usbSerial, "ro.product.model", cancellationToken);
        var secure = await GetPropertyAsync(usbSerial, "ro.adb.secure", cancellationToken);

        if (!IsCrystalModel(model))
        {
            throw new AdbException($"The connected device reports model '{model}', not a Pimax Crystal.");
        }

        if (!string.Equals(secure, "1", StringComparison.Ordinal))
        {
            throw new AdbException("ADB RSA authentication is disabled. Permanent network ADB will not be enabled in this unsafe state.");
        }

        var ipOutput = await RunForDeviceAsync(
            usbSerial,
            ["shell", "ip", "-4", "addr", "show", "wlan0"],
            cancellationToken);
        var ipAddress = ParseWifiAddress(ipOutput)
            ?? throw new AdbException("The headset has no IPv4 address on Wi-Fi. Connect it to the same Wi-Fi network as this PC.");

        await RunForDeviceAsync(
            usbSerial,
            ["shell", "setprop", "persist.adb.tcp.port", port.ToString()],
            cancellationToken);

        var persistentPort = await GetPropertyAsync(usbSerial, "persist.adb.tcp.port", cancellationToken);
        if (!string.Equals(persistentPort, port.ToString(), StringComparison.Ordinal))
        {
            throw new AdbException("This firmware rejected the persistent ADB TCP property. No permanent change was confirmed.");
        }

        await RunForDeviceAsync(usbSerial, ["tcpip", port.ToString()], cancellationToken);

        var endpoint = $"{ipAddress}:{port}";
        Exception? lastFailure = null;
        for (var attempt = 1; attempt <= 12; attempt++)
        {
            cancellationToken.ThrowIfCancellationRequested();
            await Task.Delay(TimeSpan.FromMilliseconds(attempt == 1 ? 1500 : 1000), cancellationToken);

            try
            {
                await ConnectAsync(endpoint, serial, cancellationToken);
                var networkSecure = await GetPropertyAsync(endpoint, "ro.adb.secure", cancellationToken);
                var networkPersistentPort = await GetPropertyAsync(endpoint, "persist.adb.tcp.port", cancellationToken);
                return new WifiBootstrapResult(
                    serial,
                    model,
                    endpoint,
                    networkSecure == "1",
                    networkPersistentPort == port.ToString(),
                    ipAddress);
            }
            catch (Exception exception) when (exception is AdbException or TimeoutException)
            {
                lastFailure = exception;
            }
        }

        throw new AdbException(
            $"The persistent property was set, but the Wi-Fi endpoint {endpoint} could not be verified. " +
            $"Keep USB connected and check the firewall/Wi-Fi network. Last error: {lastFailure?.Message}");
    }

    public async Task<AdbDevice> ConnectAsync(
        string endpoint,
        string? expectedSerial = null,
        CancellationToken cancellationToken = default)
    {
        var normalizedEndpoint = NormalizeEndpoint(endpoint);

        await RunAsync(["connect", normalizedEndpoint], TimeSpan.FromSeconds(12), cancellationToken);
        var state = await RunForDeviceAsync(normalizedEndpoint, ["get-state"], cancellationToken);
        if (!string.Equals(state.Trim(), "device", StringComparison.Ordinal))
        {
            throw new AdbException("The network device is not authorized or ready. Approve the RSA prompt inside the headset.");
        }

        var serial = await GetPropertyAsync(normalizedEndpoint, "ro.serialno", cancellationToken);
        var model = await GetPropertyAsync(normalizedEndpoint, "ro.product.model", cancellationToken);
        if (!string.IsNullOrWhiteSpace(expectedSerial) &&
            !string.Equals(serial, expectedSerial, StringComparison.OrdinalIgnoreCase))
        {
            await RunAsync(["disconnect", normalizedEndpoint], TimeSpan.FromSeconds(5), cancellationToken);
            throw new AdbException($"Refusing endpoint {normalizedEndpoint}: its device serial does not match the saved headset.");
        }

        if (!IsCrystalModel(model))
        {
            await RunAsync(["disconnect", normalizedEndpoint], TimeSpan.FromSeconds(5), cancellationToken);
            throw new AdbException($"Refusing endpoint {normalizedEndpoint}: model '{model}' is not a Pimax Crystal.");
        }

        return new AdbDevice(normalizedEndpoint, "device", null, model, null, false);
    }

    public static string NormalizeEndpoint(string endpoint)
    {
        var candidate = endpoint.Trim();
        if (!candidate.Contains(':') && HostOnlyRegex().IsMatch(candidate))
        {
            candidate += ":5555";
        }

        if (!TryValidateEndpoint(candidate, out var normalizedEndpoint))
        {
            throw new AdbException("Enter an IPv4 address or hostname. Port 5555 is used when no port is supplied.");
        }

        return normalizedEndpoint;
    }

    public Task<string> GetPropertyAsync(
        string endpoint,
        string property,
        CancellationToken cancellationToken = default) =>
        RunForDeviceAsync(endpoint, ["shell", "getprop", property], cancellationToken);

    public async Task<bool> IsBridgeCompanionInstalledAsync(
        string endpoint,
        CancellationToken cancellationToken = default)
    {
        var output = await RunForDeviceAsync(
            endpoint,
            ["shell", "pm", "path", "com.pimax.lighthousebridge"],
            cancellationToken);
        return output.Contains("package:", StringComparison.Ordinal);
    }

    public Task<string> InstallBridgeCompanionAsync(
        string endpoint,
        string apkPath,
        CancellationToken cancellationToken = default)
    {
        if (!File.Exists(apkPath)) throw new FileNotFoundException("The headset companion APK is missing.", apkPath);
        return RunAsync(["-s", endpoint, "install", "--no-streaming", "-r", apkPath], TimeSpan.FromMinutes(2), cancellationToken);
    }

    public Task<string> SendBridgeCommandAsync(
        string endpoint,
        string command,
        CancellationToken cancellationToken = default)
    {
        var allowed = new[] { "start", "prepare", "stop", "pair-left", "pair-right" };
        if (!allowed.Contains(command, StringComparer.Ordinal))
        {
            throw new ArgumentOutOfRangeException(nameof(command));
        }
        return RunForDeviceAsync(endpoint,
            ["shell", "am", "broadcast", "-a", "com.pimax.lighthousebridge.COMMAND",
                "-n", "com.pimax.lighthousebridge/.CommandReceiver", "--es", "command", command],
            cancellationToken);
    }

    public Task<string> ReadBridgeStatusAsync(
        string endpoint,
        CancellationToken cancellationToken = default) =>
        RunForDeviceAsync(endpoint,
            ["shell", "run-as", "com.pimax.lighthousebridge", "cat", "files/bridge-status.txt"],
            cancellationToken);

    public Task<string> ForwardBridgeSocketAsync(
        string endpoint,
        int localPort = 29752,
        CancellationToken cancellationToken = default) =>
        RunAsync(
            ["-s", endpoint, "forward", $"tcp:{localPort}", "localabstract:pimax.lighthousebridge.v1"],
            TimeSpan.FromSeconds(10),
            cancellationToken);

    public async Task<AirlinkAgentResult> InstallAndAttachAirlinkAgentAsync(
        string endpoint,
        string localAgentPath,
        RoomProfile roomProfile,
        CancellationToken cancellationToken = default)
    {
        if (!File.Exists(localAgentPath))
            throw new FileNotFoundException("The bundled Airlink adapter is missing.", localAgentPath);

        var packageInfo = await RunForDeviceAsync(endpoint,
            ["shell", "dumpsys", "package", "com.pimax.vrstreaming"], cancellationToken);
        var version = AirlinkVersionRegex().Match(packageInfo).Groups[1].Value;
        if (!string.Equals(version, SupportedAirlinkVersion, StringComparison.Ordinal))
            throw new AdbException($"Airlink {version} is not supported by this experimental adapter.");

        var hashOutput = await RunForDeviceAsync(endpoint,
            ["shell", "sha256sum", "/system/priv-app-vr/PimaxVrStreaming/PimaxVrStreaming.apk"], cancellationToken);
        var hash = hashOutput.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries).FirstOrDefault() ?? "";
        if (!string.Equals(hash, SupportedAirlinkSha256, StringComparison.OrdinalIgnoreCase))
            throw new AdbException("The installed Airlink build does not match the adapter's verified APK hash.");

        var processText = await RunForDeviceAsync(endpoint,
            ["shell", "pidof", "com.pimax.vrstreaming"], cancellationToken);
        if (!int.TryParse(processText.Split(' ', StringSplitOptions.RemoveEmptyEntries).FirstOrDefault(), out var processId))
            throw new AdbException("Pimax Airlink is not running on the headset. Open Airlink, then try again.");

        await UpdateAirlinkRoomProfileAsync(endpoint, roomProfile, cancellationToken);
        const string remotePath = "/data/local/tmp/libpimax_lighthouse_airlink_agent.so";
        await RunAsync(["-s", endpoint, "push", localAgentPath, remotePath], TimeSpan.FromSeconds(20), cancellationToken);
        await RunForDeviceAsync(endpoint, ["shell", "chmod", "755", remotePath], cancellationToken);
        await RunForDeviceAsync(endpoint,
            ["shell", "cmd", "activity", "attach-agent", processId.ToString(), remotePath], cancellationToken);
        return new AirlinkAgentResult(processId, version, hash);
    }

    public async Task UpdateAirlinkRoomProfileAsync(
        string endpoint,
        RoomProfile profile,
        CancellationToken cancellationToken = default)
    {
        var center = profile.CenterMeters is { Length: >= 3 } && profile.CenterMeters.Take(3).All(double.IsFinite)
            ? profile.CenterMeters
            : [0.0, 0.0, 0.0];
        var forward = profile.Forward is { Length: >= 3 } && profile.Forward.Take(3).All(double.IsFinite)
            ? profile.Forward
            : [0.0, 0.0, -1.0];
        var horizontalLength = Math.Sqrt(forward[0] * forward[0] + forward[2] * forward[2]);
        var forwardX = horizontalLength > 1e-6 ? forward[0] / horizontalLength : 0.0;
        var forwardZ = horizontalLength > 1e-6 ? forward[2] / horizontalLength : -1.0;
        var yaw = Math.Atan2(forwardX, -forwardZ);
        var floorOffset = double.IsFinite(profile.FloorHeightOffsetMeters)
            ? profile.FloorHeightOffsetMeters
            : 0.0;
        var contents = FormattableString.Invariant(
            $"1 {center[0]:R} {center[2]:R} {yaw:R} {floorOffset:R}\n");
        var localPath = Path.Combine(Path.GetTempPath(), $"pimax-room-{Guid.NewGuid():N}.txt");
        const string remoteTemporaryPath = "/data/local/tmp/pimax_lighthouse_room_profile.tmp";
        const string remotePath = "/data/local/tmp/pimax_lighthouse_room_profile.txt";
        try
        {
            await File.WriteAllTextAsync(localPath, contents, cancellationToken);
            await RunAsync(["-s", endpoint, "push", localPath, remoteTemporaryPath],
                TimeSpan.FromSeconds(15), cancellationToken);
            await RunForDeviceAsync(endpoint,
                ["shell", "mv", remoteTemporaryPath, remotePath], cancellationToken);
            await RunForDeviceAsync(endpoint,
                ["shell", "chmod", "644", remotePath], cancellationToken);
        }
        finally
        {
            try { File.Delete(localPath); } catch { }
        }
    }

    public async Task<int?> GetAirlinkProcessIdAsync(string endpoint, CancellationToken cancellationToken = default)
    {
        try
        {
            var text = await RunForDeviceAsync(endpoint,
                ["shell", "pidof", "com.pimax.vrstreaming"], cancellationToken);
            return int.TryParse(text.Split(' ', StringSplitOptions.RemoveEmptyEntries).FirstOrDefault(), out var processId)
                ? processId : null;
        }
        catch (AdbException)
        {
            return null;
        }
    }

    public static IReadOnlyList<AdbDevice> ParseDevices(string output)
    {
        var result = new List<AdbDevice>();
        foreach (var rawLine in output.Split(['\r', '\n'], StringSplitOptions.RemoveEmptyEntries))
        {
            var line = rawLine.Trim();
            if (line.StartsWith("List of devices", StringComparison.OrdinalIgnoreCase) ||
                line.StartsWith('*'))
            {
                continue;
            }

            var pieces = WhitespaceRegex().Split(line);
            if (pieces.Length < 2)
            {
                continue;
            }

            var endpoint = pieces[0];
            var state = pieces[1];
            var attributes = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            foreach (var piece in pieces.Skip(2))
            {
                var separator = piece.IndexOf(':');
                if (separator > 0)
                {
                    attributes[piece[..separator]] = piece[(separator + 1)..];
                }
            }

            result.Add(new AdbDevice(
                endpoint,
                state,
                attributes.GetValueOrDefault("product"),
                attributes.GetValueOrDefault("model"),
                attributes.GetValueOrDefault("device"),
                !endpoint.Contains(':')));
        }

        return result;
    }

    public static string? ParseWifiAddress(string output)
    {
        var match = Ipv4AddressRegex().Match(output);
        if (!match.Success || !IPAddress.TryParse(match.Groups[1].Value, out var address))
        {
            return null;
        }

        return address.AddressFamily == System.Net.Sockets.AddressFamily.InterNetwork
            ? address.ToString()
            : null;
    }

    private static bool IsCrystalModel(string model) =>
        model.Contains("Pimax", StringComparison.OrdinalIgnoreCase) &&
        model.Contains("Crystal", StringComparison.OrdinalIgnoreCase);

    private static bool TryValidateEndpoint(string endpoint, out string normalized)
    {
        normalized = endpoint.Trim();
        var match = EndpointRegex().Match(normalized);
        return match.Success && int.TryParse(match.Groups[2].Value, out var port) && port is > 0 and <= 65535;
    }

    private async Task<string> RunForDeviceAsync(
        string endpoint,
        IReadOnlyList<string> arguments,
        CancellationToken cancellationToken)
    {
        var allArguments = new List<string> { "-s", endpoint };
        allArguments.AddRange(arguments);
        return await RunAsync(allArguments, TimeSpan.FromSeconds(15), cancellationToken);
    }

    private async Task<string> RunAsync(
        IReadOnlyList<string> arguments,
        TimeSpan timeout,
        CancellationToken cancellationToken)
    {
        var startInfo = new ProcessStartInfo
        {
            FileName = _adbPath,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            CreateNoWindow = true
        };

        foreach (var argument in arguments)
        {
            startInfo.ArgumentList.Add(argument);
        }

        using var process = new Process { StartInfo = startInfo };
        if (!process.Start())
        {
            throw new AdbException("ADB could not be started.");
        }

        var stdoutTask = process.StandardOutput.ReadToEndAsync(cancellationToken);
        var stderrTask = process.StandardError.ReadToEndAsync(cancellationToken);
        using var timeoutSource = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        timeoutSource.CancelAfter(timeout);

        try
        {
            await process.WaitForExitAsync(timeoutSource.Token);
        }
        catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
        {
            try { process.Kill(true); } catch { }
            throw new TimeoutException($"ADB did not respond within {timeout.TotalSeconds:0} seconds.");
        }

        var stdout = (await stdoutTask).Trim();
        var stderr = (await stderrTask).Trim();
        var combined = string.Join(Environment.NewLine, new[] { stdout, stderr }.Where(value => !string.IsNullOrWhiteSpace(value)));

        if (process.ExitCode != 0)
        {
            throw new AdbException(string.IsNullOrWhiteSpace(combined) ? $"ADB exited with code {process.ExitCode}." : combined);
        }

        return combined;
    }

    private static string ResolveAdbPath(string configuredPath)
    {
        if (!string.IsNullOrWhiteSpace(configuredPath) && File.Exists(configuredPath))
        {
            return Path.GetFullPath(configuredPath);
        }

        var pathDirectories = (Environment.GetEnvironmentVariable("PATH") ?? string.Empty)
            .Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries);
        foreach (var directory in pathDirectories)
        {
            var candidate = Path.Combine(directory.Trim(), "adb.exe");
            if (File.Exists(candidate))
            {
                return candidate;
            }
        }

        var knownLocations = new[]
        {
            @"C:\Android\android-sdk\platform-tools\adb.exe",
            Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "Android", "Sdk", "platform-tools", "adb.exe")
        };
        foreach (var candidate in knownLocations)
        {
            if (File.Exists(candidate))
            {
                return candidate;
            }
        }

        throw new FileNotFoundException("ADB was not found. Install Android platform-tools or select adb.exe in Settings.");
    }

    [GeneratedRegex(@"\s+")]
    private static partial Regex WhitespaceRegex();

    [GeneratedRegex(@"\binet\s+([0-9]{1,3}(?:\.[0-9]{1,3}){3})/")]
    private static partial Regex Ipv4AddressRegex();

    [GeneratedRegex(@"^([A-Za-z0-9._-]+):([0-9]{1,5})$")]
    private static partial Regex EndpointRegex();

    [GeneratedRegex(@"^[A-Za-z0-9._-]+$")]
    private static partial Regex HostOnlyRegex();

    [GeneratedRegex(@"versionName=([^\s]+)")]
    private static partial Regex AirlinkVersionRegex();
}
