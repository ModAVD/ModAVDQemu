// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <cstdint>
#include <memory>

namespace modavd {

enum class OpticalFlowBackend : uint8_t {
    None = 0,
    VkNvOpticalFlow = 1,
    D3D12Fallback = 2,
};

struct OpticalFlowOutput {
    ID3D12Resource* motionVectors = nullptr;  // DXGI_FORMAT_R32G32_FLOAT, W x H, NON_PIXEL_SHADER_RESOURCE
    bool sceneCut = false;
    float meanLumaDiff = 0.0f;
    float depthJumpFraction = 0.0f;
    OpticalFlowBackend backend = OpticalFlowBackend::None;
};

// Host GPU Optical Flow Engine (zero CPU pixel readback on hot path).
// Primary: VK_NV_optical_flow (dynamic vulkan-1.dll, LUID matched, dedicated OF queue,
//          4x4 grid preferred, D3D12 staging interop + depth-guided upsample_mvec.hlsl CS 6_0).
// Fallback: Pure D3D12 3-level hierarchical block-matching (of_fallback.hlsl CS 6_0).
// Both paths output exact CurrentToPreviousPixels in R32G32_FLOAT (W x H).
class HostOpticalFlowEngine {
public:
    static constexpr uint32_t kMaxOutputSlots = 3;

    HostOpticalFlowEngine();
    ~HostOpticalFlowEngine();
    HostOpticalFlowEngine(const HostOpticalFlowEngine&) = delete;
    HostOpticalFlowEngine& operator=(const HostOpticalFlowEngine&) = delete;

    bool open(ID3D12Device* device,
              ID3D12CommandQueue* queue,
              uint32_t width,
              uint32_t height,
              bool forceFallback = false);
    void close();

    OpticalFlowBackend backend() const noexcept;
    uint32_t width() const noexcept;
    uint32_t height() const noexcept;
    uint32_t gridSize() const noexcept;

    // Transitions currentColor & currentDepth from inputState -> NON_PIXEL_SHADER_RESOURCE,
    // computes optical flow + sceneCut, and restores them to inputState.
    // Returns motionVectors[slotIndex % 3] in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE.
    bool compute(uint32_t slotIndex,
                 ID3D12Resource* currentColor,
                 ID3D12Resource* currentDepth,
                 bool depthReversed,
                 bool resetHistory,
                 OpticalFlowOutput& out,
                 D3D12_RESOURCE_STATES inputState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace modavd
