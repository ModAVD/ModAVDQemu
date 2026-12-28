// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include "host-fg-capabilities.h"
namespace modavd {
namespace frame_inputs {class PendingRendererFrame;}
struct CaptureV4Frame;
struct RendererFrameExtent {unsigned width=0,height=0;};
RendererFrameExtent rendererFrameExtent(const std::shared_ptr<frame_inputs::PendingRendererFrame>&) noexcept;
bool rendererMetadataConsumerBuilt() noexcept;
HostFgCapabilities queryDlssCapabilities();
HostFgCapabilities queryDlssSrCapabilities();
class DlssHostPresenter {
public:
    struct Result { uint32_t presented=0; uint32_t status=0; bool submitted=true; };
    DlssHostPresenter();
    ~DlssHostPresenter();
    // On the presenting worker, once no presenter is left.
    static void closeRuntime() noexcept;
    DlssHostPresenter(const DlssHostPresenter&)=delete;
    void open(HWND hwnd,unsigned w,unsigned h,const std::wstring& dir,unsigned multiplier,unsigned targetShortEdge=0);
    Result present(const uint8_t* pixels,size_t stride,bool reset,bool rgb888);
    std::optional<Result> presentRenderer(const std::shared_ptr<frame_inputs::PendingRendererFrame>&);
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
    std::optional<Result> presentV4(const std::shared_ptr<CaptureV4Frame>&);
#endif
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
