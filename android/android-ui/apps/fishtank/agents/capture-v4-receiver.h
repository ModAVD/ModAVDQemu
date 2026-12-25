// SPDX-License-Identifier: Apache-2.0
#pragma once
#if defined(_WIN32) && defined(MODAVD_CAPTURE_V4_PROTOCOL)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "engine_watcher.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace android::fishtank {

// Authenticated unified Capture-V4 pipe receiver.
// Unconditionally reads MODAVD_PRESENT_PIPE_READ / MODAVD_PRESENT_PIPE_WRITE at
// startup (graceful no-op if unset).
class CaptureV4Receiver : public std::enable_shared_from_this<CaptureV4Receiver> {
public:
    static std::shared_ptr<CaptureV4Receiver> open();
    ~CaptureV4Receiver();
    CaptureV4Receiver(const CaptureV4Receiver&) = delete;
    CaptureV4Receiver& operator=(const CaptureV4Receiver&) = delete;

    bool start(std::shared_ptr<EngineExitWatcher> engine);
    void stop() noexcept;

private:
    CaptureV4Receiver(HANDLE readPipe, HANDLE writePipe) noexcept;
    bool readBytes(uint8_t* dst, size_t size, ULONGLONG deadline, const char* phase = nullptr) noexcept;
    bool writeBytes(const uint8_t* src, size_t size, const char* phase = nullptr) noexcept;
    void run(EngineExitWatcher& engine) noexcept;

    HANDLE read_{};
    HANDLE write_{};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> exited_{false};
    std::mutex stopMutex_;
    std::thread worker_;
};

}  // namespace android::fishtank
#endif
