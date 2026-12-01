using System.Buffers.Binary;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;
using PimaxBridge.Desktop.Models;

namespace PimaxBridge.Desktop.Services;

public sealed class BridgePacketClient : IAsyncDisposable
{
    private const int HeaderLength = 22;
    private const uint Magic = 0x504c4842;
    private readonly CancellationTokenSource _lifetime = new();
    private TcpClient? _client;
    private Task? _readerTask;
    private long _leftPackets;
    private long _rightPackets;
    private long _hmdPackets;
    private long _leftPoses;
    private long _rightPoses;
    private long _hmdPoses;
    private long _leftInputs;
    private long _rightInputs;
    private int _lastSequence;
    private DateTimeOffset? _lastPacketAt;
    private string _protocolDescription = "Waiting for handshake";

    public event Action<BridgeStreamStats>? StatsChanged;
    public event Action<TrackedPose>? PoseReceived;
    public event Action<Exception>? Disconnected;

    public async Task ConnectAsync(int localPort, CancellationToken cancellationToken = default)
    {
        await DisposeConnectionAsync();
        _client = new TcpClient { NoDelay = true };
        await _client.ConnectAsync(IPAddress.Loopback, localPort, cancellationToken);
        _readerTask = ReadLoopAsync(_client, _lifetime.Token);
    }

    private async Task ReadLoopAsync(TcpClient client, CancellationToken cancellationToken)
    {
        var clock = new BridgeClock();
        using var probeLifetime = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        Task? probes = null;
        try
        {
            var stream = client.GetStream();
            var header = new byte[HeaderLength];
            while (!cancellationToken.IsCancellationRequested)
            {
                await ReadExactlyAsync(stream, header, cancellationToken).ConfigureAwait(false);
                if (BinaryPrimitives.ReadUInt32BigEndian(header.AsSpan(0, 4)) != Magic)
                {
                    throw new InvalidDataException("The headset returned an invalid bridge frame marker.");
                }

                var version = header[4];
                var type = header[5];
                var source = header[6];
                _lastSequence = BinaryPrimitives.ReadInt32BigEndian(header.AsSpan(8, 4));
                var receivedMonotonicNanos = BinaryPrimitives.ReadInt64BigEndian(header.AsSpan(12, 8));
                var payloadLength = BinaryPrimitives.ReadUInt16BigEndian(header.AsSpan(20, 2));
                if (payloadLength > 4096)
                {
                    throw new InvalidDataException($"The headset returned an oversized bridge frame ({payloadLength} bytes).");
                }

                var payload = new byte[payloadLength];
                await ReadExactlyAsync(stream, payload, cancellationToken).ConfigureAwait(false);
                var now = Stopwatch.GetTimestamp();

                if (version != 1 || (probes is null && type != 1))
                    throw new InvalidDataException("Unsupported bridge packet protocol.");

                if (type == 1)
                {
                    if (probes is not null)
                        throw new InvalidDataException("Duplicate bridge handshake.");
                    using var hello = JsonDocument.Parse(payload);
                    if (!hello.RootElement.TryGetProperty("clockSync", out var sync) ||
                        sync.ValueKind != JsonValueKind.True)
                        throw new InvalidDataException("Update the headset companion to enable synchronized tracking.");
                    _protocolDescription = $"PLHB v{version}: {Encoding.UTF8.GetString(payload)}";
                    probes = SendClockProbesAsync(client, stream, clock, probeLifetime.Token);
                }
                else if (type == 5 && payloadLength == sizeof(long))
                {
                    clock.ObserveReply(BinaryPrimitives.ReadInt64BigEndian(payload), receivedMonotonicNanos, now);
                }
                else if (type == 2)
                {
                    if (source == 1) Interlocked.Increment(ref _leftPackets);
                    else if (source == 2) Interlocked.Increment(ref _rightPackets);
                    else if (source is >= 3 and <= 5) Interlocked.Increment(ref _hmdPackets);
                    _lastPacketAt = DateTimeOffset.Now;
                }
                else if (type == 3 && clock.TryMapCapture(receivedMonotonicNanos, now, out var captureQpc))
                {
                    var pose = ParsePose(source, receivedMonotonicNanos, payload) with { CaptureQpc = captureQpc };
                    if (pose.Device == TrackedDevice.LeftController) Interlocked.Increment(ref _leftPoses);
                    else if (pose.Device == TrackedDevice.RightController) Interlocked.Increment(ref _rightPoses);
                    else if (pose.Device == TrackedDevice.Headset) Interlocked.Increment(ref _hmdPoses);
                    _lastPacketAt = pose.ReceivedAt;
                    PoseReceived?.Invoke(pose);
                }
                else if (type == 4 && payloadLength == 144)
                {
                    if (source == 1) Interlocked.Increment(ref _leftInputs);
                    else if (source == 2) Interlocked.Increment(ref _rightInputs);
                    _lastPacketAt = DateTimeOffset.Now;
                }

                if (type == 1 || _lastSequence % 100 == 0)
                {
                    PublishStats(true);
                }
            }
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
        }
        catch (Exception exception)
        {
            PublishStats(false);
            Disconnected?.Invoke(exception);
        }
        finally
        {
            probeLifetime.Cancel();
            client.Dispose();
            if (probes is not null) await probes.ConfigureAwait(false);
        }
    }

    private static async Task SendClockProbesAsync(TcpClient client, NetworkStream stream, BridgeClock clock,
        CancellationToken cancellationToken)
    {
        var request = new byte[sizeof(long)];
        try
        {
            while (!cancellationToken.IsCancellationRequested)
            {
                BinaryPrimitives.WriteInt64BigEndian(request, clock.BeginProbe());
                await stream.WriteAsync(request, cancellationToken).ConfigureAwait(false);
                await Task.Delay(TimeSpan.FromSeconds(1), cancellationToken).ConfigureAwait(false);
            }
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { }
        catch (Exception error) when (error is IOException or SocketException or ObjectDisposedException)
        {
            client.Dispose();
        }
    }

    public static TrackedPose ParsePose(byte source, long receivedMonotonicNanos, byte[] payload)
    {
        if (payload.Length != 64)
            throw new InvalidDataException($"A tracked-pose frame must contain 64 bytes, not {payload.Length}.");
        var offset = 0;
        long ReadLong()
        {
            var value = BinaryPrimitives.ReadInt64BigEndian(payload.AsSpan(offset, 8));
            offset += 8;
            return value;
        }
        double ReadDouble() => BitConverter.Int64BitsToDouble(ReadLong());
        var timecode = ReadLong();
        return new TrackedPose(
            source switch
            {
                1 => TrackedDevice.LeftController,
                2 => TrackedDevice.RightController,
                3 => TrackedDevice.Headset,
                _ => TrackedDevice.Unknown
            },
            timecode, receivedMonotonicNanos,
            ReadDouble(), ReadDouble(), ReadDouble(),
            ReadDouble(), ReadDouble(), ReadDouble(), ReadDouble(), DateTimeOffset.Now);
    }

    private static async Task ReadExactlyAsync(NetworkStream stream, byte[] buffer, CancellationToken cancellationToken)
    {
        var offset = 0;
        while (offset < buffer.Length)
        {
            var count = await stream.ReadAsync(buffer.AsMemory(offset), cancellationToken).ConfigureAwait(false);
            if (count == 0) throw new EndOfStreamException("The headset bridge closed the packet stream.");
            offset += count;
        }
    }

    private void PublishStats(bool connected) => StatsChanged?.Invoke(new BridgeStreamStats(
        connected,
        Interlocked.Read(ref _leftPackets),
        Interlocked.Read(ref _rightPackets),
        Interlocked.Read(ref _hmdPackets),
        Interlocked.Read(ref _leftPoses),
        Interlocked.Read(ref _rightPoses),
        Interlocked.Read(ref _hmdPoses),
        Interlocked.Read(ref _leftInputs),
        Interlocked.Read(ref _rightInputs),
        _lastSequence,
        _lastPacketAt,
        _protocolDescription));

    private async Task DisposeConnectionAsync()
    {
        if (_client is not null)
        {
            _client.Dispose();
            _client = null;
        }
        if (_readerTask is not null)
        {
            try { await _readerTask; } catch { }
            _readerTask = null;
        }
    }

    public async ValueTask DisposeAsync()
    {
        _lifetime.Cancel();
        await DisposeConnectionAsync();
        _lifetime.Dispose();
    }
}
