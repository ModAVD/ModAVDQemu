// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

// Copies a CPU image into D3D12 row-major upload memory. For RGB888, expand
// directly into the protected RGBA upload slot instead of allocating a full
// intermediate QImage. Input stride and destination row pitch may differ.
inline void copyHostFrameToRgba(std::uint8_t* dst,std::size_t pitch,
                                const std::uint8_t* src,std::size_t stride,
                                unsigned width,unsigned height,bool rgb888) {
    const std::size_t rowBytes=static_cast<std::size_t>(width)*4;
    if(!rgb888){
        if(stride==rowBytes&&pitch==rowBytes)std::memcpy(dst,src,rowBytes*height);
        else for(unsigned y=0;y<height;++y)std::memcpy(dst+std::size_t(y)*pitch,src+std::size_t(y)*stride,rowBytes);
        return;
    }
    for(unsigned y=0;y<height;++y){
        const auto* in=src+std::size_t(y)*stride;
        // D3D12 upload destinations are aligned; use coalesced aligned
        // 32-bit writes to avoid reading mapped write-combined memory.
        auto* out=reinterpret_cast<std::uint32_t*>(dst+std::size_t(y)*pitch);
        for(unsigned x=0;x<width;++x){
            const auto* c=in+std::size_t(x)*3;
            out[x]=0xff000000u|std::uint32_t(c[0])|(std::uint32_t(c[1])<<8)|(std::uint32_t(c[2])<<16);
        }
    }
}
