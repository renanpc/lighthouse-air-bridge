using System.Diagnostics;
using System.IO.MemoryMappedFiles;
using PimaxBridge.Desktop.Models;

namespace PimaxBridge.Desktop.Services;

public sealed class BridgeSharedMemoryPublisher : IDisposable
{
    public const string DefaultMappingName = @"Local\PimaxLighthouseAirBridge.v2";
    public const uint Magic = 0x504C4842;
    public const ushort Version = 2;
    public const int SnapshotSize = 768;
    public const int SequenceOffset = 8;
    public const int FlagsOffset = 12;
    public const int StreamEpochOffset = 32;
    public const int LeftPoseOffset = 64;
    public const int RightPoseOffset = 152;
    public const int HeadsetPoseOffset = 240;
    public const int RoomProfileOffset = 328;

    private const uint SnapshotEnabled = 1U << 0;
    private const uint StreamConnected = 1U << 1;
    private const uint PoseValid = 1U << 0;
    private readonly object _gate = new();
    private readonly MemoryMappedFile _mapping;
    private readonly MemoryMappedViewAccessor _view;
    private uint _flags = SnapshotEnabled;
    private int _sequence;
    private bool _disposed;

    public BridgeSharedMemoryPublisher(string mappingName = DefaultMappingName)
    {
        _mapping = MemoryMappedFile.CreateOrOpen(mappingName, SnapshotSize, MemoryMappedFileAccess.ReadWrite);
        _view = _mapping.CreateViewAccessor(0, SnapshotSize, MemoryMappedFileAccess.ReadWrite);
        _sequence = _view.ReadInt32(SequenceOffset);
        WriteTransaction(() =>
        {
            _view.Write(0, Magic);
            _view.Write(4, Version);
            _view.Write(6, checked((ushort)SnapshotSize));
            _view.Write(FlagsOffset, _flags);
            _view.Write(16, Stopwatch.GetTimestamp());
            _view.Write(24, Stopwatch.Frequency);
            _view.Write(StreamEpochOffset, Stopwatch.GetTimestamp());
            ClearPoseFlags();
            _view.Write(RoomProfileOffset + 40, -1.0);
        });
    }

    public void SetConnected(bool connected)
    {
        lock (_gate)
        {
            ThrowIfDisposed();
            if (connected == ((_flags & StreamConnected) != 0)) return;
            if (connected) _flags |= StreamConnected;
            else _flags &= ~StreamConnected;
            WriteTransactionLocked(() =>
            {
                _view.Write(FlagsOffset, _flags);
                _view.Write(16, Stopwatch.GetTimestamp());
                _view.Write(StreamEpochOffset, Stopwatch.GetTimestamp());
                ClearPoseFlags();
            });
        }
    }

    public void PublishPose(TrackedPose pose)
    {
        var offset = pose.Device switch
        {
            TrackedDevice.LeftController => LeftPoseOffset,
            TrackedDevice.RightController => RightPoseOffset,
            TrackedDevice.Headset => HeadsetPoseOffset,
            _ => -1
        };
        if (offset < 0 || pose.CaptureQpc <= 0) return;

        lock (_gate)
        {
            ThrowIfDisposed();
            WriteTransactionLocked(() =>
            {
                _view.Write(offset, PoseValid);
                _view.Write(offset + 4, (uint)pose.Device);
                _view.Write(offset + 8, pose.LighthouseTimecode);
                _view.Write(offset + 16, pose.ReceivedMonotonicNanos);
                _view.Write(offset + 24, pose.CaptureQpc);
                _view.Write(offset + 32, pose.X);
                _view.Write(offset + 40, pose.Y);
                _view.Write(offset + 48, pose.Z);
                _view.Write(offset + 56, pose.Qw);
                _view.Write(offset + 64, pose.Qx);
                _view.Write(offset + 72, pose.Qy);
                _view.Write(offset + 80, pose.Qz);
                _view.Write(16, Stopwatch.GetTimestamp());
            });
        }
    }

    private void ClearPoseFlags()
    {
        _view.Write(LeftPoseOffset, 0U);
        _view.Write(RightPoseOffset, 0U);
        _view.Write(HeadsetPoseOffset, 0U);
    }

    public void PublishRoomProfile(RoomProfile profile)
    {
        var center = profile.CenterMeters is { Length: >= 3 } ? profile.CenterMeters : [0.0, 0.0, 0.0];
        var forward = profile.Forward is { Length: >= 3 } ? profile.Forward : [0.0, 0.0, -1.0];
        lock (_gate)
        {
            ThrowIfDisposed();
            WriteTransactionLocked(() =>
            {
                for (var index = 0; index < 3; index++)
                {
                    _view.Write(RoomProfileOffset + index * 8, double.IsFinite(center[index]) ? center[index] : 0.0);
                    _view.Write(RoomProfileOffset + 24 + index * 8,
                        double.IsFinite(forward[index]) ? forward[index] : index == 2 ? -1.0 : 0.0);
                }
                _view.Write(RoomProfileOffset + 48,
                    double.IsFinite(profile.FloorHeightOffsetMeters) ? profile.FloorHeightOffsetMeters : 0.0);
                _view.Write(RoomProfileOffset + 56, profile.ModifiedAt.ToUnixTimeMilliseconds());
                _view.Write(16, Stopwatch.GetTimestamp());
            });
        }
    }

    public static byte[] ReadStableSnapshot(string mappingName)
    {
        using var mapping = MemoryMappedFile.OpenExisting(mappingName, MemoryMappedFileRights.Read);
        using var view = mapping.CreateViewAccessor(0, SnapshotSize, MemoryMappedFileAccess.Read);
        var bytes = new byte[SnapshotSize];
        for (var attempt = 0; attempt < 20; attempt++)
        {
            var before = view.ReadUInt32(SequenceOffset);
            if ((before & 1U) != 0) continue;
            view.ReadArray(0, bytes, 0, bytes.Length);
            Thread.MemoryBarrier();
            var after = view.ReadUInt32(SequenceOffset);
            if (before == after && (after & 1U) == 0) return bytes;
        }
        throw new InvalidDataException("The bridge snapshot changed continuously while it was being read.");
    }

    private void WriteTransaction(Action write)
    {
        lock (_gate)
        {
            ThrowIfDisposed();
            WriteTransactionLocked(write);
        }
    }

    private void WriteTransactionLocked(Action write)
    {
        _sequence = (_sequence & ~1) + 1;
        _view.Write(SequenceOffset, _sequence);
        Thread.MemoryBarrier();
        write();
        Thread.MemoryBarrier();
        _sequence++;
        _view.Write(SequenceOffset, _sequence);
    }

    private void ThrowIfDisposed() => ObjectDisposedException.ThrowIf(_disposed, this);

    public void Dispose()
    {
        lock (_gate)
        {
            if (_disposed) return;
            _flags = 0;
            WriteTransactionLocked(() =>
            {
                _view.Write(FlagsOffset, 0U);
                _view.Write(16, Stopwatch.GetTimestamp());
            });
            _disposed = true;
            _view.Dispose();
            _mapping.Dispose();
        }
    }
}
