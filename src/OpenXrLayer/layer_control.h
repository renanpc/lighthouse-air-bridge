#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace pimax_lighthouse_layer {

constexpr wchar_t kControlMappingName[] = L"Local\\PimaxLighthouseOpenXRControl.v1";
constexpr uint32_t kControlMagic = 0x504C4843;
constexpr uint16_t kControlVersion = 1;

enum class ControlMode : uint32_t { Passthrough = 0, Offset = 1, Bridge = 2 };

struct LayerControlBlock {
    uint32_t magic{};
    uint16_t version{};
    uint16_t size{};
    uint32_t sequence{};
    ControlMode mode{ControlMode::Passthrough};
    int32_t offset_y_centimetres{};
    uint32_t reserved0{};
    int64_t expires_qpc{};
    int64_t qpc_frequency{};
    uint32_t layer_process_id{};
    uint32_t action_space_count{};
    uint32_t left_action_space_count{};
    uint32_t right_action_space_count{};
    uint32_t offset_application_count{};
    uint32_t bridge_application_count{};
};

static_assert(sizeof(LayerControlBlock) == 64);
static_assert(offsetof(LayerControlBlock, sequence) == 8);
static_assert(offsetof(LayerControlBlock, mode) == 12);

inline bool valid_control(
        const LayerControlBlock& control, int64_t now_qpc, ControlMode expected_mode) {
    return control.magic == kControlMagic && control.version == kControlVersion &&
        control.size == sizeof(LayerControlBlock) && control.mode == expected_mode &&
        control.qpc_frequency > 0 && control.expires_qpc >= now_qpc;
}

class LayerControlReader {
public:
    LayerControlReader() = default;
    LayerControlReader(const LayerControlReader&) = delete;
    LayerControlReader& operator=(const LayerControlReader&) = delete;
    ~LayerControlReader() { close(); }

    bool try_read(LayerControlBlock& destination) {
        std::lock_guard lock(mutex_);
        if (!view_ && !open()) return false;
        const auto* source = static_cast<const LayerControlBlock*>(view_);
        for (int attempt = 0; attempt < 4; ++attempt) {
            const uint32_t before = volatile_sequence(source);
            if (before & 1U) continue;
            std::memcpy(&destination, source, sizeof(destination));
            MemoryBarrier();
            const uint32_t after = volatile_sequence(source);
            if (before == after && !(after & 1U)) return true;
        }
        return false;
    }

    void record_layer_loaded() { exchange_counter(offsetof(LayerControlBlock, layer_process_id), GetCurrentProcessId()); }

    void record_action_space(uint32_t hand) {
        increment_counter(offsetof(LayerControlBlock, action_space_count));
        if (hand == 1) increment_counter(offsetof(LayerControlBlock, left_action_space_count));
        if (hand == 2) increment_counter(offsetof(LayerControlBlock, right_action_space_count));
    }

    void record_offset_application() {
        increment_counter(offsetof(LayerControlBlock, offset_application_count));
    }

    void record_bridge_application() {
        increment_counter(offsetof(LayerControlBlock, bridge_application_count));
    }

private:
    HANDLE mapping_{};
    void* view_{};
    std::mutex mutex_;

    static uint32_t volatile_sequence(const LayerControlBlock* control) {
        const auto value = *reinterpret_cast<volatile const uint32_t*>(&control->sequence);
        MemoryBarrier();
        return value;
    }

    bool open() {
        mapping_ = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, kControlMappingName);
        if (!mapping_) return false;
        view_ = MapViewOfFile(mapping_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(LayerControlBlock));
        if (!view_) {
            CloseHandle(mapping_);
            mapping_ = nullptr;
            return false;
        }
        return true;
    }


    void increment_counter(size_t offset) {
        std::lock_guard lock(mutex_);
        if (!view_ && !open()) return;
        auto* counter = reinterpret_cast<volatile LONG*>(static_cast<uint8_t*>(view_) + offset);
        InterlockedIncrement(counter);
    }

    void exchange_counter(size_t offset, uint32_t value) {
        std::lock_guard lock(mutex_);
        if (!view_ && !open()) return;
        auto* counter = reinterpret_cast<volatile LONG*>(static_cast<uint8_t*>(view_) + offset);
        InterlockedExchange(counter, static_cast<LONG>(value));
    }

    void close() {
        if (view_) UnmapViewOfFile(view_);
        if (mapping_) CloseHandle(mapping_);
        view_ = nullptr;
        mapping_ = nullptr;
    }
};

}  // namespace pimax_lighthouse_layer
