// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <atomic>
#include <charconv>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "engine_watcher.h"
#include "android/skin/qt/explicit-render-present-ipc.h"
#include "android/skin/qt/explicit-render-input-frame.h"

namespace android::fishtank {
namespace present_ipc = modavd::frame_inputs::ipc;
using PendingRendererFrame = modavd::frame_inputs::PendingRendererFrame;

// The owner is the real Fishtank main(), after its existing authenticated
// emulator gRPC connection. No named discovery endpoint, user option,
// timestamps, guest addresses or untrusted HANDLE integers confer authority.
class ExplicitPresentReceiver {
public:
    using Deliver = std::function<void(std::shared_ptr<PendingRendererFrame>)>;
    using Ready = std::function<bool()>;
    static std::unique_ptr<ExplicitPresentReceiver> open() {
        HANDLE pipe[2]{};
        const char* names[]={"MODAVD_PRESENT_PIPE_READ","MODAVD_PRESENT_PIPE_WRITE"};
        for(unsigned i=0;i<2;++i){
            char text[32]{};
            DWORD len=GetEnvironmentVariableA(names[i],text,sizeof(text));
            SetEnvironmentVariableA(names[i],nullptr);
            uintptr_t word=0;
            if(!len||len>=sizeof(text))continue;
            auto parsed=std::from_chars(text,text+len,word);
            if(parsed.ec!=std::errc()||parsed.ptr!=text+len||!word)continue;
            HANDLE h=reinterpret_cast<HANDLE>(word);DWORD flags=0;
            if(h!=INVALID_HANDLE_VALUE&&GetFileType(h)==FILE_TYPE_PIPE&&
               GetHandleInformation(h,&flags)&&(flags&HANDLE_FLAG_INHERIT))pipe[i]=h;
        }
        if(!pipe[0]||!pipe[1]||pipe[0]==pipe[1])return {};
        if(!SetHandleInformation(pipe[0],HANDLE_FLAG_INHERIT,0)||
           !SetHandleInformation(pipe[1],HANDLE_FLAG_INHERIT,0)){
            CloseHandle(pipe[0]);CloseHandle(pipe[1]);return {};
        }
        return std::unique_ptr<ExplicitPresentReceiver>(new ExplicitPresentReceiver(pipe[0],pipe[1]));
    }
    ~ExplicitPresentReceiver(){stop();}
    ExplicitPresentReceiver(const ExplicitPresentReceiver&)=delete;
    ExplicitPresentReceiver& operator=(const ExplicitPresentReceiver&)=delete;
    void start(EngineExitWatcher& engine,Ready ready,Deliver deliver){
        if(mThread.joinable()||mStopped.load()||!deliver||!ready)return;
        mThread=std::thread([this,&engine,ready=std::move(ready),deliver=std::move(deliver)]{run(engine,ready,deliver);});
    }
    void stop() noexcept {
        mStopped.store(true,std::memory_order_release);
        if(mThread.joinable()){
            // Reading is PeekNamedPipe then bounded reads, never a blocking
            // empty read. Cancel in case a malformed/stalled peer blocked a
            // write. Avoid a cancel-vs-enter race by checking completion.
            while(!mExited.load(std::memory_order_acquire)){
                CancelSynchronousIo(mThread.native_handle());
                Sleep(1);
            }
            mThread.join();
        }
        {std::lock_guard<std::mutex> l(mAcks->mutex);mAcks->closed=true;mAcks->count=0;}
        if(mRead){CloseHandle(mRead);mRead=nullptr;}
        if(mWrite){CloseHandle(mWrite);mWrite=nullptr;}
    }
private:
    struct AckQueue {
        std::mutex mutex;
        bool closed=false;
        std::array<present_ipc::RetireAck,3> pending{};size_t count=0;
        void push(const present_ipc::RetireAck& a) noexcept {
            std::lock_guard<std::mutex> l(mutex);
            // The producer has exactly three outstanding slots. Overflow is
            // a transport failure: reject channel and retain producer pins.
            if(!closed&&count<pending.size())pending[count++]=a;
            else closed=true;
        }
    };
    HANDLE mRead=nullptr,mWrite=nullptr;
    std::atomic<bool> mStopped{false},mExited{false};
    std::shared_ptr<AckQueue> mAcks=std::make_shared<AckQueue>();
    std::thread mThread;
    explicit ExplicitPresentReceiver(HANDLE r,HANDLE w):mRead(r),mWrite(w){}
    bool writeBytes(const uint8_t* bytes,DWORD len){
        DWORD at=0;
        while(at<len&&!mStopped.load(std::memory_order_acquire)){
            DWORD n=0;
            if(!WriteFile(mWrite,bytes+at,len-at,&n,nullptr)||!n)return false;
            at+=n;
        }
        return at==len;
    }
    bool flushAcks(){
        std::array<present_ipc::RetireAck,3> send{};size_t count=0;
        {std::lock_guard<std::mutex> l(mAcks->mutex);if(mAcks->closed)return false;
         count=mAcks->count;std::copy_n(mAcks->pending.begin(),count,send.begin());mAcks->count=0;}
        for(size_t i=0;i<count;++i){auto b=present_ipc::encodeAck(send[i]);if(!writeBytes(b.data(),DWORD(b.size())))return false;}
        return true;
    }
    bool readBytes(uint8_t* b,DWORD len,bool hello){
        DWORD at=0;
        while(at<len&&!mStopped.load(std::memory_order_acquire)){
            if(!hello&&!flushAcks())return false;
            DWORD available=0;
            if(!PeekNamedPipe(mRead,nullptr,0,nullptr,&available,nullptr))return false;
            if(!available){Sleep(1);continue;}
            DWORD n=0;
            if(!ReadFile(mRead,b+at,(std::min)(available,len-at),&n,nullptr)||!n)return false;
            at+=n;
        }
        return at==len;
    }
    void run(EngineExitWatcher& engine,const Ready& ready,const Deliver& deliver) noexcept {
        struct Exit { ExplicitPresentReceiver* self; ~Exit(){
            std::lock_guard<std::mutex> l(self->mAcks->mutex);
            self->mAcks->closed=true;
            if(self->mRead){CloseHandle(self->mRead);self->mRead=nullptr;}
            if(self->mWrite){CloseHandle(self->mWrite);self->mWrite=nullptr;}
            self->mExited.store(true,std::memory_order_release);
        }} done{this};
        try {
            std::array<uint8_t,present_ipc::kHelloBytes> hello{};
            present_ipc::Hello request;
            if(!readBytes(hello.data(),DWORD(hello.size()),true)||
               !present_ipc::decodeHello(hello.data(),hello.size(),request)||
               request.kind!=present_ipc::HelloKind::Engine)return;
            // The private inherited pipe alone is not enough to substitute
            // the engine: require the already authenticated exact watcher.
            while(!ready()&&!mStopped.load(std::memory_order_acquire))Sleep(5);
            if(mStopped.load(std::memory_order_acquire))return;
            const uint64_t remote=engine.duplicateReceiverProcess(request.enginePid);
            if(!remote)return;
            auto reply=present_ipc::encodeHello({present_ipc::HelloKind::Receiver,request.enginePid,
                                                GetCurrentProcessId(),remote});
            // Once written QEMU owns the process handle; on a partial/error
            // the peer is responsible for its own disconnect cleanup.
            if(!writeBytes(reply.data(),DWORD(reply.size())))return;
            present_ipc::ReceiveOrder order;
            for(;;){
                std::array<uint8_t,present_ipc::kPresentBytes> wire{};
                present_ipc::PresentPacket p;
                if(!readBytes(wire.data(),DWORD(wire.size()),false)||
                   !present_ipc::decodePresent(wire.data(),wire.size(),p)||!order.accept(p))return;
                auto weak=std::weak_ptr<AckQueue>(mAcks);
                // Construction only after private hello and verified
                // descriptors. It owns the seven receiver-local handles.
                auto lease=std::make_shared<PendingRendererFrame>(std::move(p),
                    [weak](const present_ipc::RetireAck& a){if(auto q=weak.lock())q->push(a);});
                deliver(std::move(lease));
            }
        }catch(...){/* Fail closed. Ordinary RGB continues. */}
    }
};
} // namespace android::fishtank
#endif
