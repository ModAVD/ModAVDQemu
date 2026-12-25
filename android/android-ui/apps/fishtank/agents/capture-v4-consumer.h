// SPDX-License-Identifier: Apache-2.0
#pragma once
#if defined(_WIN32) && defined(MODAVD_CAPTURE_V4_PROTOCOL)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <capture-v4-wire.h>
#include <memory>

namespace android::fishtank {

// Zero-leak D3D12 consumer for authenticated Capture-V4 bundles.
// Wraps all received NT handles in RAII UniqueHandle (closed immediately after
// OpenSharedHandle or cache hit) and caches opened COM objects keyed by
// (slotIndex, object.id, object.generation).
class CaptureV4Consumer {
public:
    CaptureV4Consumer();
    ~CaptureV4Consumer();
    CaptureV4Consumer(const CaptureV4Consumer&) = delete;
    CaptureV4Consumer& operator=(const CaptureV4Consumer&) = delete;

    // Resets cached COM objects and GPU state (e.g. on device loss/change).
    void reset() noexcept;

    // Consumes one authenticated V4 bundle:
    // - Imports/caches Color, Depth, readyFence, retiredFence (closing NT handles immediately)
    // - Waits on readyFence, copies Color+Depth into a free pool slot on GPU
    // - Signals retiredFence, waits for local copy completion, offers to V4 mailbox
    // - Returns Ack (AllGpuCopied on success, NoneConsumed on clean validation/reject)
    // - Returns empty optional only if GPU state became indeterminate (session must end)
    bool consume(const ::modavd::capture_v4::Bundle& bundle,
                 ID3D12Device* device,
                 ::modavd::capture_v4::Ack& outAck) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace android::fishtank
#endif
