// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstddef>
#include <memory>
#include <string>
#include "host-fg-capabilities.h"
namespace modavd {
HostFgCapabilities queryDlssCapabilities();
HostFgCapabilities queryDlssSrCapabilities();
class DlssHostPresenter {
public:
    struct Result { uint32_t presented=0; uint32_t status=0; };
    DlssHostPresenter();
    ~DlssHostPresenter();
    DlssHostPresenter(const DlssHostPresenter&)=delete;
    void open(HWND hwnd,unsigned w,unsigned h,const std::wstring& dir,unsigned multiplier,unsigned targetShortEdge=0);
    Result present(const uint8_t* pixels,size_t stride,bool reset,bool rgb888);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
