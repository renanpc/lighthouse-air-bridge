using PimaxBridge.Desktop.Services;
using PimaxBridge.Desktop.Models;
using System.Buffers.Binary;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Text;

var failures = new List<string>();

void Check(bool condition, string description)
{
    if (condition)
    {
        Console.WriteLine($"PASS  {description}");
    }
    else
    {
        Console.WriteLine($"FAIL  {description}");
        failures.Add(description);
    }
}

const string fixture = """
List of devices attached
bf18c368 device product:kona model:Pimax_Crystal device:kona transport_id:4
192.168.50.242:5555 device product:kona model:Pimax_Crystal device:kona transport_id:5
offline-device offline transport_id:6
""";

var parsed = AdbService.ParseDevices(fixture);
Check(parsed.Count == 3, "ADB device list count");
Check(parsed[0].IsUsb && parsed[0].Endpoint == "bf18c368", "USB transport recognition");
Check(!parsed[1].IsUsb && parsed[1].Endpoint == "192.168.50.242:5555", "TCP transport recognition");
Check(parsed[1].Model == "Pimax_Crystal", "ADB model parsing");
Check(parsed[2].State == "offline", "offline state parsing");

const string addressFixture = """
10: wlan0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500
    inet 192.168.50.242/24 brd 192.168.50.255 scope global wlan0
""";
Check(AdbService.ParseWifiAddress(addressFixture) == "192.168.50.242", "Wi-Fi IPv4 parsing");
Check(AdbService.ParseWifiAddress("wlan0: DOWN") is null, "missing Wi-Fi address rejection");
Check(AdbService.NormalizeEndpoint("192.168.50.242") == "192.168.50.242:5555", "default port normalization");
Check(AdbService.NormalizeEndpoint("192.168.50.242:5566") == "192.168.50.242:5566", "explicit port preservation");
var stopCommand = AdbService.BuildBridgeCommandArguments("stop");
Check(stopCommand.Contains("0x20") && stopCommand.Contains("com.pimax.lighthousebridge/.CommandReceiver") &&
      stopCommand[^1] == "stop", "bridge commands include freshly installed companion packages");
try
{
    AdbService.NormalizeEndpoint("not a valid endpoint");
    Check(false, "invalid endpoint rejection");
}
catch (AdbException)
{
    Check(true, "invalid endpoint rejection");
}

var posePayload = new byte[64];
var poseOffset = 0;
void PutLong(long value)
{
    BinaryPrimitives.WriteInt64BigEndian(posePayload.AsSpan(poseOffset, 8), value);
    poseOffset += 8;
}
void PutDouble(double value) => PutLong(BitConverter.DoubleToInt64Bits(value));
PutLong(123456789);
foreach (var value in new[] { 1.0, 2.0, 3.0, 1.0, 0.0, 0.0, 0.0 }) PutDouble(value);
var parsedPose = BridgePacketClient.ParsePose(3, 987654321, posePayload);
Check(parsedPose.Device == TrackedDevice.Headset && parsedPose.LighthouseTimecode == 123456789,
    "tracked pose identity and timecode parsing");
Check(parsedPose.X == 1.0 && parsedPose.Y == 2.0 && parsedPose.Z == 3.0 && parsedPose.Qw == 1.0,
    "tracked pose numeric parsing");
var identityForward = RoomPoseTransform.ForwardFromPose(parsedPose);
Check(Math.Abs(identityForward[0]) < 1e-9 && Math.Abs(identityForward[2] + 1.0) < 1e-9,
    "headset forward-vector extraction");
var transformedPose = RoomPoseTransform.Apply(parsedPose, new RoomProfile
{
    CenterMeters = [1.0, 0.0, 2.0],
    Forward = [1.0, 0.0, 0.0],
    FloorHeightOffsetMeters = 0.5
});
Check(Math.Abs(transformedPose.X - 1.0) < 1e-9 && Math.Abs(transformedPose.Y - 2.5) < 1e-9 &&
      Math.Abs(transformedPose.Z) < 1e-9, "room center, yaw, and floor transform");

var captured = RoomPoseTransform.FromLighthouseCoordinates(parsedPose with
{
    X = 0.3, Y = -0.5, Z = 1.7, Qw = Math.Sqrt(0.5), Qx = Math.Sqrt(0.5)
});
var capturedForward = RoomPoseTransform.ForwardFromPose(captured);
Check(captured.X == 0.3 && captured.Y == 1.7 && captured.Z == 0.5 &&
      Math.Abs(capturedForward[2] + 1) < 1e-9,
    "room capture converts Lighthouse height, center and orientation to Y-up");

// Exercise the real packet reader over loopback, including the clock request and
// a pose delayed in transport rather than merely delayed in the Android queue.
var listener = new TcpListener(IPAddress.Loopback, 0);
listener.Start();
try
{
    using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(5));
    await using var packetClient = new BridgePacketClient();
    var firstPose = new TaskCompletionSource<TrackedPose>(TaskCreationOptions.RunContinuationsAsynchronously);
    packetClient.PoseReceived += pose => firstPose.TrySetResult(pose);
    packetClient.Disconnected += error => firstPose.TrySetException(error);
    await packetClient.ConnectAsync(((IPEndPoint)listener.LocalEndpoint).Port, deadline.Token);
    using var peer = await listener.AcceptTcpClientAsync(deadline.Token);
    peer.NoDelay = true;
    await using var stream = peer.GetStream();
    const long androidNow = 50_000_000_000;
    async Task SendFrame(byte type, long captureNanos, byte[] payload)
    {
        var frame = new byte[22 + payload.Length];
        BinaryPrimitives.WriteUInt32BigEndian(frame, 0x504C4842);
        frame[4] = 1;
        frame[5] = type;
        frame[6] = 3;
        BinaryPrimitives.WriteInt64BigEndian(frame.AsSpan(12), captureNanos);
        BinaryPrimitives.WriteUInt16BigEndian(frame.AsSpan(20), (ushort)payload.Length);
        payload.CopyTo(frame, 22);
        await stream.WriteAsync(frame, deadline.Token);
    }

    await SendFrame(1, androidNow, Encoding.UTF8.GetBytes("""{"clockSync":true}"""));
    var probe = new byte[8];
    await stream.ReadExactlyAsync(probe, deadline.Token);
    await SendFrame(5, androidNow, probe);
    await SendFrame(3, androidNow - 1_000_000_000, posePayload);
    await SendFrame(3, androidNow, posePayload);
    var fresh = await firstPose.Task.WaitAsync(deadline.Token);
    Check(fresh.ReceivedMonotonicNanos == androidNow && fresh.CaptureQpc > 0,
        "clock probe maps fresh capture and discards buffered old pose");
}
finally
{
    listener.Stop();
}

var mappingName = $@"Local\PimaxLighthouseAirBridge.test.{Guid.NewGuid():N}";
using (var publisher = new BridgeSharedMemoryPublisher(mappingName))
{
    publisher.SetConnected(true);
    publisher.PublishPose(parsedPose with { Device = TrackedDevice.LeftController });
    var unsynced = BridgeSharedMemoryPublisher.ReadStableSnapshot(mappingName);
    Check(BinaryPrimitives.ReadUInt32LittleEndian(unsynced.AsSpan(64)) == 0,
        "shared snapshot rejects poses without a mapped capture time");
    var captureQpc = Stopwatch.GetTimestamp() - Stopwatch.Frequency / 10;
    publisher.PublishPose(parsedPose with { Device = TrackedDevice.LeftController, CaptureQpc = captureQpc });
    publisher.PublishRoomProfile(new RoomProfile
    {
        CenterMeters = [4.0, 5.0, 6.0],
        Forward = [1.0, 0.0, 0.0],
        FloorHeightOffsetMeters = 0.25,
        ModifiedAt = DateTimeOffset.FromUnixTimeMilliseconds(1234)
    });
    var snapshot = BridgeSharedMemoryPublisher.ReadStableSnapshot(mappingName);
    Check(BinaryPrimitives.ReadUInt32LittleEndian(snapshot) == BridgeSharedMemoryPublisher.Magic,
        "shared snapshot magic");
    Check(BinaryPrimitives.ReadUInt16LittleEndian(snapshot.AsSpan(4)) == BridgeSharedMemoryPublisher.Version &&
          BinaryPrimitives.ReadUInt16LittleEndian(snapshot.AsSpan(6)) == BridgeSharedMemoryPublisher.SnapshotSize,
        "shared snapshot version and size");
    Check((BinaryPrimitives.ReadUInt32LittleEndian(snapshot.AsSpan(12)) & 3U) == 3U,
        "shared snapshot enabled and connected flags");
    Check((BinaryPrimitives.ReadUInt32LittleEndian(snapshot.AsSpan(64)) & 1U) == 1U &&
          Math.Abs(BitConverter.ToDouble(snapshot, 96) - 1.0) < 1e-9 &&
          BinaryPrimitives.ReadInt64LittleEndian(snapshot.AsSpan(88)) == captureQpc,
        "shared snapshot controller pose and freshness clock");
    Check(Math.Abs(BitConverter.ToDouble(snapshot, 328) - 4.0) < 1e-9 &&
          Math.Abs(BitConverter.ToDouble(snapshot, 376) - 0.25) < 1e-9,
        "shared snapshot room profile");
    publisher.SetConnected(false);
    publisher.SetConnected(true);
    var reconnected = BridgeSharedMemoryPublisher.ReadStableSnapshot(mappingName);
    Check(BinaryPrimitives.ReadUInt32LittleEndian(reconnected.AsSpan(64)) == 0 &&
          BinaryPrimitives.ReadInt64LittleEndian(reconnected.AsSpan(32)) !=
              BinaryPrimitives.ReadInt64LittleEndian(snapshot.AsSpan(32)),
        "reconnect clears previous poses and starts a new alignment epoch");
}

if (args.Length == 3)
{
    var adbPath = args[0];
    var endpoint = args[1];
    var expectedSerial = args[2];
    try
    {
        var adb = new AdbService(adbPath);
        var device = await adb.ConnectAsync(endpoint, expectedSerial);
        var secure = (await adb.GetPropertyAsync(endpoint, "ro.adb.secure")).Trim();
        var persistentPort = (await adb.GetPropertyAsync(endpoint, "persist.adb.tcp.port")).Trim();
        Check(device.State == "device", "live Crystal Wi-Fi connection");
        Check(device.Model?.Contains("Crystal", StringComparison.OrdinalIgnoreCase) == true, "live Crystal model validation");
        Check(secure == "1", "live ADB RSA authentication");
        Check(persistentPort == "5555", "live persistent TCP property");

        var companionInstalled = await adb.IsBridgeCompanionInstalledAsync(endpoint);
        Check(companionInstalled, "live headset companion installation");
        if (companionInstalled)
        {
            var bridgeStatus = await adb.ReadBridgeStatusAsync(endpoint);
            Check(bridgeStatus.Contains("Devices: 2/2 Watchman", StringComparison.Ordinal),
                "live Watchman receiver access");
            await adb.ForwardBridgeSocketAsync(endpoint);
            await using var packetClient = new BridgePacketClient();
            var handshake = new TaskCompletionSource<BridgeStreamStats>(TaskCreationOptions.RunContinuationsAsynchronously);
            var allPoses = new TaskCompletionSource<BridgeStreamStats>(TaskCreationOptions.RunContinuationsAsynchronously);
            packetClient.StatsChanged += stats =>
            {
                if (stats.ProtocolDescription.StartsWith("PLHB v1", StringComparison.Ordinal))
                    handshake.TrySetResult(stats);
                if (stats.HmdPoses > 0 && stats.LeftPoses > 0 && stats.RightPoses > 0)
                    allPoses.TrySetResult(stats);
            };
            await packetClient.ConnectAsync(29752);
            var received = await handshake.Task.WaitAsync(TimeSpan.FromSeconds(5));
            Check(received.Connected, "live private bridge socket handshake");
            var streamed = await allPoses.Task.WaitAsync(TimeSpan.FromSeconds(8));
            Check(streamed.HmdPoses > 0, "live solved headset pose stream");
            Check(streamed.LeftPoses > 0, "live solved left-controller pose stream");
            Check(streamed.RightPoses > 0, "live solved right-controller pose stream");
        }
    }
    catch (Exception exception)
    {
        failures.Add("live device test");
        Console.WriteLine($"FAIL  live device test: {exception.Message}");
    }
}

if (failures.Count > 0)
{
    Console.Error.WriteLine($"{failures.Count} smoke test(s) failed.");
    return 1;
}

Console.WriteLine("All smoke tests passed.");
return 0;
