// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "host-d3d12-system.h"
#include <memory>

namespace modavd {
struct HostSpatialExtent { unsigned width=0,height=0; };
// A user target means the shorter/720p-style axis. Preserve aspect ratio
// (including portrait); never downscale or change the guest render size.
HostSpatialExtent hostSpatialExtent(unsigned width,unsigned height,unsigned targetShortEdge);

class HostFsr1SpatialPass {
public:
    HostFsr1SpatialPass();
    ~HostFsr1SpatialPass();
    // The device and queue are the presentation GPU. All calls to record must
    // be serialized on the same direct/compute command queue. Caller drains it
    // before destruction/resize. Internal descriptors never mutate per frame.
    void open(ID3D12Device* device,unsigned inWidth,unsigned inHeight,
              unsigned outWidth,unsigned outHeight);
    // A GPU-only source copy (also supports cross-adapter row-major textures),
    // FSR1 edge adaptive upscale, robust contrast adaptive sharpening, and copy
    // to destination. Source/destination resource states are restored.
    void record(ID3D12GraphicsCommandList* list,ID3D12Resource* source,
                D3D12_RESOURCE_STATES sourceState,ID3D12Resource* destination,
                D3D12_RESOURCE_STATES destinationState);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
