// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>
#include <wrl/client.h>
#include "sl.h"
#include "sl_dlss.h"
#include "explicit-render-input-contract.h"
namespace modavd::frame_inputs {
// Internal trusted renderer registry materialization, never a guest packet.
// This object owns actual imports; registry must bind the COM objects to the
// same native pins named by Submission. No resource or fence addresses are
// decoded from the wire. Native lifetimes extend until actual retirement.
struct RendererGpuLease {
    Submission submission;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>,kRoles> resources;
    Microsoft::WRL::ComPtr<ID3D12Fence> ready, retired;
};
// Screen-space SDK use is only selected after this exact renderer input lease
// has passed both FrameSession and the D3D12 registry materialization checks.
// Resource validity sanitization outputs are created by the normal renderer
// adapter GPU command list (invalid MV = SL_INVALID_FLOAT), not guessed.
struct RendererSdkResources {
    ID3D12Resource* sanitizedMotion=nullptr;
    ID3D12Resource* currentColorBias=nullptr;
    ID3D12Resource* exposure=nullptr;
    ID3D12Resource* output=nullptr;
};
// Validate imported GPU resource shape and exact device, no environment flags.
// The ordinary presentation path is unchanged if there is no negotiated lease.
bool validRendererGpuLease(const RendererGpuLease&,ID3D12Device*) noexcept;
// Set actual renderer camera/depth/jitter/velocity semantics. MFI1 explicitly
// disallows lens distortion, unknown projection, and separate UI.
bool makeRendererConstants(const FrameMetadata&,sl::Constants&) noexcept;
// Records official DLSS evaluation for the bound renderer frame. The caller
// supplies an acquired FrameSession lease, checked actual GPU ready, and a list
// that has transitioned source resources to NON_PIXEL_SHADER_RESOURCE and
// output to UAV. Configured SDK viewport/token belong to the normal window.
// Session acquisition is verified here; merely passing guest metadata cannot call SDK.
// For FG the caller must retain all resources through actual Present and retirement.
sl::Result recordRendererDlssSr(
    ID3D12GraphicsCommandList*, const sl::FrameToken&,sl::ViewportHandle,
    const FrameSession&,const RendererGpuLease&,const RendererSdkResources&) noexcept;
// DLSS-G uses the very same acquired source frame and actual full-resolution
// HUD-less output; tags stay valid through normal swapchain Present. Caller
// must retain all COM objects and guest allocation pins until GPU retirement
// AFTER Present. No independently inferred or screen-space motion is accepted.
sl::Result tagRendererDlssG(
    ID3D12GraphicsCommandList*,const sl::FrameToken&,sl::ViewportHandle,
    const FrameSession&,const RendererGpuLease&,ID3D12Resource* sanitizedMotion,
    ID3D12Resource* hudlessOutput) noexcept;
}
