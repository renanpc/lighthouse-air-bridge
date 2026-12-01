#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace pimax_lighthouse_layer {

constexpr wchar_t kBridgeMappingName[] = L"Local\\PimaxLighthouseAirBridge.v2";
constexpr uint32_t kBridgeMagic = 0x504C4842;
constexpr uint16_t kBridgeVersion = 2;
constexpr uint32_t kSnapshotEnabled = 1U << 0;
constexpr uint32_t kStreamConnected = 1U << 1;
constexpr uint32_t kPoseValid = 1U << 0;

struct BridgePoseRecord {
    uint32_t flags{};
    uint32_t source{};
    int64_t lighthouse_timecode{};
    int64_t android_monotonic_nanos{};
    int64_t pc_qpc{};  // Conservative capture time mapped to the PC clock.
    double x{};
    double y{};
    double z{};
    double qw{};
    double qx{};
    double qy{};
    double qz{};
};

struct BridgeRoomProfile {
    double center[3]{};
    double forward[3]{0.0, 0.0, -1.0};
    double floor_offset{};
    int64_t modified_unix_millis{};
};

struct BridgeInputRecord {
    uint32_t flags{};
    uint32_t size{};
    int64_t pc_qpc{};
    uint8_t payload[144]{};
};

struct BridgeSnapshot {
    uint32_t magic{};
    uint16_t version{};
    uint16_t size{};
    uint32_t sequence{};
    uint32_t flags{};
    int64_t write_qpc{};
    int64_t qpc_frequency{};
    int64_t stream_epoch{};
    uint8_t header_reserved[24]{};
    BridgePoseRecord left{};
    BridgePoseRecord right{};
    BridgePoseRecord headset{};
    BridgeRoomProfile room{};
    BridgeInputRecord left_input{};
    BridgeInputRecord right_input{};
    uint8_t reserved[56]{};
};

static_assert(sizeof(BridgePoseRecord) == 88);
static_assert(sizeof(BridgeRoomProfile) == 64);
static_assert(sizeof(BridgeInputRecord) == 160);
static_assert(sizeof(BridgeSnapshot) == 768);
static_assert(offsetof(BridgeSnapshot, sequence) == 8);
static_assert(offsetof(BridgeSnapshot, flags) == 12);
static_assert(offsetof(BridgeSnapshot, stream_epoch) == 32);
static_assert(offsetof(BridgeSnapshot, left) == 64);
static_assert(offsetof(BridgeSnapshot, right) == 152);
static_assert(offsetof(BridgeSnapshot, headset) == 240);
static_assert(offsetof(BridgeSnapshot, room) == 328);

inline bool valid_snapshot_header(const BridgeSnapshot& snapshot) {
    return snapshot.magic == kBridgeMagic && snapshot.version == kBridgeVersion &&
        snapshot.size == sizeof(BridgeSnapshot) && snapshot.qpc_frequency > 0;
}

inline bool pose_is_fresh(
        const BridgeSnapshot& snapshot, const BridgePoseRecord& pose,
        int64_t now_qpc, int64_t maximum_age_milliseconds = 250) {
    if (!valid_snapshot_header(snapshot) || !(snapshot.flags & kSnapshotEnabled) ||
            !(snapshot.flags & kStreamConnected) || !(pose.flags & kPoseValid) ||
            pose.pc_qpc <= 0 || now_qpc < pose.pc_qpc || maximum_age_milliseconds <= 0) {
        return false;
    }
    const int64_t maximum_ticks = snapshot.qpc_frequency * maximum_age_milliseconds / 1000;
    return now_qpc - pose.pc_qpc <= maximum_ticks;
}

class BridgeSnapshotReader {
public:
    BridgeSnapshotReader() = default;
    BridgeSnapshotReader(const BridgeSnapshotReader&) = delete;
    BridgeSnapshotReader& operator=(const BridgeSnapshotReader&) = delete;

    ~BridgeSnapshotReader() { close(); }

    bool try_read(BridgeSnapshot& destination) {
        std::lock_guard lock(mutex_);
        if (!view_ && !open()) return false;
        const auto* source = static_cast<const BridgeSnapshot*>(view_);
        for (int attempt = 0; attempt < 4; ++attempt) {
            const uint32_t before = volatile_sequence(source);
            if (before & 1U) continue;
            std::memcpy(&destination, source, sizeof(destination));
            MemoryBarrier();
            const uint32_t after = volatile_sequence(source);
            if (before == after && !(after & 1U) && valid_snapshot_header(destination)) {
                cached_ = destination;
                have_cached_ = true;
                return true;
            }
        }
        if (!have_cached_) return false;
        destination = cached_;
        return true;
    }

private:
    HANDLE mapping_{};
    const void* view_{};
    std::mutex mutex_;
    BridgeSnapshot cached_{};
    bool have_cached_{};

    static uint32_t volatile_sequence(const BridgeSnapshot* snapshot) {
        const auto value = *reinterpret_cast<volatile const uint32_t*>(&snapshot->sequence);
        MemoryBarrier();
        return value;
    }

    bool open() {
        mapping_ = OpenFileMappingW(FILE_MAP_READ, FALSE, kBridgeMappingName);
        if (!mapping_) return false;
        view_ = MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, sizeof(BridgeSnapshot));
        if (!view_) {
            CloseHandle(mapping_);
            mapping_ = nullptr;
            return false;
        }
        return true;
    }

    void close() {
        if (view_) UnmapViewOfFile(view_);
        if (mapping_) CloseHandle(mapping_);
        view_ = nullptr;
        mapping_ = nullptr;
    }
};

}  // namespace pimax_lighthouse_layer
