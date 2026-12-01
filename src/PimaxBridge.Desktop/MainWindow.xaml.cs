using System.Globalization;
using System.Diagnostics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using PimaxBridge.Desktop.Models;
using PimaxBridge.Desktop.Services;

namespace PimaxBridge.Desktop;

public partial class MainWindow : Window
{
    private readonly SettingsStore _settingsStore = new();
    private readonly CancellationTokenSource _lifetime = new();
    private readonly BridgeSharedMemoryPublisher _sharedMemory = new();
    private BridgeSettings _settings = new();
    private AdbService? _adb;
    private BridgePacketClient? _bridgeClient;
    private string? _connectedEndpoint;
    private bool _busy;
    private volatile TrackedPose? _latestHeadsetPose;

    public MainWindow()
    {
        InitializeComponent();
        Loaded += WindowLoaded;
        Closed += async (_, _) =>
        {
            _lifetime.Cancel();
            if (_bridgeClient is not null) await _bridgeClient.DisposeAsync();
            _sharedMemory.Dispose();
        };
    }

    private async void WindowLoaded(object sender, RoutedEventArgs e)
    {
        try
        {
            _settings = await _settingsStore.LoadAsync(_lifetime.Token);
            AdbPathTextBox.Text = _settings.AdbPath;
            WifiEndpointTextBox.Text = _settings.LastWifiEndpoint;
            LoadRoomProfileIntoControls();
            _sharedMemory.PublishRoomProfile(_settings.RoomProfile);
            _adb = new AdbService(_settings.AdbPath);
            AdbPathTextBox.Text = _adb.AdbPath;
            AppendActivity("Desktop application started.");
            await RefreshDevicesAsync();

            if (_settings.PermanentAdbConfigured && !string.IsNullOrWhiteSpace(_settings.LastWifiEndpoint))
            {
                await ConnectWifiAsync(showFailureDialog: false);
                if (_connectedEndpoint is not null && Environment.GetCommandLineArgs().Any(
                        argument => string.Equals(argument, "--auto-start", StringComparison.OrdinalIgnoreCase)))
                {
                    AppendActivity("Automatic hardware start requested by the desktop launch command.");
                    await StartBridgeAsync();
                }
            }
        }
        catch (Exception exception)
        {
            SetStatus("Setup needed", "#D29922");
            AppendActivity($"Startup warning: {exception.Message}");
            MessageBox.Show(this, exception.Message, "Pimax Lighthouse Bridge", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    private async void RefreshDevicesClicked(object sender, RoutedEventArgs e) => await RefreshDevicesAsync();

    private async Task RefreshDevicesAsync()
    {
        if (_busy)
        {
            return;
        }

        try
        {
            SetBusy(true);
            EnsureAdbService();
            var devices = await _adb!.GetDevicesAsync(_lifetime.Token);
            var usbDevices = devices.Where(device => device.IsUsb).ToList();
            UsbDeviceCombo.ItemsSource = usbDevices;

            var crystal = await _adb.FindUsbCrystalAsync(_lifetime.Token);
            if (crystal is not null)
            {
                UsbDeviceCombo.SelectedItem = usbDevices.FirstOrDefault(device => device.Endpoint == crystal.Endpoint);
                SetStatus("Crystal connected by USB", "#2F81F7");
                ConnectionDetailsText.Text = $"Detected {crystal.Model?.Replace('_', ' ')} at USB serial {crystal.Endpoint}.";
                AppendActivity($"Found Crystal USB connection: {crystal.Endpoint}.");
            }
            else if (devices.Any(device => !device.IsUsb && device.State == "device"))
            {
                SetStatus("Wireless device available", "#3FB950");
            }
            else
            {
                SetStatus("Connect headset", "#D29922");
                ConnectionDetailsText.Text = "No authorized Pimax Crystal USB connection was found.";
            }
        }
        catch (Exception exception)
        {
            SetStatus("ADB unavailable", "#F85149");
            AppendActivity($"Refresh failed: {exception.Message}");
        }
        finally
        {
            SetBusy(false);
            UpdateBootstrapButton();
        }
    }

    private void UsbSelectionChanged(object sender, SelectionChangedEventArgs e) => UpdateBootstrapButton();
    private void BootstrapRequirementChanged(object sender, RoutedEventArgs e) => UpdateBootstrapButton();

    private async void EnablePermanentAdbClicked(object sender, RoutedEventArgs e)
    {
        if (_busy || UsbDeviceCombo.SelectedItem is not AdbDevice device || !device.IsUsb)
        {
            return;
        }

        var confirmation = MessageBox.Show(
            this,
            "Enable secure ADB on TCP port 5555 after every normal headset boot?\n\n" +
            "Only use this on a trusted private network. Do not expose port 5555 through your router.",
            "Enable permanent ADB over Wi-Fi",
            MessageBoxButton.YesNo,
            MessageBoxImage.Warning);
        if (confirmation != MessageBoxResult.Yes)
        {
            return;
        }

        try
        {
            SetBusy(true);
            SetStatus("Enabling Wi-Fi ADB…", "#2F81F7");
            EnsureAdbService();
            AppendActivity($"Starting permanent Wi-Fi ADB setup through USB {device.Endpoint}.");

            var result = await _adb!.EnablePermanentWifiAdbAsync(device.Endpoint, 5555, _lifetime.Token);
            if (!result.SecureAdb || !result.Persistent)
            {
                throw new AdbException("The endpoint connected, but its security or persistence verification failed.");
            }

            _settings.AdbPath = _adb.AdbPath;
            _settings.ExpectedSerial = result.Serial;
            _settings.LastWifiEndpoint = result.Endpoint;
            _settings.PermanentAdbConfigured = true;
            _connectedEndpoint = result.Endpoint;
            WifiEndpointTextBox.Text = result.Endpoint;
            await _settingsStore.SaveAsync(_settings, _lifetime.Token);

            SetStatus("Connected over Wi-Fi", "#3FB950");
            ConnectionDetailsText.Text =
                $"{result.Model.Replace('_', ' ')} verified at {result.Endpoint}. " +
                "Persistent port 5555 and RSA authentication are enabled.";
            AppendActivity($"Permanent Wi-Fi ADB verified at {result.Endpoint}; serial identity matched.");
            await RefreshBridgeStateAsync();
            MessageBox.Show(
                this,
                $"Wireless ADB is ready at {result.Endpoint}.\n\nNormal reboots should no longer require the USB cable.",
                "Setup complete",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
        }
        catch (Exception exception)
        {
            SetStatus("Setup failed", "#F85149");
            AppendActivity($"Permanent Wi-Fi ADB setup failed: {exception.Message}");
            MessageBox.Show(this, exception.Message, "Setup failed", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        finally
        {
            SetBusy(false);
            UpdateBootstrapButton();
        }
    }

    private async void ConnectWifiClicked(object sender, RoutedEventArgs e) => await ConnectWifiAsync(showFailureDialog: true);

    private async Task ConnectWifiAsync(bool showFailureDialog)
    {
        if (_busy)
        {
            return;
        }

        try
        {
            SetBusy(true);
            EnsureAdbService();
            var endpoint = WifiEndpointTextBox.Text.Trim();
            SetStatus("Connecting over Wi-Fi…", "#2F81F7");
            var savedSerial = string.IsNullOrWhiteSpace(_settings.ExpectedSerial) ? null : _settings.ExpectedSerial;
            var device = await _adb!.ConnectAsync(endpoint, savedSerial, _lifetime.Token);
            var normalizedEndpoint = device.Endpoint;
            var actualSerial = (await _adb.GetPropertyAsync(normalizedEndpoint, "ro.serialno", _lifetime.Token)).Trim();
            var secure = await _adb.GetPropertyAsync(normalizedEndpoint, "ro.adb.secure", _lifetime.Token);
            var persistentPort = await _adb.GetPropertyAsync(normalizedEndpoint, "persist.adb.tcp.port", _lifetime.Token);
            if (secure.Trim() != "1")
            {
                throw new AdbException("The headset reports that ADB RSA authentication is disabled. Connection was not accepted.");
            }

            _settings.AdbPath = _adb.AdbPath;
            _settings.ExpectedSerial = actualSerial;
            _settings.LastWifiEndpoint = normalizedEndpoint;
            _settings.PermanentAdbConfigured = persistentPort.Trim() == "5555";
            _connectedEndpoint = normalizedEndpoint;
            WifiEndpointTextBox.Text = normalizedEndpoint;
            await _settingsStore.SaveAsync(_settings, _lifetime.Token);

            SetStatus("Connected over Wi-Fi", "#3FB950");
            ConnectionDetailsText.Text =
                $"{device.Model?.Replace('_', ' ')} verified at {normalizedEndpoint}. " +
                $"Persistent ADB: {(_settings.PermanentAdbConfigured ? "enabled" : "not confirmed")}.";
            AppendActivity(
                savedSerial is null
                    ? $"Connected securely to Crystal at {normalizedEndpoint} and saved serial {actualSerial} as trusted."
                    : $"Connected securely to the saved Crystal at {normalizedEndpoint}.");
            try
            {
                await EnsureCompanionAvailableAsync(normalizedEndpoint);
            }
            catch (Exception exception)
            {
                BridgeHardwareStatusText.Text = $"Connected, but companion recovery failed: {exception.Message}";
                AppendActivity($"Companion auto-restore failed: {exception.Message}");
            }
            await RefreshBridgeStateAsync();
        }
        catch (Exception exception)
        {
            _connectedEndpoint = null;
            SetStatus("Wireless connection failed", "#F85149");
            AppendActivity($"Wi-Fi connection failed: {exception.Message}");
            if (showFailureDialog)
            {
                MessageBox.Show(this, exception.Message, "Connection failed", MessageBoxButton.OK, MessageBoxImage.Error);
            }
        }
        finally
        {
            SetBusy(false);
            UpdateBootstrapButton();
        }
    }

    private async void InstallCompanionClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            SetBusy(true);
            EnsureAdbService();
            var endpoint = RequireConnectedEndpoint();
            var apkPath = Path.Combine(AppContext.BaseDirectory, "Headset", "PimaxLighthouseBridge.apk");
            if (await _adb!.IsBridgeCompanionInstalledAsync(endpoint, _lifetime.Token))
            {
                if (await _adb.TryBackupBridgeCalibrationAsync(
                        endpoint, _settingsStore.CalibrationBackupPath, _lifetime.Token))
                {
                    AppendActivity("Saved the current Lighthouse calibration before updating the companion.");
                }
                await DisconnectBridgeClientAsync();
                await StopAndVerifyRouteAsync(endpoint);
            }
            AppendActivity("Installing the Lighthouse companion on the headset.");
            await _adb.InstallBridgeCompanionAsync(endpoint, apkPath, _lifetime.Token);
            await StopAndVerifyRouteAsync(endpoint);
            BridgeHardwareStatusText.Text = "Headset companion installed; normal Pimax USB route verified. Start the hardware when ready.";
            AppendActivity("Headset companion installation completed and its USB route was normalized.");
        }
        catch (Exception exception)
        {
            BridgeHardwareStatusText.Text = exception.Message;
            AppendActivity($"Companion installation failed: {exception.Message}");
        }
        finally
        {
            SetBusy(false);
            await RefreshBridgeStateAsync();
        }
    }

    private async void StartBridgeClicked(object sender, RoutedEventArgs e) => await StartBridgeAsync();

    private async Task StartBridgeAsync()
    {
        try
        {
            SetBusy(true);
            EnsureAdbService();
            var endpoint = RequireConnectedEndpoint();
            if (!await _adb!.IsBridgeCompanionInstalledAsync(endpoint, _lifetime.Token))
            {
                await EnsureCompanionAvailableAsync(endpoint);
            }
            if (!await _adb.IsBridgeCompanionInstalledAsync(endpoint, _lifetime.Token))
            {
                throw new InvalidOperationException("The headset companion could not be restored. Use Install or update, then try again.");
            }

            await _adb.SendBridgeCommandAsync(endpoint, "start", _lifetime.Token);
            await Task.Delay(700, _lifetime.Token);
            var initialStatus = await _adb.ReadBridgeStatusAsync(endpoint, _lifetime.Token);
            var coldBootPreparation = initialStatus.Contains("Devices: 0/2 Watchman, 0/1 LHR", StringComparison.Ordinal);
            if (coldBootPreparation)
            {
                await _adb.SendBridgeCommandAsync(endpoint, "prepare", _lifetime.Token);
                AppendActivity("Prepared Lighthouse USB after a cold boot. Airlink will disconnect once; reconnect it normally.");
                await Task.Delay(1500, _lifetime.Token);
            }
            await _adb.ForwardBridgeSocketAsync(endpoint, 29752, _lifetime.Token);
            await ConnectPacketClientAsync();
            BridgeHardwareStatusText.Text = coldBootPreparation
                ? "Lighthouse USB was prepared after a cold boot. Reconnect Airlink, then keep both Index controllers awake."
                : "Starting. Approve any Valve USB access prompts; three devices should become ready.";
            AppendActivity("Started the headset hardware session and connected its private packet stream.");
            AppendActivity("The retired in-headset Airlink adapter was not attached; OpenXR integration now runs on Windows.");
            await Task.Delay(800, _lifetime.Token);
            await RefreshBridgeStateAsync();
            if (await _adb.TryBackupBridgeCalibrationAsync(
                    endpoint, _settingsStore.CalibrationBackupPath, _lifetime.Token))
            {
                AppendActivity("Saved a PC-side backup of the Lighthouse calibration.");
            }
        }
        catch (Exception exception)
        {
            BridgeHardwareStatusText.Text = exception.Message;
            AppendActivity($"Bridge start failed: {exception.Message}");
        }
        finally
        {
            SetBusy(false);
        }
    }

    private async void StopBridgeClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            SetBusy(true);
            EnsureAdbService();
            var endpoint = RequireConnectedEndpoint();
            try
            {
                await StopAndVerifyRouteAsync(endpoint);
            }
            finally
            {
                await DisconnectBridgeClientAsync();
            }
            await Task.Delay(700, _lifetime.Token);
            AppendActivity("Stopped the bridge and verified restoration of the normal Pimax USB route.");
            await RefreshBridgeStateAsync();
        }
        catch (Exception exception)
        {
            BridgeHardwareStatusText.Text = exception.Message;
            AppendActivity($"Bridge stop failed: {exception.Message}");
        }
        finally
        {
            SetBusy(false);
        }
    }

    private async Task StopAndVerifyRouteAsync(string endpoint)
    {
        await _adb!.SendBridgeCommandAsync(endpoint, "stop", _lifetime.Token);
        await Task.Delay(700, _lifetime.Token);
        var status = await _adb.ReadBridgeStatusAsync(endpoint, _lifetime.Token);
        if (!status.StartsWith("Faceplate route: normal", StringComparison.Ordinal))
        {
            throw new InvalidOperationException(
                $"The headset did not confirm restoration of its normal USB route. Status: {status.Replace('\n', ' ')}");
        }
    }

    private async Task DisconnectBridgeClientAsync()
    {
        if (_bridgeClient is not null)
        {
            await _bridgeClient.DisposeAsync();
            _bridgeClient = null;
        }
        _sharedMemory.SetConnected(false);
        _latestHeadsetPose = null;
        PacketStreamText.Text = "Packet stream: disconnected";
    }

    private async void RefreshBridgeClicked(object sender, RoutedEventArgs e) => await RefreshBridgeStateAsync();

    private async void PairLeftClicked(object sender, RoutedEventArgs e) => await PairControllerAsync("left");
    private async void PairRightClicked(object sender, RoutedEventArgs e) => await PairControllerAsync("right");

    private async Task PairControllerAsync(string role)
    {
        try
        {
            EnsureAdbService();
            await _adb!.SendBridgeCommandAsync(RequireConnectedEndpoint(), $"pair-{role}", _lifetime.Token);
            AppendActivity($"Opened the 30-second {role} controller pairing window.");
            await Task.Delay(300, _lifetime.Token);
            await RefreshBridgeStateAsync();
        }
        catch (Exception exception)
        {
            BridgeHardwareStatusText.Text = exception.Message;
        }
    }

    private async Task RefreshBridgeStateAsync()
    {
        if (_adb is null || string.IsNullOrWhiteSpace(_connectedEndpoint))
        {
            BridgeHardwareStatusText.Text = "Connect to the headset over Wi-Fi to check the companion.";
            UpdateBridgeButtons();
            return;
        }

        try
        {
            var installed = await _adb.IsBridgeCompanionInstalledAsync(_connectedEndpoint, _lifetime.Token);
            if (!installed)
            {
                BridgeHardwareStatusText.Text = "Headset companion is not installed.";
                PairLeftButton.IsEnabled = false;
                PairRightButton.IsEnabled = false;
                return;
            }

            var status = await _adb.ReadBridgeStatusAsync(_connectedEndpoint, _lifetime.Token);
            BridgeHardwareStatusText.Text = status;
            var radiosReady = status.Contains("Devices: 2/2 Watchman", StringComparison.Ordinal);
            PairLeftButton.IsEnabled = radiosReady && !_busy;
            PairRightButton.IsEnabled = radiosReady && !_busy;
        }
        catch (Exception exception)
        {
            BridgeHardwareStatusText.Text = $"Companion installed; status is not available yet. {exception.Message}";
        }
        finally
        {
            UpdateBridgeButtons();
        }
    }

    private async Task ConnectPacketClientAsync()
    {
        await DisconnectBridgeClientAsync();
        var client = new BridgePacketClient();
        _bridgeClient = client;
        client.StatsChanged += stats =>
        {
            _sharedMemory.SetConnected(stats.Connected);
            Dispatcher.InvokeAsync(() =>
            {
                if (_bridgeClient != client) return;
                var age = stats.LastPacketAt is null
                    ? "no controller reports yet"
                    : $"last report {(DateTimeOffset.Now - stats.LastPacketAt.Value).TotalMilliseconds:0} ms ago";
                PacketStreamText.Text =
                    $"Tracking stream: {(stats.Connected ? "connected" : "disconnected")} — " +
                    $"poses left {stats.LeftPoses:N0}, right {stats.RightPoses:N0}, headset {stats.HmdPoses:N0}; " +
                    $"inputs left {stats.LeftInputs:N0}, right {stats.RightInputs:N0}; {age}.";
            });
        };
        client.PoseReceived += pose =>
        {
            _sharedMemory.PublishPose(pose);
            if (pose.Device != TrackedDevice.Headset) return;
            var firstPose = _latestHeadsetPose is null;
            _latestHeadsetPose = pose;
            if (!firstPose) return;
            Dispatcher.InvokeAsync(() =>
            {
                if (_bridgeClient != client) return;
                CaptureFloorButton.IsEnabled = true;
                CaptureCenterButton.IsEnabled = true;
                RecenterButton.IsEnabled = true;
            });
        };
        client.Disconnected += exception => Dispatcher.InvokeAsync(() =>
        {
            if (_bridgeClient != client) return;
            _latestHeadsetPose = null;
            PacketStreamText.Text = $"Packet stream disconnected: {exception.Message}";
        });
        await client.ConnectAsync(29752, _lifetime.Token);
    }

    private async Task EnsureCompanionAvailableAsync(string endpoint)
    {
        if (_adb is null || await _adb.IsBridgeCompanionInstalledAsync(endpoint, _lifetime.Token))
        {
            if (_adb is not null && await _adb.TryBackupBridgeCalibrationAsync(
                    endpoint, _settingsStore.CalibrationBackupPath, _lifetime.Token))
            {
                AppendActivity("Refreshed the PC-side Lighthouse calibration backup.");
            }
            return;
        }

        var apkPath = Path.Combine(AppContext.BaseDirectory, "Headset", "PimaxLighthouseBridge.apk");
        if (!File.Exists(apkPath))
        {
            BridgeHardwareStatusText.Text = "The companion is missing from the headset and this desktop build has no bundled APK.";
            AppendActivity("Companion auto-restore was skipped because the bundled APK is missing.");
            return;
        }

        AppendActivity("The companion was removed by the headset reboot; reinstalling the bundled copy.");
        await _adb.InstallBridgeCompanionAsync(endpoint, apkPath, _lifetime.Token);
        await StopAndVerifyRouteAsync(endpoint);
        var restored = await _adb.TryRestoreBridgeCalibrationAsync(
            endpoint, _settingsStore.CalibrationBackupPath, _lifetime.Token);
        AppendActivity(restored
            ? "Companion restored with the saved Lighthouse calibration."
            : "Companion restored; no valid PC-side calibration backup was available.");
    }

    private string RequireConnectedEndpoint() =>
        !string.IsNullOrWhiteSpace(_connectedEndpoint)
            ? _connectedEndpoint
            : throw new InvalidOperationException("Connect to the headset over Wi-Fi first.");

    private async void SaveRoomProfileClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            if (!TryReadDouble(EyeHeightTextBox.Text, out var eyeHeight) || eyeHeight is < 0.5 or > 2.5)
            {
                throw new InvalidOperationException("Eye height must be between 0.50 and 2.50 metres.");
            }

            if (!TryReadDouble(FloorOffsetTextBox.Text, out var floorOffset) || floorOffset is < -2.0 or > 2.0)
            {
                throw new InvalidOperationException("Floor adjustment must be between −2.00 and +2.00 metres.");
            }

            if (string.IsNullOrWhiteSpace(ProfileNameTextBox.Text))
            {
                throw new InvalidOperationException("Enter a room profile name.");
            }

            _settings.RoomProfile.DisplayName = ProfileNameTextBox.Text.Trim();
            _settings.RoomProfile.EyeHeightMeters = eyeHeight;
            _settings.RoomProfile.FloorHeightOffsetMeters = floorOffset;
            _settings.RoomProfile.ModifiedAt = DateTimeOffset.UtcNow;
            await _settingsStore.SaveAsync(_settings, _lifetime.Token);
            _sharedMemory.PublishRoomProfile(_settings.RoomProfile);
            RoomSaveStatusText.Text = $"Saved {DateTime.Now:t}";
            AppendActivity($"Saved room profile '{_settings.RoomProfile.DisplayName}' for the Windows OpenXR bridge.");
        }
        catch (Exception exception)
        {
            RoomSaveStatusText.Text = exception.Message;
        }
    }

    private void CaptureFloorClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            var pose = RequireFreshHeadsetPose();
            if (!TryReadDouble(EyeHeightTextBox.Text, out var eyeHeight) || eyeHeight is < 0.5 or > 2.5)
                throw new InvalidOperationException("Eye height must be between 0.50 and 2.50 metres.");
            _settings.RoomProfile.FloorHeightOffsetMeters = eyeHeight - pose.Y;
            FloorOffsetTextBox.Text = _settings.RoomProfile.FloorHeightOffsetMeters
                .ToString("0.000", CultureInfo.InvariantCulture);
            RoomSaveStatusText.Text = "Floor captured; save the profile to keep it.";
        }
        catch (Exception exception)
        {
            RoomSaveStatusText.Text = exception.Message;
        }
    }

    private void CaptureCenterClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            var pose = RequireFreshHeadsetPose();
            _settings.RoomProfile.CenterMeters = [pose.X, 0.0, pose.Z];
            _settings.RoomProfile.Forward = RoomPoseTransform.ForwardFromPose(pose);
            CenterValueText.Text = $"Center: {FormatVector(_settings.RoomProfile.CenterMeters)} m";
            ForwardValueText.Text = $"Forward: {FormatVector(_settings.RoomProfile.Forward)}";
            RoomSaveStatusText.Text = "Center and forward captured; save the profile to keep them.";
        }
        catch (Exception exception)
        {
            RoomSaveStatusText.Text = exception.Message;
        }
    }

    private TrackedPose RequireFreshHeadsetPose()
    {
        var pose = _latestHeadsetPose
            ?? throw new InvalidOperationException("No Lighthouse headset pose has arrived yet.");
        if (pose.CaptureQpc <= 0 || Stopwatch.GetElapsedTime(pose.CaptureQpc) > TimeSpan.FromMilliseconds(250))
            throw new InvalidOperationException("The headset pose is stale. Check Lighthouse visibility and try again.");
        return RoomPoseTransform.FromLighthouseCoordinates(pose);
    }

    private void DecreaseFloorClicked(object sender, RoutedEventArgs e) => AdjustFloor(-0.01);
    private void IncreaseFloorClicked(object sender, RoutedEventArgs e) => AdjustFloor(0.01);

    private void AdjustFloor(double delta)
    {
        if (!TryReadDouble(FloorOffsetTextBox.Text, out var current))
        {
            current = 0;
        }
        FloorOffsetTextBox.Text = (current + delta).ToString("0.00", CultureInfo.InvariantCulture);
    }

    private void LoadRoomProfileIntoControls()
    {
        var profile = _settings.RoomProfile ?? new RoomProfile();
        _settings.RoomProfile = profile;
        ProfileNameTextBox.Text = profile.DisplayName;
        EyeHeightTextBox.Text = profile.EyeHeightMeters.ToString("0.00", CultureInfo.InvariantCulture);
        FloorOffsetTextBox.Text = profile.FloorHeightOffsetMeters.ToString("0.00", CultureInfo.InvariantCulture);
        CenterValueText.Text = $"Center: {FormatVector(profile.CenterMeters)} m";
        ForwardValueText.Text = $"Forward: {FormatVector(profile.Forward)}";
    }

    private void EnsureAdbService()
    {
        var configuredPath = AdbPathTextBox.Text.Trim();
        if (_adb is null || !string.Equals(_adb.AdbPath, configuredPath, StringComparison.OrdinalIgnoreCase))
        {
            _adb = new AdbService(configuredPath);
        }
    }

    private void SetBusy(bool busy)
    {
        _busy = busy;
        RefreshDevicesButton.IsEnabled = !busy;
        ConnectWifiButton.IsEnabled = !busy;
        UsbDeviceCombo.IsEnabled = !busy;
        NetworkSecurityAcknowledgement.IsEnabled = !busy;
        Mouse.OverrideCursor = busy ? System.Windows.Input.Cursors.Wait : null;
        UpdateBridgeButtons();
    }

    private void UpdateBootstrapButton()
    {
        EnablePermanentAdbButton.IsEnabled =
            !_busy &&
            NetworkSecurityAcknowledgement.IsChecked == true &&
            UsbDeviceCombo.SelectedItem is AdbDevice { IsUsb: true, State: "device" };
    }

    private void UpdateBridgeButtons()
    {
        var connected = !string.IsNullOrWhiteSpace(_connectedEndpoint);
        InstallCompanionButton.IsEnabled = connected && !_busy;
        StartBridgeButton.IsEnabled = connected && !_busy;
        StopBridgeButton.IsEnabled = connected && !_busy;
        RefreshBridgeButton.IsEnabled = connected && !_busy;
        if (_busy)
        {
            PairLeftButton.IsEnabled = false;
            PairRightButton.IsEnabled = false;
        }
    }

    private void SetStatus(string text, string color)
    {
        StatusText.Text = text;
        StatusBadge.Background = (SolidColorBrush)new BrushConverter().ConvertFromString(color)!;
    }

    private void AppendActivity(string message)
    {
        ActivityLogTextBox.AppendText($"[{DateTime.Now:HH:mm:ss}] {message}{Environment.NewLine}");
        ActivityLogTextBox.ScrollToEnd();
    }

    private static bool TryReadDouble(string text, out double value) =>
        (double.TryParse(text, NumberStyles.Float, CultureInfo.CurrentCulture, out value) ||
         double.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out value)) &&
        double.IsFinite(value);

    private static string FormatVector(IReadOnlyList<double> values) =>
        values.Count >= 3
            ? $"{values[0]:0.000}, {values[1]:0.000}, {values[2]:0.000}"
            : "invalid";
}
