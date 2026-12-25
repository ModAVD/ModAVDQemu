// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
#include <capture-v4-wire.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>

namespace modavd {

// Owns one D3D12-shared Color+Depth destination pair created by CaptureV4Consumer.
// Shared handles are created once per allocation/resize and closed when destroyed,
// preventing per-frame NT handle churn or leaks.
struct CaptureV4PoolSlot {
    uint32_t poolIndex = 0;
    uint64_t generation = 0;
    uint64_t adapterLuid = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    HANDLE colorHandle = nullptr;
    HANDLE depthHandle = nullptr;
    // Keeps the consumer-side COM resources alive while handles are referenced.
    std::shared_ptr<void> ownerKeepAlive;

    CaptureV4PoolSlot() = default;
    CaptureV4PoolSlot(const CaptureV4PoolSlot&) = delete;
    CaptureV4PoolSlot& operator=(const CaptureV4PoolSlot&) = delete;
    ~CaptureV4PoolSlot() {
        if (colorHandle) { CloseHandle(colorHandle); colorHandle = nullptr; }
        if (depthHandle) { CloseHandle(depthHandle); depthHandle = nullptr; }
    }
};

struct CaptureV4Frame {
    capture_v4::Bundle packet{};
    std::shared_ptr<CaptureV4PoolSlot> poolSlot;
    std::chrono::steady_clock::time_point admitted{};

    CaptureV4Frame() = default;
    CaptureV4Frame(const CaptureV4Frame&) = delete;
    CaptureV4Frame& operator=(const CaptureV4Frame&) = delete;
};

void beginCaptureV4Session(uint64_t session) noexcept;
void endCaptureV4Session(uint64_t session) noexcept;
void offerCaptureV4Frame(std::shared_ptr<CaptureV4Frame> frame) noexcept;
bool captureV4Pending() noexcept;
std::shared_ptr<CaptureV4Frame> takeCaptureV4Frame() noexcept;

}  // namespace modavd
#endif
