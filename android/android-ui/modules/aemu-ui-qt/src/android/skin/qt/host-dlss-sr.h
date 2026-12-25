// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>
#include "sl.h"
#include <memory>
namespace modavd {
// Official Streamline DLSS SR of a rendered host image plane. No guest scene
// depth, velocity, jitter or camera is inferred. Input is an existing RGB texture.
class HostDlssSrPass {
public:
 HostDlssSrPass();
 ~HostDlssSrPass();
 void open(ID3D12Device*,unsigned iw,unsigned ih,unsigned ow,unsigned oh,unsigned qaWidth=0,unsigned qaHeight=0);
 void bind(unsigned slot,ID3D12Resource* source);
 bool prepareRendererInput(unsigned renderWidth,unsigned renderHeight,unsigned outputWidth,unsigned outputHeight,float preExposure);
 // Render a fixed host plane; issue the actual DLSS evaluation for viewport 1.
 // Caller owns the Streamline session, frame token and same direct queue.
 void record(ID3D12GraphicsCommandList*,const sl::FrameToken&,unsigned slot,
             ID3D12Resource* output,unsigned frame,bool reset,bool retainHistory=false);
 // Call only after the recorded command list is submitted to the same queue.
 // If a list is discarded, leave unmarked; the next record initializes again.
 void recordQa(ID3D12GraphicsCommandList*,const sl::FrameToken&,unsigned slot,ID3D12Resource* output,
               ID3D12Resource* depth,ID3D12Resource* candidate,const sl::Constants&);
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
 void recordMatched(ID3D12GraphicsCommandList*,const sl::FrameToken&,ID3D12Resource* output,
                    ID3D12Resource* color,ID3D12Resource* depth,ID3D12Resource* motion,const sl::Constants&);
#endif
 void markSubmitted();
 void close(); // owner drains client queue before releasing Streamline resources
private:
 struct Impl;
 std::unique_ptr<Impl> impl;
};
}
