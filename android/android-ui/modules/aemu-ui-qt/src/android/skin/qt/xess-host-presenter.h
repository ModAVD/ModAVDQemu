// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "host-d3d12-system.h"
#include "host-fg-capabilities.h"
#include "host-frame-upload.h"
#ifdef MODAVD_HOST_SUPER_RESOLUTION
#include "host-fsr1-spatial.h"
#endif
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <xefg_swapchain_d3d12.h>
#include <xell_d3d12.h>
#include <chrono>
#include <thread>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>
#include <string>
#include <filesystem>
#include <iterator>
#include <memory>
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
static void check(HRESULT hr,const char* m){if(FAILED(hr)){char b[32];sprintf_s(b,"0x%08lx",static_cast<unsigned long>(hr));throw std::runtime_error(std::string(m)+": "+b);}}
static void status(int e,const char* m){if(e<0)throw std::runtime_error(std::string(m)+": "+std::to_string(e));}
static void logcb(const char* s,xefg_swapchain_logging_level_t level,void*){if(level>=XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING)fprintf(stderr,"XeSS %d %s\n",int(level),s);}
struct Context {
    HMODULE fg=nullptr,ll=nullptr;
#define PROC(n) decltype(&n) n=nullptr
    PROC(xefgSwapChainD3D12CreateContext);PROC(xefgSwapChainGetVersion);PROC(xefgSwapChainGetProperties);
    PROC(xefgSwapChainSetLoggingCallback);PROC(xefgSwapChainSetLatencyReduction);
    PROC(xefgSwapChainD3D12InitFromSwapChainDesc);PROC(xefgSwapChainD3D12GetSwapChainPtr);
    PROC(xefgSwapChainD3D12TagFrameResource);PROC(xefgSwapChainTagFrameConstants);
    PROC(xefgSwapChainSetPresentId);PROC(xefgSwapChainSetEnabled);PROC(xefgSwapChainGetLastPresentStatus);
    PROC(xefgSwapChainDestroy);PROC(xellD3D12CreateContext);PROC(xellSetSleepMode);
    PROC(xellAddMarkerData);PROC(xellSleep);PROC(xellDestroyContext);
#undef PROC
    xefg_swapchain_handle_t fgc=nullptr;
    xell_context_handle_t llc=nullptr;
    ComPtr<IDXGIFactory6> factory;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<IDXGISwapChain3> swap;
    HANDLE event=nullptr;
    uint64_t fenceId=0;
    int w=0,h=0,outputWidth=0,outputHeight=0;
#ifdef MODAVD_HOST_SUPER_RESOLUTION
    std::unique_ptr<modavd::HostFsr1SpatialPass> spatial;
#endif
    bool enabled=false;
    uint32_t frame=0;
    struct Texture {ComPtr<ID3D12Resource> tex,upload;D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};UINT64 bytes=0;int width=0,height=0;};
    Texture color,motion,depth;
    uint8_t* colorMapped=nullptr;
    ~Context(){
        if(queue&&fence&&event) {try {sync();} catch(...) {}}
        swap.Reset();
#ifdef MODAVD_HOST_SUPER_RESOLUTION
        spatial.reset();
#endif
        if(fgc&&xefgSwapChainDestroy) xefgSwapChainDestroy(fgc);
        if(llc&&xellDestroyContext) xellDestroyContext(llc);
        if(colorMapped)color.upload->Unmap(0,nullptr);
        color={};motion={};depth={};list.Reset();allocator.Reset();queue.Reset();fence.Reset();device.Reset();factory.Reset();
        if(event)CloseHandle(event); if(fg)FreeLibrary(fg);if(ll)FreeLibrary(ll);
    }
    template<class T> void load(HMODULE module,T& f,const char* name){f=reinterpret_cast<T>(GetProcAddress(module,name));if(!f)throw std::runtime_error(name);}
    unsigned initializeRuntime(const std::wstring& dir,DXGI_ADAPTER_DESC1& chosen) {
        ll=LoadLibraryExW((dir+L"\\libxell.dll").c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        fg=LoadLibraryExW((dir+L"\\libxess_fg.dll").c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!ll||!fg)throw std::runtime_error("official XeSS runtime DLL unavailable");
#define FG(n) load(fg,n,#n)
#define LL(n) load(ll,n,#n)
        FG(xefgSwapChainD3D12CreateContext);FG(xefgSwapChainGetVersion);FG(xefgSwapChainGetProperties);
        FG(xefgSwapChainSetLoggingCallback);FG(xefgSwapChainSetLatencyReduction);FG(xefgSwapChainD3D12InitFromSwapChainDesc);
        FG(xefgSwapChainD3D12GetSwapChainPtr);FG(xefgSwapChainD3D12TagFrameResource);FG(xefgSwapChainTagFrameConstants);
        FG(xefgSwapChainSetPresentId);FG(xefgSwapChainSetEnabled);FG(xefgSwapChainGetLastPresentStatus);FG(xefgSwapChainDestroy);
        LL(xellD3D12CreateContext);LL(xellSetSleepMode);LL(xellAddMarkerData);LL(xellSleep);LL(xellDestroyContext);
#undef FG
#undef LL
        check(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)),"DXGI Factory");
        for(UINT i=0;;i++){
            ComPtr<IDXGIAdapter1> a;const auto result=factory->EnumAdapterByGpuPreference(i,DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,IID_PPV_ARGS(&a));
            if(result==DXGI_ERROR_NOT_FOUND)break;check(result,"adapter enumeration");
            DXGI_ADAPTER_DESC1 d{};check(a->GetDesc1(&d),"adapter description");if(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;
            if(SUCCEEDED(createHostD3D12Device(a.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&device)))){chosen=d;fwprintf(stderr,L"XeSS adapter=%s vendor=%04x\n",d.Description,d.VendorId);break;}
        }
        if(!device)throw std::runtime_error("No D3D12 adapter");
        xefg_swapchain_version_t version{};status(xefgSwapChainGetVersion(&version),"version");
        fprintf(stderr,"XeSS-FG runtime=%u.%u.%u\n",version.major,version.minor,version.patch);
        status(xellD3D12CreateContext(device.Get(),&llc),"XeLL context");
        status(xefgSwapChainD3D12CreateContext(device.Get(),&fgc),"XeSS-FG context");
        status(xefgSwapChainSetLoggingCallback(fgc,XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING,logcb,nullptr),"logging");
        xefg_swapchain_properties_t props{};status(xefgSwapChainGetProperties(fgc,&props),"properties");
        fprintf(stderr,"XeSS max supported generated frames=%u\n",props.maxSupportedInterpolations);
        if(!props.maxSupportedInterpolations)throw std::runtime_error("FG unsupported");
        return modavd::xessMaxMultiplier(props.maxSupportedInterpolations);
    }
    void open(HWND hwnd,int width,int height,const std::wstring& dir,bool on,unsigned multiplier=2,unsigned spatialTarget=0) {
        w=width;h=height;enabled=on;outputWidth=w;outputHeight=h;
#ifdef MODAVD_HOST_SUPER_RESOLUTION
        auto spatialExtent=modavd::hostSpatialExtent(unsigned(w),unsigned(h),spatialTarget);
        outputWidth=int(spatialExtent.width);outputHeight=int(spatialExtent.height);
#else
        if(spatialTarget)throw std::runtime_error("host super resolution unavailable");
#endif
        DXGI_ADAPTER_DESC1 chosen{};
        const unsigned maxMultiplier=initializeRuntime(dir,chosen);
        if(!modavd::xessMultiplierSupported(multiplier,maxMultiplier))
            throw std::runtime_error("XeSS multiplier "+std::to_string(multiplier)+
                                     " is unsupported (available maximum "+std::to_string(maxMultiplier)+")");
        fprintf(stderr,"XeSS selected multiplier=%u maximum=%u input=rgb_compat depth=constant_0.5 motion=zero game_inputs=0\n",multiplier,maxMultiplier);
#ifdef MODAVD_HOST_SUPER_RESOLUTION
        if(outputWidth>w&&outputHeight>h){
            spatial=std::make_unique<modavd::HostFsr1SpatialPass>();
            spatial->open(device.Get(),unsigned(w),unsigned(h),unsigned(outputWidth),unsigned(outputHeight));
            fprintf(stderr,"HOST_SR FSR1 EASU+RCAS %dx%d -> %dx%d (XeSS source)\n",w,h,outputWidth,outputHeight);
        }
#endif
        D3D12_COMMAND_QUEUE_DESC q{};check(device->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)),"queue");
        check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&allocator)),"allocator");
        check(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,allocator.Get(),nullptr,IID_PPV_ARGS(&list)),"list");
        check(list->Close(),"close list");check(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"fence");event=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!event)throw std::runtime_error("event");
        status(xefgSwapChainSetLatencyReduction(fgc,llc),"link XeLL");
        DXGI_SWAP_CHAIN_DESC1 d{};d.Width=outputWidth;d.Height=outputHeight;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;d.SampleDesc.Count=1;d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;d.BufferCount=3;d.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;d.Scaling=DXGI_SCALING_STRETCH;d.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
        xefg_swapchain_d3d12_init_params_t p{};p.maxInterpolatedFrames=multiplier-1;p.uiMode=XEFG_SWAPCHAIN_UI_MODE_NONE;
        status(xefgSwapChainD3D12InitFromSwapChainDesc(fgc,hwnd,&d,nullptr,queue.Get(),factory.Get(),&p),"initialize proxy swapchain");
        status(xefgSwapChainD3D12GetSwapChainPtr(fgc,IID_PPV_ARGS(&swap)),"proxy swapchain");
        xell_sleep_params_t sleep{};sleep.bLowLatencyMode=on?1:0;status(xellSetSleepMode(llc,&sleep),"XeLL mode");
        status(xefgSwapChainSetEnabled(fgc,on),"FG enabled");
        color=create(DXGI_FORMAT_R8G8B8A8_UNORM,outputWidth>w&&outputHeight>h);motion=create(DXGI_FORMAT_R16G16_FLOAT,true,outputWidth,outputHeight);depth=create(DXGI_FORMAT_R32_FLOAT,true,outputWidth,outputHeight);
        D3D12_RANGE noRead{0,0};check(color.upload->Map(0,&noRead,reinterpret_cast<void**>(&colorMapped)),"map persistent color");
        // Fixed depth and zero geometry motion are data for a static host plane,
        // never representations of hidden guest-game geometry.
        std::vector<uint32_t> mv(size_t(outputWidth)*outputHeight,0);std::vector<float> z(size_t(outputWidth)*outputHeight,0.5f);
        begin();upload(motion,reinterpret_cast<uint8_t*>(mv.data()),outputWidth*4,true);upload(depth,reinterpret_cast<uint8_t*>(z.data()),outputWidth*4,true);execute();sync();
    }
    Texture create(DXGI_FORMAT format,bool allocateTexture,int width=0,int height=0){
        Texture t;t.width=width?width:w;t.height=height?height:h;D3D12_RESOURCE_DESC d{};d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;d.Width=t.width;d.Height=t.height;d.DepthOrArraySize=1;d.MipLevels=1;d.Format=format;d.SampleDesc.Count=1;
        if(allocateTexture){D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_DEFAULT;check(device->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&d,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&t.tex)),"default texture");}
        device->GetCopyableFootprints(&d,0,1,0,&t.footprint,nullptr,nullptr,&t.bytes);
        D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_UPLOAD;D3D12_RESOURCE_DESC b{};b.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;b.Width=t.bytes;b.Height=1;b.DepthOrArraySize=1;b.MipLevels=1;b.SampleDesc.Count=1;b.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        check(device->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&b,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&t.upload)),"upload buffer");return t;
    }
    void transition(ID3D12Resource* r,D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to){D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;b.Transition={r,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,from,to};list->ResourceBarrier(1,&b);}
    void copy(Texture& t,const uint8_t* data,size_t stride,ID3D12Resource* dst,bool rgb888=false){
        auto* p=(&t==&color)?colorMapped:nullptr;
        const bool persistent=p!=nullptr;
        D3D12_RANGE rr{0,0};
        if(!persistent)check(t.upload->Map(0,&rr,reinterpret_cast<void**>(&p)),"map");
        copyHostFrameToRgba(p+t.footprint.Offset,t.footprint.Footprint.RowPitch,data,stride,unsigned(t.width),unsigned(t.height),rgb888);
        if(!persistent)t.upload->Unmap(0,nullptr);
        D3D12_TEXTURE_COPY_LOCATION src{};src.pResource=t.upload.Get();src.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;src.PlacedFootprint=t.footprint;
        D3D12_TEXTURE_COPY_LOCATION dest{};dest.pResource=dst;dest.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;dest.SubresourceIndex=0;
        list->CopyTextureRegion(&dest,0,0,0,&src,nullptr);
    }
    void upload(Texture& t,const uint8_t* data,size_t stride,bool){copy(t,data,stride,t.tex.Get());transition(t.tex.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);}
    void sync(){check(queue->Signal(fence.Get(),++fenceId),"signal");if(fence->GetCompletedValue()<fenceId){check(fence->SetEventOnCompletion(fenceId,event),"set event");if(WaitForSingleObject(event,5000)!=WAIT_OBJECT_0)throw std::runtime_error("GPU fence timeout");}}
    void begin(){check(allocator->Reset(),"allocator reset");check(list->Reset(allocator.Get(),nullptr),"list reset");}
    void execute(){check(list->Close(),"list close");ID3D12CommandList* l[]={list.Get()};queue->ExecuteCommandLists(1,l);}
    void marker(xell_latency_marker_type_t m){status(xellAddMarkerData(llc,frame,m),"XeLL marker");}
    xefg_swapchain_present_status_t present(const uint8_t* bytes,size_t stride,float period,bool reset,bool rgb888=false){
        if(!bytes||stride<size_t(w)*(rgb888?3:4))throw std::runtime_error("invalid source image");
        ++frame;status(xellSleep(llc,frame),"XeLL sleep");marker(XELL_INPUT_SAMPLE);marker(XELL_SIMULATION_START);marker(XELL_SIMULATION_END);marker(XELL_RENDERSUBMIT_START);
        ComPtr<ID3D12Resource> back;check(swap->GetBuffer(swap->GetCurrentBackBufferIndex(),IID_PPV_ARGS(&back)),"backbuffer");
        begin();
#ifdef MODAVD_HOST_SUPER_RESOLUTION
        if(spatial){
            copy(color,bytes,stride,color.tex.Get(),rgb888);
            spatial->record(list.Get(),color.tex.Get(),D3D12_RESOURCE_STATE_COPY_DEST,back.Get(),D3D12_RESOURCE_STATE_PRESENT);
        }else
#endif
        {
            transition(back.Get(),D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_DEST);
            copy(color,bytes,stride,back.Get(),rgb888);
            transition(back.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PRESENT);
        }
        execute();
        if(enabled){
            auto tag=[&](xefg_swapchain_resource_type_t type,ID3D12Resource* res){
                xefg_swapchain_d3d12_resource_data_t t{};t.type=type;t.validity=XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT;t.resourceSize={uint32_t(outputWidth),uint32_t(outputHeight)};t.pResource=res;t.incomingState=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                status(xefgSwapChainD3D12TagFrameResource(fgc,nullptr,frame,&t),"tag");
            };
            tag(XEFG_SWAPCHAIN_RES_MOTION_VECTOR,motion.tex.Get());tag(XEFG_SWAPCHAIN_RES_DEPTH,depth.tex.Get());
            xefg_swapchain_frame_constant_data_t c{};for(int i=0;i<4;i++)c.viewMatrix[i*5]=c.projectionMatrix[i*5]=1.0f;
            c.motionVectorScaleX=c.motionVectorScaleY=1.0f;c.frameRenderTime=period;c.resetHistory=reset?1:0;
            status(xefgSwapChainTagFrameConstants(fgc,frame,&c),"constants");status(xefgSwapChainSetPresentId(fgc,frame),"present ID");
        }
        marker(XELL_RENDERSUBMIT_END);marker(XELL_PRESENT_START);check(swap->Present(1,0),"proxy Present");marker(XELL_PRESENT_END);
        xefg_swapchain_present_status_t s{};status(xefgSwapChainGetLastPresentStatus(fgc,&s),"last present status");back.Reset();sync();return s;
    }
};

namespace modavd {
// Shared runtime/device/context initialization with presentation. The query
// intentionally creates no window, swap chain, frames or emulator connection.
inline HostFgCapabilities queryXessCapabilities() {
    HostFgCapabilities caps;
    try {
        wchar_t exe[32768]{};
        DWORD n=GetModuleFileNameW(nullptr,exe,DWORD(std::size(exe)));
        if(!n||n>=std::size(exe))throw std::runtime_error("module path unavailable");
        Context context;
        DXGI_ADAPTER_DESC1 chosen{};
        caps.maxMultiplier=context.initializeRuntime(std::filesystem::path(exe).parent_path().wstring(),chosen);
        if(!caps.maxMultiplier)throw std::runtime_error("XeSS capability unavailable");
        char luid[32]{};
        snprintf(luid,sizeof(luid),"%08x:%08x",unsigned(chosen.AdapterLuid.HighPart),unsigned(chosen.AdapterLuid.LowPart));
        char name[512]{};
        WideCharToMultiByte(CP_UTF8,0,chosen.Description,-1,name,sizeof(name),nullptr,nullptr);
        caps.adapterLuid=luid;
        caps.adapterName=name;
        caps.available=true;
    }catch(const std::exception& e){
        fprintf(stderr,"HOST_XESS capability unavailable: %s\n",e.what());
        caps={};
    }
    return caps;
}
}
