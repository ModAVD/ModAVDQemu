// SPDX-License-Identifier: MIT
// Experimental decoupled GPU-only FSR generation and presentation.
#include "fsr-split-presenter.h"
#ifdef MODAVD_HOST_SUPER_RESOLUTION
#include "host-fsr1-spatial.h"
#endif

#include <filesystem>
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "host-d3d12-system.h"
#include "host-frame-upload.h"
#include <dxgi1_6.h>
#include <wrl/client.h>
#include "ffx_api.h"
#include "dx12/ffx_api_dx12.h"
#include "ffx_framegeneration.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include <thread>
using Microsoft::WRL::ComPtr;
namespace {
void hr(HRESULT x,const char* n){if(FAILED(x)){std::fprintf(stderr,"%s HRESULT=0x%08lx\n",n,(unsigned long)x);throw std::runtime_error(n);}}
void ck(ffxReturnCode_t x,const char* n){if(x!=FFX_API_RETURN_OK){std::fprintf(stderr,"%s FFX return=%u\n",n,unsigned(x));throw std::runtime_error(n);}}
struct Ffx {
 HMODULE dll=nullptr; ffxContext ctx=nullptr;
 PfnFfxCreateContext create=nullptr; PfnFfxDestroyContext destroy=nullptr;
 PfnFfxConfigure configure=nullptr; PfnFfxDispatch dispatch=nullptr; PfnFfxQuery query=nullptr;
 template<class T> T load(const char*n){auto p=reinterpret_cast<T>(GetProcAddress(dll,n));if(!p)throw std::runtime_error(n);return p;}
 Ffx(const std::wstring& dir){
  const auto path=std::filesystem::path(dir)/L"amd_fidelityfx_loader_dx12.dll";
  if(!path.is_absolute())throw std::runtime_error("FSR SDK path must be absolute");
  dll=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
  if(!dll)throw std::runtime_error("official AMD loader unavailable in executable directory");
  try {create=load<PfnFfxCreateContext>("ffxCreateContext"); destroy=load<PfnFfxDestroyContext>("ffxDestroyContext");
  configure=load<PfnFfxConfigure>("ffxConfigure"); dispatch=load<PfnFfxDispatch>("ffxDispatch");query=load<PfnFfxQuery>("ffxQuery");}
  catch(...){FreeLibrary(dll);dll=nullptr;throw;}
 }
 ~Ffx(){if(ctx)destroy(&ctx,nullptr);if(dll)FreeLibrary(dll);}
};
struct Dx {
 ComPtr<ID3D12Device> dev;ComPtr<ID3D12CommandQueue> queue;ComPtr<ID3D12CommandAllocator> alloc;
 ComPtr<ID3D12GraphicsCommandList> cmd;ComPtr<ID3D12Fence> fence;HANDLE event=nullptr;UINT64 serial=0;
 UINT W=0,H=0;
 Dx(DXGI_GPU_PREFERENCE preference, bool sharedFence=false){
  ComPtr<IDXGIFactory6> factory;hr(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)),"factory");
  for(UINT i=0;;i++){ComPtr<IDXGIAdapter1> a;HRESULT r=factory->EnumAdapterByGpuPreference(i,preference,IID_PPV_ARGS(&a));if(r==DXGI_ERROR_NOT_FOUND)break;hr(r,"adapter");DXGI_ADAPTER_DESC1 d{};a->GetDesc1(&d);
   if(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;
   if(SUCCEEDED(createHostD3D12Device(a.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&dev)))){std::printf("FSR GPU %ls\n",d.Description);break;}}
  if(!dev)throw std::runtime_error("D3D12 hardware adapter unavailable");
  D3D12_COMMAND_QUEUE_DESC q{};q.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;hr(dev->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)),"queue");
  hr(dev->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&alloc)),"allocator");
  hr(dev->CreateCommandList(0,q.Type,alloc.Get(),nullptr,IID_PPV_ARGS(&cmd)),"command list");
  hr(dev->CreateFence(0,sharedFence?D3D12_FENCE_FLAGS(D3D12_FENCE_FLAG_SHARED|D3D12_FENCE_FLAG_SHARED_CROSS_ADAPTER):D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"fence");
  event=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!event)throw std::runtime_error("event");
 }
 ~Dx(){if(event)CloseHandle(event);}
 void submit(){
  hr(cmd->Close(),"close command list");ID3D12CommandList* ls[]={cmd.Get()};queue->ExecuteCommandLists(1,ls);
  hr(queue->Signal(fence.Get(),++serial),"signal");hr(fence->SetEventOnCompletion(serial,event),"fence wait");
  if(WaitForSingleObject(event,30000)!=WAIT_OBJECT_0)throw std::runtime_error("GPU completion timeout");
  hr(alloc->Reset(),"reset allocator");hr(cmd->Reset(alloc.Get(),nullptr),"reset list");
 }
 ComPtr<ID3D12Resource> buffer(UINT64 n,D3D12_HEAP_TYPE type,D3D12_RESOURCE_STATES state){
  D3D12_HEAP_PROPERTIES heap{};heap.Type=type;heap.CreationNodeMask=heap.VisibleNodeMask=1;
  D3D12_RESOURCE_DESC d{};d.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;d.Width=n;d.Height=1;d.DepthOrArraySize=1;d.MipLevels=1;d.SampleDesc.Count=1;d.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ComPtr<ID3D12Resource> r;hr(dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&d,state,nullptr,IID_PPV_ARGS(&r)),"buffer");return r;
 }
 ComPtr<ID3D12Resource> image(DXGI_FORMAT fmt,D3D12_RESOURCE_FLAGS flags,D3D12_RESOURCE_STATES state,unsigned width=0,unsigned height=0){
  D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;heap.CreationNodeMask=heap.VisibleNodeMask=1;
  D3D12_RESOURCE_DESC d{};d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;d.Width=width?width:W;d.Height=height?height:H;d.DepthOrArraySize=1;d.MipLevels=1;d.SampleDesc.Count=1;d.Format=fmt;d.Layout=D3D12_TEXTURE_LAYOUT_UNKNOWN;d.Flags=flags;
  ComPtr<ID3D12Resource> r;hr(dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&d,state,nullptr,IID_PPV_ARGS(&r)),"texture");return r;
 }
 void barrier(ID3D12Resource* r,D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after){if(before==after)return;D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;b.Transition.pResource=r;b.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;b.Transition.StateBefore=before;b.Transition.StateAfter=after;cmd->ResourceBarrier(1,&b);}
 struct Transfer{ComPtr<ID3D12Resource> buf;D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};UINT64 n=0;};
 Transfer transfer(ID3D12Resource* r,D3D12_HEAP_TYPE t){
  Transfer x;auto d=r->GetDesc();dev->GetCopyableFootprints(&d,0,1,0,&x.fp,nullptr,nullptr,&x.n);
  x.buf=buffer(x.n,t,t==D3D12_HEAP_TYPE_UPLOAD?D3D12_RESOURCE_STATE_GENERIC_READ:D3D12_RESOURCE_STATE_COPY_DEST);return x;
 }
 D3D12_TEXTURE_COPY_LOCATION location(Transfer& t){D3D12_TEXTURE_COPY_LOCATION l{};l.pResource=t.buf.Get();l.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;l.PlacedFootprint=t.fp;return l;}
 D3D12_TEXTURE_COPY_LOCATION location(ID3D12Resource* r){D3D12_TEXTURE_COPY_LOCATION l{};l.pResource=r;l.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;return l;}
 void upload(ID3D12Resource* r,Transfer& t,const void* bytes,UINT rowBytes,D3D12_RESOURCE_STATES prior){
  void* p=nullptr;D3D12_RANGE noRead{0,0};hr(t.buf->Map(0,&noRead,&p),"map upload");
  for(UINT y=0;y<H;y++)memcpy(static_cast<uint8_t*>(p)+t.fp.Offset+size_t(y)*t.fp.Footprint.RowPitch,static_cast<const uint8_t*>(bytes)+size_t(y)*rowBytes,rowBytes);t.buf->Unmap(0,nullptr);
  barrier(r,prior,D3D12_RESOURCE_STATE_COPY_DEST);auto src=location(t),dst=location(r);cmd->CopyTextureRegion(&dst,0,0,0,&src,nullptr);barrier(r,D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
 }

};
} // namespace
#include <atomic>
#include <mutex>
#include <condition_variable>
#include "host-fg-frame-ring.h"

namespace modavd {
namespace {
using Clock=std::chrono::steady_clock;
constexpr auto SourceState=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto GeneratedState=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
// Keep four SDK generation jobs plus two presentation-owned surfaces.
constexpr size_t SlotCount=6;
// FSR 3.1.6's two CPU Prepare descriptors are consumed synchronously by
// the same owning thread before another frame configures. The DX12 backend
// FFX_MAX_QUEUED_FRAMES=4 protects GPU-visible ring storage. Single-queue
// commands execute in order. Expand host slot storage independently of
// this fixed SDK GPU-visible resource bound, not an FPS/time threshold.
constexpr uint64_t MaxOutstandingGeneration=4;
static_assert(SlotCount>=MaxOutstandingGeneration);
using Ring=fg::FrameRing<SlotCount>;
struct UniqueEvent {
    HANDLE h=nullptr;
    UniqueEvent()=default;
    explicit UniqueEvent(HANDLE value):h(value){}
    ~UniqueEvent(){if(h)CloseHandle(h);}
    UniqueEvent(const UniqueEvent&)=delete;
    UniqueEvent& operator=(const UniqueEvent&)=delete;
};
void transition(ID3D12GraphicsCommandList* cmd,ID3D12Resource* r,D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after){
    if(before==after)return;
    D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition={r,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,before,after};
    cmd->ResourceBarrier(1,&b);
}
void runList(ID3D12CommandQueue* queue,ID3D12GraphicsCommandList* list){
    hr(list->Close(),"close command list");ID3D12CommandList* lists[]={list};queue->ExecuteCommandLists(1,lists);
}
void makeList(ID3D12Device* device,ID3D12CommandAllocator* alloc,ComPtr<ID3D12GraphicsCommandList>& list){
    hr(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,alloc,nullptr,IID_PPV_ARGS(&list)),"create command list");
    hr(list->Close(),"initial close");
}
} // namespace

struct FsrSplitPresenter::Impl {
    struct Slot {
        Dx::Transfer upload;
        ComPtr<ID3D12Resource> real,generated,shareReal,shareGenerated,outReal,outGenerated;
        ComPtr<ID3D12CommandAllocator> genAlloc,presAlloc;
        ComPtr<ID3D12GraphicsCommandList> genCmd,generatedCopy,realCopy;
        uint8_t* mapped=nullptr;
        ~Slot(){if(mapped)upload.buf->Unmap(0,nullptr);}
    };

    // All FFX API/context calls occur on the submit/open/close owner thread.
    std::unique_ptr<Dx> dx,outputDx;
    Dx* displayDx=nullptr;
    ComPtr<ID3D12Fence> outputGenFence;
    std::unique_ptr<Ffx> api;
    ComPtr<ID3D12Resource> depth,motion;
    Dx::Transfer depthUpload,motionUpload;
    Slot gpu[SlotCount];
    ffxCreateBackendDX12Desc backend{};
    ffxOverrideVersion overrideVersion{};
    ffxCreateContextDescFrameGenerationVersion apiVersion{};
    ffxCreateContextDescFrameGeneration create{};
    bool enabled=true;
    unsigned spatialTarget=0,outputWidth=0,outputHeight=0;
#ifdef MODAVD_HOST_SUPER_RESOLUTION
    std::unique_ptr<modavd::HostFsr1SpatialPass> spatial;
#endif
    uint64_t frameID=0,previousSource=0;
    bool resetNext=true;

    // Presenter thread owns queue recording, swapchain, and presentation pacing.
    ComPtr<ID3D12CommandQueue> presentationQueue;
    ComPtr<ID3D12Fence> presentationFence;
    uint64_t presentationSerial=0;
    ComPtr<IDXGISwapChain4> swap;
    ComPtr<IDXGIFactory6> factory;
    bool tearing=false;
    HWND hwnd=nullptr;
    UniqueEvent stop{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    UniqueEvent presentDrain{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    UniqueEvent frameLatency;
    UniqueEvent pacingTimer;
    bool offscreen=false;
    float offscreenDelayMs=0;
    ComPtr<ID3D12Resource> offscreenOutput;

    mutable std::mutex mutex;
    std::condition_variable cv;
    Ring ring;
    std::thread worker;
    bool startupDone=false,readyNotified=false;
    Observer observer;
    std::string fatal;
    std::atomic<uint32_t> lastDxgiCount{0};
    std::atomic<uint64_t> presentRetries{0};

    ~Impl(){
        // close() has already joined and drained; no SDK callback threads exist.
        if(api&&api->ctx){api->destroy(&api->ctx,nullptr);api->ctx=nullptr;}
        swap.Reset();
    }

    void notify()noexcept{
        // Observer is immutable until worker joins. Never call under state lock.
        if(observer)try{observer();}catch(...){}
    }
    void setFailure(const std::string& reason)noexcept{
        bool first=false;
        try {
            {std::lock_guard<std::mutex> lock(mutex);
             ring.stop();startupDone=true;if(fatal.empty()){fatal=reason;first=true;}}
            SetEvent(stop.h);cv.notify_all();if(first)notify();
        }catch(...){SetEvent(stop.h);cv.notify_all();}
    }
    bool stopping()const{return WaitForSingleObject(stop.h,0)==WAIT_OBJECT_0;}
    uint64_t completed(ID3D12Fence* fence)const{
        const auto value=fence->GetCompletedValue();
        if(value==UINT64_MAX){hr(dx->dev->GetDeviceRemovedReason(),"GPU removed");throw std::runtime_error("GPU fence unavailable");}
        return value;
    }
    void waitFence(ID3D12Fence* fence,uint64_t value,HANDLE event)const{
        if(completed(fence)>=value)return;
        hr(fence->SetEventOnCompletion(value,event),"set fence event");
        const auto result=WaitForSingleObject(event,30000);
        if(result!=WAIT_OBJECT_0)throw std::runtime_error("GPU drain timeout");
        if(completed(fence)<value)throw std::runtime_error("GPU fence incomplete");
    }
    void drainGpu(){
        // Called only by the owner after presenter is idle or joined. The
        // generation queue never depends on the presentation queue.
        if(dx&&dx->queue&&dx->fence){
            const auto v=++dx->serial;hr(dx->queue->Signal(dx->fence.Get(),v),"drain generation");
            waitFence(dx->fence.Get(),v,dx->event);
        }
        if(presentationQueue&&presentationFence){
            const auto v=++presentationSerial;
            hr(presentationQueue->Signal(presentationFence.Get(),v),"drain presentation");
            waitFence(presentationFence.Get(),v,presentDrain.h);
        }
    }
    void requestStop(){
        {std::lock_guard<std::mutex> lock(mutex);ring.stop();}
        if(stop.h)SetEvent(stop.h);
        cv.notify_all();
    }
    bool shutdown(){
        requestStop();
        if(worker.joinable())worker.join();
        observer={};
        try{drainGpu();return true;}
        catch(const std::exception& e){
            // Device removal releases the driver's work; a valid but non-
            // responsive device is not safe to release resources from.
            if(dx&&dx->dev&&FAILED(dx->dev->GetDeviceRemovedReason()))return true;
            {std::lock_guard<std::mutex> lock(mutex);if(fatal.empty())fatal=e.what();}
            return false;
        }
    }

    void initSdk(const std::wstring& dir,unsigned w,unsigned h){
        api=std::make_unique<Ffx>(dir);
        ffxQueryDescGetVersions v{};v.header.type=FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
        v.createDescType=FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;v.device=dx->dev.Get();
        uint64_t count=0;v.outputCount=&count;ck(api->query(nullptr,&v.header),"query provider count");
        if(!count||count>64)throw std::runtime_error("invalid provider count");
        std::vector<uint64_t> ids(count);std::vector<const char*> names(count);
        v.versionIds=ids.data();v.versionNames=names.data();ck(api->query(nullptr,&v.header),"query providers");
        uint64_t selected=0;for(size_t i=0;i<count;++i)if(names[i]&&std::strcmp(names[i],"3.1.6")==0)selected=ids[i];
        if(!selected)throw std::runtime_error("FSR 3.1.6 provider unavailable");
        backend.header.type=FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;backend.device=dx->dev.Get();
        overrideVersion.header.type=FFX_API_DESC_TYPE_OVERRIDE_VERSION;overrideVersion.header.pNext=&backend.header;overrideVersion.versionId=selected;
        apiVersion.header.type=FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;apiVersion.header.pNext=&overrideVersion.header;apiVersion.version=FFX_FRAMEGENERATION_VERSION;
        create.header.type=FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;create.header.pNext=&apiVersion.header;
        create.displaySize={w,h};create.maxRenderSize={w,h};create.flags=0;create.backBufferFormat=ffxApiGetSurfaceFormatDX12(DXGI_FORMAT_R8G8B8A8_UNORM);
        ck(api->create(&api->ctx,&create.header,nullptr),"create FG context");
        ffxQueryGetProviderVersion actual{};actual.header.type=FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        ck(api->query(&api->ctx,&actual.header),"query provider version");
        if(actual.versionId!=selected||!actual.versionName||std::strcmp(actual.versionName,"3.1.6"))throw std::runtime_error("wrong FSR provider");
        printf("FG split provider=%s\n",actual.versionName);
        depth=dx->image(DXGI_FORMAT_R32_FLOAT,D3D12_RESOURCE_FLAG_NONE,SourceState);
        motion=dx->image(DXGI_FORMAT_R32G32_FLOAT,D3D12_RESOURCE_FLAG_NONE,SourceState);
        depthUpload=dx->transfer(depth.Get(),D3D12_HEAP_TYPE_UPLOAD);
        motionUpload=dx->transfer(motion.Get(),D3D12_HEAP_TYPE_UPLOAD);
        std::fprintf(stderr,"HOST_FG_INPUT provider=fsr_split mode=rgb_compat depth=constant_0.5 motion=zero game_inputs=0\n");
        std::vector<float> dep(size_t(w)*h,.5f),mv(size_t(w)*h*2,0.f);
        dx->upload(depth.Get(),depthUpload,dep.data(),w*4,SourceState);
        dx->upload(motion.Get(),motionUpload,mv.data(),w*8,SourceState);dx->submit();
    }

    void makeSharedTexture(ComPtr<ID3D12Resource>& input,ComPtr<ID3D12Resource>& output) {
        D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;heap.CreationNodeMask=heap.VisibleNodeMask=1;
        D3D12_RESOURCE_DESC desc{};desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;desc.Width=dx->W;
        desc.Height=dx->H;desc.DepthOrArraySize=1;desc.MipLevels=1;desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count=1;desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
        auto flags=D3D12_HEAP_FLAGS(D3D12_HEAP_FLAG_SHARED|D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER);
        hr(dx->dev->CreateCommittedResource(&heap,flags,&desc,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&input)),"cross GPU texture");
        UniqueEvent handle;
        hr(dx->dev->CreateSharedHandle(input.Get(),nullptr,GENERIC_ALL,nullptr,&handle.h),"share texture handle");
        hr(outputDx->dev->OpenSharedHandle(handle.h,IID_PPV_ARGS(&output)),"open cross GPU texture");
    }
    void toShared(ID3D12GraphicsCommandList* cmd,ID3D12Resource* from,ID3D12Resource* to,D3D12_RESOURCE_STATES state){
        transition(cmd,from,state,D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(cmd,to,D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_COPY_DEST);
        auto src=dx->location(from),dst=dx->location(to);cmd->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
        transition(cmd,to,D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_COMMON);
        transition(cmd,from,D3D12_RESOURCE_STATE_COPY_SOURCE,state);
    }
    void open(HWND window,unsigned w,unsigned h,const std::wstring& dir,bool on,Observer o,bool qa,float delay,bool preferMulti=true,unsigned srTarget=0){
        if(!stop.h||!presentDrain.h||(!qa&&!window)||!w||!h)throw std::runtime_error("invalid split presenter configuration");
        hwnd=window;observer=std::move(o);enabled=on;offscreen=qa;offscreenDelayMs=delay;spatialTarget=srTarget;
        dx=std::make_unique<Dx>(preferMulti?DXGI_GPU_PREFERENCE_MINIMUM_POWER:DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,preferMulti);dx->W=w;dx->H=h;
        displayDx=dx.get();
        if(preferMulti){
            outputDx=std::make_unique<Dx>(DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE);
            outputDx->W=w;outputDx->H=h;
            const auto low=dx->dev->GetAdapterLuid(),high=outputDx->dev->GetAdapterLuid();
            if(low.HighPart==high.HighPart&&low.LowPart==high.LowPart)outputDx.reset();
            else{
                displayDx=outputDx.get();
                UniqueEvent fenceHandle;
                hr(dx->dev->CreateSharedHandle(dx->fence.Get(),nullptr,GENERIC_ALL,nullptr,&fenceHandle.h),"share generation fence");
                hr(displayDx->dev->OpenSharedHandle(fenceHandle.h,IID_PPV_ARGS(&outputGenFence)),"open generation fence");
                std::fprintf(stderr,"HOST_FSR cross-adapter GPU bridge active\n");
            }
        }
        if(!outputDx)outputGenFence=dx->fence;
        D3D12_COMMAND_QUEUE_DESC q{};q.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;
        hr(displayDx->dev->CreateCommandQueue(&q,IID_PPV_ARGS(&presentationQueue)),"presentation queue");
        hr(displayDx->dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&presentationFence)),"presentation fence");
        if(enabled)initSdk(dir,w,h);
        for(auto& slot:gpu){
            slot.real=dx->image(DXGI_FORMAT_R8G8B8A8_UNORM,D3D12_RESOURCE_FLAG_NONE,SourceState);
            if(enabled)slot.generated=dx->image(DXGI_FORMAT_R8G8B8A8_UNORM,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,GeneratedState);
            if(outputDx){
                makeSharedTexture(slot.shareReal,slot.outReal);
                if(enabled)makeSharedTexture(slot.shareGenerated,slot.outGenerated);
            }
            slot.upload=dx->transfer(slot.real.Get(),D3D12_HEAP_TYPE_UPLOAD);
            D3D12_RANGE noRead{0,0};hr(slot.upload.buf->Map(0,&noRead,reinterpret_cast<void**>(&slot.mapped)),"map source upload");
            hr(dx->dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&slot.genAlloc)),"generation allocator");
            makeList(dx->dev.Get(),slot.genAlloc.Get(),slot.genCmd);
            hr(displayDx->dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&slot.presAlloc)),"presentation allocator");
            makeList(displayDx->dev.Get(),slot.presAlloc.Get(),slot.generatedCopy);
            makeList(displayDx->dev.Get(),slot.presAlloc.Get(),slot.realCopy);
        }
        worker=std::thread([this]{presentationLoop();});
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock,[&]{return startupDone;});
        if(ring.stopped())throw std::runtime_error(fatal.empty()?"presentation startup failed":fatal);
    }

    SubmitResult submit(const uint8_t* pixels,size_t stride,float delta,bool reset,bool rgb888){
        if(!pixels||stride<size_t(dx->W)*(rgb888?3:4)||!std::isfinite(delta)||delta<=0){
            setFailure("invalid source input");return SubmitResult::Failed;
        }
        std::optional<size_t> idx;
        uint64_t seq=0,genValue=0;
        try{
            auto gd=completed(dx->fence.Get()),pd=completed(presentationFence.Get());
            {
                std::lock_guard<std::mutex> lock(mutex);
                if(!fatal.empty()||ring.stopped())return SubmitResult::Failed;
                seq=ring.incoming();
                if(dx->serial-gd>=MaxOutstandingGeneration){ring.rejectGeneration();resetNext=true;return SubmitResult::Dropped;}
                idx=ring.acquire(gd,pd);
                if(!idx){resetNext=true;return SubmitResult::Dropped;}
            }
            auto& slot=gpu[*idx];auto* cmd=slot.genCmd.Get();
            hr(slot.genAlloc->Reset(),"generation allocator reset");
            hr(cmd->Reset(slot.genAlloc.Get(),nullptr),"generation list reset");
            const auto w=dx->W,h=dx->H;
            copyHostFrameToRgba(slot.mapped+slot.upload.fp.Offset,slot.upload.fp.Footprint.RowPitch,pixels,stride,w,h,rgb888);
            transition(cmd,slot.real.Get(),SourceState,D3D12_RESOURCE_STATE_COPY_DEST);
            auto src=dx->location(slot.upload),dst=dx->location(slot.real.Get());
            cmd->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
            transition(cmd,slot.real.Get(),D3D12_RESOURCE_STATE_COPY_DEST,SourceState);

            const bool historyReset=reset||resetNext||!previousSource||seq!=previousSource+1;
            if(enabled){
                ffxConfigureDescFrameGeneration cfg{};cfg.header.type=FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
                cfg.frameGenerationEnabled=true;cfg.flags=FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;
                cfg.generationRect={0,0,int(w),int(h)};cfg.frameID=frameID;
                ck(api->configure(&api->ctx,&cfg.header),"configure split framegen");
                ffxDispatchDescFrameGenerationPrepareV2 prep{};prep.header.type=FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
                prep.frameID=frameID;prep.flags=cfg.flags;prep.commandList=cmd;prep.renderSize={w,h};
                prep.motionVectorScale={1,1};prep.frameTimeDelta=delta;prep.reset=historyReset;
                prep.cameraNear=.1f;prep.cameraFar=100.f;prep.cameraFovAngleVertical=1.0472f;prep.viewSpaceToMetersFactor=1.f;
                prep.cameraUp[1]=1.f;prep.cameraRight[0]=1.f;prep.cameraForward[2]=1.f;
                prep.depth=ffxApiGetResourceDX12(depth.Get());prep.motionVectors=ffxApiGetResourceDX12(motion.Get());
                ck(api->dispatch(&api->ctx,&prep.header),"prepare split framegen");
                ffxDispatchDescFrameGeneration fg{};fg.header.type=FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;fg.commandList=cmd;
                fg.presentColor=ffxApiGetResourceDX12(slot.real.Get());
                fg.outputs[0]=ffxApiGetResourceDX12(slot.generated.Get(),FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
                fg.numGeneratedFrames=1;fg.reset=historyReset;fg.backbufferTransferFunction=FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
                fg.minMaxLuminance[0]=0;fg.minMaxLuminance[1]=1000;fg.generationRect=cfg.generationRect;fg.frameID=frameID;
                ck(api->dispatch(&api->ctx,&fg.header),"dispatch split framegen");
                D3D12_RESOURCE_BARRIER ordered{};ordered.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;ordered.UAV.pResource=slot.generated.Get();
                cmd->ResourceBarrier(1,&ordered);
            }
            if(outputDx){
                toShared(cmd,slot.real.Get(),slot.shareReal.Get(),SourceState);
                if(enabled&&!historyReset)toShared(cmd,slot.generated.Get(),slot.shareGenerated.Get(),GeneratedState);
            }
            // Publish only after the generation-fence signal is enqueued.
            genValue=++dx->serial;runList(dx->queue.Get(),cmd);
            hr(dx->queue->Signal(dx->fence.Get(),genValue),"generation signal");
            {std::lock_guard<std::mutex> lock(mutex);
             ring.publish(*idx,{seq,previousSource,genValue,0,delta,enabled&&!historyReset});}
            previousSource=seq;resetNext=false;++frameID;
            cv.notify_one();return SubmitResult::Accepted;
        }catch(const std::exception& e){
            if(idx){
                std::lock_guard<std::mutex> lock(mutex);ring.abandon(*idx,genValue);
            }
            setFailure(e.what());return SubmitResult::Failed;
        }
    }

    bool waitUntil(Clock::time_point deadline){
        if(stopping())return false;
        auto remaining=deadline-Clock::now();if(remaining<=Clock::duration::zero())return true;
        if(pacingTimer.h){
            auto units=std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count()/100;
            LARGE_INTEGER due{};due.QuadPart=-std::max<int64_t>(1,units);
            if(SetWaitableTimer(pacingTimer.h,&due,0,nullptr,nullptr,FALSE)){
                HANDLE handles[]={stop.h,pacingTimer.h};
                auto r=WaitForMultipleObjects(2,handles,FALSE,INFINITE);
                if(r==WAIT_OBJECT_0)return false;
                if(r==WAIT_OBJECT_0+1)return true;
                throw std::runtime_error("pacing timer wait failed");
            }
        }
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait_until(lock,deadline,[this]{return ring.stopped();});
        return !ring.stopped();
    }
    bool waitFrameLatency(){
        if(offscreen)return !stopping();
        HANDLE handles[]={stop.h,frameLatency.h};
        const auto r=WaitForMultipleObjects(2,handles,FALSE,INFINITE);
        if(r==WAIT_OBJECT_0)return false;
        if(r!=WAIT_OBJECT_0+1)throw std::runtime_error("DXGI latency wait failed");
        return true;
    }
    void openOutput(){
        outputWidth=dx->W;outputHeight=dx->H;
#ifdef MODAVD_HOST_SUPER_RESOLUTION
        auto extent=hostSpatialExtent(dx->W,dx->H,spatialTarget);
        outputWidth=extent.width;outputHeight=extent.height;
        if(outputWidth>dx->W&&outputHeight>dx->H){
            spatial=std::make_unique<HostFsr1SpatialPass>();
            spatial->open(displayDx->dev.Get(),dx->W,dx->H,outputWidth,outputHeight);
            std::fprintf(stderr,"HOST_SR FSR1 EASU+RCAS %ux%u -> %ux%u\n",dx->W,dx->H,outputWidth,outputHeight);
        }
#else
        if(spatialTarget)throw std::runtime_error("host super resolution unavailable");
#endif
        // Available on modern supported Windows. Fall back to interruptible CV
        // if high-resolution waitable timers are unavailable, never busy-spin.
        pacingTimer.h=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
        if(offscreen){
            offscreenOutput=displayDx->image(DXGI_FORMAT_R8G8B8A8_UNORM,D3D12_RESOURCE_FLAG_NONE,D3D12_RESOURCE_STATE_COPY_DEST,outputWidth,outputHeight);
            return;
        }
        hr(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)),"presentation factory");
        BOOL allow=FALSE;if(SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,&allow,sizeof(allow))))tearing=allow;
        DXGI_SWAP_CHAIN_DESC1 desc{};desc.Width=outputWidth;desc.Height=outputHeight;
        desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;
        desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=3;
        desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;desc.Scaling=DXGI_SCALING_STRETCH;
        desc.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
        desc.Flags=DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT|(tearing?DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING:0);
        ComPtr<IDXGISwapChain1> plain;
        hr(factory->CreateSwapChainForHwnd(presentationQueue.Get(),hwnd,&desc,nullptr,nullptr,&plain),"create presentation swapchain");
        hr(plain.As(&swap),"query presentation swapchain");
        factory->MakeWindowAssociation(hwnd,DXGI_MWA_NO_ALT_ENTER);
        // Two frame-latency slots in DXGI's three-buffer flip chain allow
        // presentation copy/render overlap without an unbounded queue.
        hr(swap->SetMaximumFrameLatency(2),"set DXGI maximum frame latency");
        frameLatency.h=swap->GetFrameLatencyWaitableObject();
        if(!frameLatency.h)throw std::runtime_error("DXGI frame-latency object unavailable");
    }
    bool copyAndPresent(Slot& slot,bool generated){
        auto* list=generated?slot.generatedCopy.Get():slot.realCopy.Get();
        auto* image=outputDx?(generated?slot.outGenerated.Get():slot.outReal.Get()):(generated?slot.generated.Get():slot.real.Get());
        auto state=outputDx?D3D12_RESOURCE_STATE_COMMON:(generated?GeneratedState:SourceState);
        ComPtr<ID3D12Resource> destination;
        if(offscreen)destination=offscreenOutput;
        else hr(swap->GetBuffer(swap->GetCurrentBackBufferIndex(),IID_PPV_ARGS(&destination)),"get presentation backbuffer");
        hr(list->Reset(slot.presAlloc.Get(),nullptr),"presentation list reset");
#ifdef MODAVD_HOST_SUPER_RESOLUTION
        if(spatial)spatial->record(list,image,state,destination.Get(),offscreen?D3D12_RESOURCE_STATE_COPY_DEST:D3D12_RESOURCE_STATE_PRESENT);
        else
#endif
        {
            transition(list,image,state,D3D12_RESOURCE_STATE_COPY_SOURCE);
            if(!offscreen)transition(list,destination.Get(),D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_DEST);
            auto src=dx->location(image),dst=dx->location(destination.Get());
            list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
            if(!offscreen)transition(list,destination.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PRESENT);
            transition(list,image,D3D12_RESOURCE_STATE_COPY_SOURCE,state);
        }
        runList(presentationQueue.Get(),list);
        if(offscreen){
            if(offscreenDelayMs>0){
                auto deadline=Clock::now()+std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double,std::milli>(offscreenDelayMs));
                return waitUntil(deadline);
            }
            return !stopping();
        }
        DXGI_PRESENT_PARAMETERS params{};
        const UINT flags=DXGI_PRESENT_DO_NOT_WAIT|(tearing?DXGI_PRESENT_ALLOW_TEARING:0);
        while(!stopping()){
            auto result=swap->Present1(0,flags,&params);
            if(result==DXGI_ERROR_WAS_STILL_DRAWING){
                ++presentRetries;
                // In the rare race between waitable readiness and Present,
                // park (and remain cancellable), then retry the same buffer.
                if(!waitUntil(Clock::now()+std::chrono::milliseconds(1)))return false;
                continue;
            }
            if(result==DXGI_STATUS_OCCLUDED)return false;
            hr(result,"DXGI present");
            if(result!=S_OK)return false;
            UINT count=0;if(SUCCEEDED(swap->GetLastPresentCount(&count)))lastDxgiCount.store(count,std::memory_order_relaxed);
            return true;
        }
        return false;
    }

    void presentationLoop()noexcept{
        try{
            openOutput();
            {std::lock_guard<std::mutex> lock(mutex);startupDone=true;}cv.notify_all();
            while(!stopping()){
                std::optional<size_t> idx;Ring::Job job;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    cv.wait(lock,[this]{return ring.stopped()||ring.hasReady();});
                    if(ring.stopped())break;
                    idx=ring.take();if(!idx)continue;job=ring.slot(*idx).job;
                }
                auto& slot=gpu[*idx];
                bool didGenerated=false,didReal=false;
                // Wait only on the GPU presentation queue. Generation queue
                // never waits on DWM, frame-latency objects or this queue.
                hr(presentationQueue->Wait(outputGenFence.Get(),job.generationFence),"presentation waits for generation");
                if(waitFrameLatency()){
                    hr(slot.presAlloc->Reset(),"presentation allocator reset");
                    bool gen=false;
                    {std::lock_guard<std::mutex> lock(mutex);gen=ring.shouldInterpolate(*idx);}
                    if(gen){
                        const auto deadline=Clock::now()+std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double,std::milli>(job.periodMs*.5));
                        didGenerated=copyAndPresent(slot,true);
                        if((!didGenerated||waitUntil(deadline))&&waitFrameLatency())didReal=copyAndPresent(slot,false);
                    }else didReal=copyAndPresent(slot,false);
                }
                // This covers all source texture reads, including copies for a
                // Present that was cancelled or returned an occlusion status.
                const auto fenceValue=++presentationSerial;
                hr(presentationQueue->Signal(presentationFence.Get(),fenceValue),"presentation signal");
                bool announce=false;
                {std::lock_guard<std::mutex> lock(mutex);
                 ring.retire(*idx,fenceValue,didGenerated,didReal);
                 if(didReal&&!readyNotified){readyNotified=true;announce=true;}}
                cv.notify_all();if(announce)notify();
            }
        }catch(const std::exception& e){setFailure(e.what());}
        catch(...){setFailure("presentation thread failed");}
    }
    Stats stats()const{
        std::lock_guard<std::mutex> lock(mutex);const auto r=ring.stats();
        Stats s{};s.ingress=r.ingress;s.accepted=r.accepted;s.generationBusy=r.generationBusy;s.ringBusy=r.ringBusy;s.evictedReal=r.evictedReal;
        s.presentedReal=offscreen?0:r.deliveredReal;s.presentedGenerated=offscreen?0:r.deliveredGenerated;
        s.skippedGenerated=r.skippedGenerated;s.droppedReal=r.droppedReal;s.stoppedReal=r.stoppedReal;s.failedReal=r.failedReal;
        s.presentBackpressure=presentRetries.load(std::memory_order_relaxed);
        s.offscreenCopies=offscreen?r.deliveredReal+r.deliveredGenerated:0;
        s.dxgiPresentCount=lastDxgiCount.load(std::memory_order_relaxed);s.failed=!fatal.empty();return s;
    }
    std::string error()const{std::lock_guard<std::mutex> lock(mutex);return fatal;}
    void drain(){
        {std::unique_lock<std::mutex> lock(mutex);
         if(!cv.wait_for(lock,std::chrono::seconds(30),[this]{return !fatal.empty()||!ring.active();}))throw std::runtime_error("presentation drain timeout");
         if(!fatal.empty())throw std::runtime_error(fatal);}
        drainGpu();
    }
};

FsrSplitPresenter::FsrSplitPresenter()=default;
FsrSplitPresenter::~FsrSplitPresenter(){close();}
bool FsrSplitPresenter::open(HWND hwnd,unsigned w,unsigned h,const std::wstring& dir,bool enable,Observer observer,unsigned spatialTarget){
    close();failure.clear();
    try{impl=std::make_unique<Impl>();impl->open(hwnd,w,h,dir,enable,observer,false,0,true,spatialTarget);return true;}
    catch(const std::exception& e){
        std::fprintf(stderr,"HOST_FSR cross-adapter initialization failed: %s; trying single adapter\n",e.what());
        failure=e.what();
        if(impl&&!impl->shutdown()){(void)impl.release();return false;}
        impl.reset();failure.clear();
    }
    try{impl=std::make_unique<Impl>();impl->open(hwnd,w,h,dir,enable,std::move(observer),false,0,false,spatialTarget);return true;}
    catch(const std::exception& e){failure=e.what();close();return false;}
}
#ifdef MODAVD_FG_OFFSCREEN_QA
bool FsrSplitPresenter::openOffscreen(unsigned w,unsigned h,const std::wstring& dir,float delayMs,unsigned spatialTarget,bool frameGeneration){
    close();failure.clear();
    try{impl=std::make_unique<Impl>();impl->open(nullptr,w,h,dir,frameGeneration,{},true,delayMs,true,spatialTarget);return true;}
    catch(const std::exception& e){failure=e.what();close();return false;}
}
#endif
FsrSplitPresenter::SubmitResult FsrSplitPresenter::submit(const uint8_t* p,size_t stride,float delta,bool reset,bool rgb888){
    if(!impl){failure="split presenter not open";return SubmitResult::Failed;}
    return impl->submit(p,stride,delta,reset,rgb888);
}
bool FsrSplitPresenter::present(const uint8_t* p,size_t stride,float delta,bool reset,bool rgb888){
    return submit(p,stride,delta,reset,rgb888)!=SubmitResult::Failed;
}
FsrSplitPresenter::Stats FsrSplitPresenter::stats()const{return impl?impl->stats():Stats{};}
uint32_t FsrSplitPresenter::presentCount()const{return impl?impl->lastDxgiCount.load(std::memory_order_relaxed):0;}
std::string FsrSplitPresenter::error()const{
    if(impl){auto e=impl->error();if(!e.empty())return e;}return failure;
}
bool FsrSplitPresenter::drain(){
    try{if(!impl)throw std::runtime_error("not open");impl->drain();return true;}
    catch(const std::exception& e){failure=e.what();return false;}
}
void FsrSplitPresenter::close(){
    if(!impl)return;
    if(!impl->shutdown()){
        try{failure=impl->error();}catch(...){}
        // If a still-valid GPU has not completed queued work after the
        // bounded drain, preserve its resources until process exit rather
        // than free GPU-visible objects or hang the presentation owner.
        // This is a fatal device-timeout path, never ordinary overload.
        // The worker is already joined and observer detached.
        (void)impl.release();
    }else{try{auto e=impl->error();if(!e.empty())failure=std::move(e);}catch(...){}impl.reset();}
}
}
