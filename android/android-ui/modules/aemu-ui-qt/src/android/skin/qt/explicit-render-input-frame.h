// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <memory>
struct ID3D12Device;
struct ID3D12GraphicsCommandList;
#include "explicit-render-present-ipc.h"
#include <functional>
#include <optional>

namespace modavd::frame_inputs {
struct RendererGpuLease;
struct RendererSdkResources;
// Construct only by the launcher-authenticated receiver after validated
// actual transfer ownership and monotonic same-post token. The packet's
// local HANDLEs are receiver-owned duplicates, never guest pointer values.
class PendingRendererFrame {
public:
    using Acknowledge=std::function<void(const ipc::RetireAck&)>;
    PendingRendererFrame(ipc::PresentPacket packet,Acknowledge acknowledge);
    ~PendingRendererFrame();
    PendingRendererFrame(const PendingRendererFrame&)=delete;
    PendingRendererFrame& operator=(const PendingRendererFrame&)=delete;
    const ipc::PresentPacket& packet()const noexcept{return mPacket;}
    bool import(ID3D12Device* device,RendererGpuLease& lease) noexcept;
    void markGpuUsed() noexcept {mGpuUsed=true;}
    // After actual producer/consumer retirement fence observation only.
    bool finishGpu(const RendererGpuLease& lease,ipc::Disposition disposition) noexcept;
    void dropUnused() noexcept;
private:
    void closeHandles() noexcept;
    void acknowledge(ipc::Disposition disposition) noexcept;
    ipc::PresentPacket mPacket;
    Acknowledge mAcknowledge;
    bool mImported=false,mGpuUsed=false,mFinished=false;
};
// Same presenter D3D12 device/queue. Real GPU sanitization of renderer
// motion validity/HUD-alpha (explicit NoHud), and exposure; never estimates.
class RendererInputSanitizer {
public:
    RendererInputSanitizer();
    ~RendererInputSanitizer();
    bool open(ID3D12Device*,uint32_t width,uint32_t height);
    bool record(ID3D12GraphicsCommandList*,unsigned slot,const RendererGpuLease&,
                RendererSdkResources& outputs);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
