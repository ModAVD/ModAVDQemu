// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace modavd {
class FsrSplitPresenter {
public:
    enum class SubmitResult { Accepted, Dropped, Failed };
    struct Stats {
        uint64_t ingress=0,accepted=0,generationBusy=0,ringBusy=0,evictedReal=0;
        uint64_t presentedReal=0,presentedGenerated=0,skippedGenerated=0,droppedReal=0;
        uint64_t stoppedReal=0,failedReal=0,presentBackpressure=0,offscreenCopies=0;
        uint32_t dxgiPresentCount=0;
        bool failed=false;
    };
    using Observer=std::function<void()>;
    FsrSplitPresenter();
    ~FsrSplitPresenter();
    // Owner thread only. Observer is a nonblocking notification called on
    // first real presentation or failure; it must not reenter this object.
    bool open(HWND hwnd,unsigned w,unsigned h,const std::wstring& sdkDir,bool enable=true,Observer observer={},unsigned spatialTarget=0);
#ifdef MODAVD_FG_OFFSCREEN_QA
    bool openOffscreen(unsigned w,unsigned h,const std::wstring& sdkDir,float sinkDelayMs,unsigned spatialTarget=0,bool frameGeneration=true);
#endif
    SubmitResult submit(const uint8_t* pixels,size_t stride,float delta,bool reset=false,bool rgb888=false);
    // Successful admission OR measured overload; never use this convenience
    // return to count accepted frames. Prefer submit()/stats().
    bool present(const uint8_t* pixels,size_t stride,float delta,bool reset=false,bool rgb888=false);
    // Thread-safe snapshots; real DXGI count never synthesized.
    Stats stats()const;
    uint32_t presentCount()const;
    std::string error()const;
    // Owner only, stop waits interruptible; drain waits already accepted work.
    bool drain();
    void close();
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    std::string failure;
};
}
