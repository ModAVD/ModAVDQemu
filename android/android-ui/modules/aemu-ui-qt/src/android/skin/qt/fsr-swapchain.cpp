// SPDX-License-Identifier: MIT
// Reusable host-only FSR display-plane provider. No guest or process injection. Official SDK swapchain presentation; no CPU readback.
#include "fsr-swapchain.h"
#include "dx12/ffx_api_framegeneration_dx12.h"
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
 Dx(){
  ComPtr<IDXGIFactory6> factory;hr(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)),"factory");
  for(UINT i=0;;i++){ComPtr<IDXGIAdapter1> a;HRESULT r=factory->EnumAdapterByGpuPreference(i,DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,IID_PPV_ARGS(&a));if(r==DXGI_ERROR_NOT_FOUND)break;hr(r,"adapter");DXGI_ADAPTER_DESC1 d{};a->GetDesc1(&d);
   if(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;
   if(SUCCEEDED(createHostD3D12Device(a.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&dev)))){std::printf("FSR GPU %ls\n",d.Description);break;}}
  if(!dev)throw std::runtime_error("D3D12 hardware adapter unavailable");
  D3D12_COMMAND_QUEUE_DESC q{};q.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;hr(dev->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)),"queue");
  hr(dev->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&alloc)),"allocator");
  hr(dev->CreateCommandList(0,q.Type,alloc.Get(),nullptr,IID_PPV_ARGS(&cmd)),"command list");
  hr(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"fence");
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
 ComPtr<ID3D12Resource> image(DXGI_FORMAT fmt,D3D12_RESOURCE_FLAGS flags,D3D12_RESOURCE_STATES state){
  D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;heap.CreationNodeMask=heap.VisibleNodeMask=1;
  D3D12_RESOURCE_DESC d{};d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;d.Width=W;d.Height=H;d.DepthOrArraySize=1;d.MipLevels=1;d.SampleDesc.Count=1;d.Format=fmt;d.Layout=D3D12_TEXTURE_LAYOUT_UNKNOWN;d.Flags=flags;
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
namespace modavd {
struct FsrSwapchain::Impl {
 std::unique_ptr<Dx> dx;
 std::unique_ptr<Ffx> api;
 ComPtr<IDXGISwapChain4> swap;
 ComPtr<ID3D12Resource> depth,motion;
 Dx::Transfer depthUpload,motionUpload;
 struct Slot {
  Dx::Transfer upload;
  ComPtr<ID3D12CommandAllocator> alloc;
  ComPtr<ID3D12GraphicsCommandList> cmd;
  uint8_t* mapped=nullptr;
  uint64_t fence=0;
  ~Slot(){if(mapped)upload.buf->Unmap(0,nullptr);}
 }; Slot slots[3];
 ffxContext swapCtx=nullptr;
 ffxCreateContextDescFrameGenerationSwapChainVersionDX12 swapVersion{};
 ffxCreateContextDescFrameGenerationSwapChainNewDX12 swapCreate{};
 DXGI_SWAP_CHAIN_DESC desc{};
 ComPtr<IDXGIFactory6> factory;
 ffxCreateBackendDX12Desc backend{};
 ffxOverrideVersion overrideVersion{};
 ffxCreateContextDescFrameGenerationVersion apiVersion{};
 ffxCreateContextDescFrameGeneration create{};
 bool enable=false, tearing=false;
 uint64_t frameID=0;
 std::atomic<uint32_t> callbackError{0};
 mutable std::atomic<uint32_t> lastCount{0};
 std::atomic<uint64_t> callbackCount{0};
 std::mutex apiMutex;
 ~Impl(){
  if(api){
   try { drain(); }catch(...){}
   if(api->ctx){
    ffxConfigureDescFrameGeneration cfg{};cfg.header.type=FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;cfg.swapChain=swap.Get();cfg.generationRect={0,0,int(dx->W),int(dx->H)};
    api->configure(&api->ctx,&cfg.header);
    api->destroy(&api->ctx,nullptr);api->ctx=nullptr;
   }
   if(swapCtx)api->destroy(&swapCtx,nullptr);
   swap.Reset();
  }
 }
 void drain(){
  if(dx){hr(dx->queue->Signal(dx->fence.Get(),++dx->serial),"drain signal");hr(dx->fence->SetEventOnCompletion(dx->serial,dx->event),"drain wait");if(WaitForSingleObject(dx->event,30000)!=WAIT_OBJECT_0)throw std::runtime_error("GPU drain timeout");}
  if(swapCtx){ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 d{};d.header.type=FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12;ck(api->dispatch(&swapCtx,&d.header),"wait for presents");}
 }
 void open(HWND hwnd,UINT w,UINT h,const std::wstring& dir,bool on) {
  enable=on; dx=std::make_unique<Dx>(); dx->W=w;dx->H=h;api=std::make_unique<Ffx>(dir);
  hr(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)),"factory");
  BOOL allow=FALSE; if(SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,&allow,sizeof(allow))))tearing=allow;
  desc.BufferDesc.Width=w;desc.BufferDesc.Height=h;desc.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.SampleDesc.Count=1;desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=3;desc.OutputWindow=hwnd;desc.Windowed=TRUE;desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;desc.Flags=tearing?DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING:0;
  swapVersion.header.type=FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;swapVersion.version=FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;
  swapCreate.header.type=FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_NEW_DX12;swapCreate.header.pNext=&swapVersion.header;
  IDXGISwapChain4* raw=nullptr;swapCreate.swapchain=&raw;swapCreate.desc=&desc;swapCreate.dxgiFactory=factory.Get();swapCreate.gameQueue=dx->queue.Get();
  ck(api->create(&swapCtx,&swapCreate.header,nullptr),"create FSR swapchain");swap.Attach(raw);swapCreate.swapchain=nullptr;
  factory->MakeWindowAssociation(hwnd,DXGI_MWA_NO_ALT_ENTER);
  ComPtr<ID3D12Resource> back;hr(swap->GetBuffer(0,IID_PPV_ARGS(&back)),"get backbuffer");
  for(auto& slot:slots){slot.upload=dx->transfer(back.Get(),D3D12_HEAP_TYPE_UPLOAD); D3D12_RANGE noRead{0,0}; hr(slot.upload.buf->Map(0,&noRead,reinterpret_cast<void**>(&slot.mapped)),"map persistent upload"); hr(dx->dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&slot.alloc)),"slot allocator");hr(dx->dev->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,slot.alloc.Get(),nullptr,IID_PPV_ARGS(&slot.cmd)),"slot list");hr(slot.cmd->Close(),"slot initial close");}
  if(!enable)return;
  ffxQueryDescGetVersions v{};v.header.type=FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
  v.createDescType=FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;v.device=dx->dev.Get();
  uint64_t count=0;v.outputCount=&count;ck(api->query(nullptr,&v.header),"query provider count");
  if(!count||count>64)throw std::runtime_error("invalid provider count");
  std::vector<uint64_t> ids(count);std::vector<const char*> names(count);v.versionIds=ids.data();v.versionNames=names.data();ck(api->query(nullptr,&v.header),"query providers");
  uint64_t selected=0;for(size_t i=0;i<count;++i)if(names[i]&&std::strcmp(names[i],"3.1.6")==0)selected=ids[i];
  if(!selected)throw std::runtime_error("FSR 3.1.6 provider unavailable");
  backend.header.type=FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;backend.device=dx->dev.Get();
  overrideVersion.header.type=FFX_API_DESC_TYPE_OVERRIDE_VERSION;overrideVersion.header.pNext=&backend.header;overrideVersion.versionId=selected;
  apiVersion.header.type=FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;apiVersion.header.pNext=&overrideVersion.header;apiVersion.version=FFX_FRAMEGENERATION_VERSION;
  create.header.type=FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;create.header.pNext=&apiVersion.header;create.displaySize={w,h};create.maxRenderSize={w,h};create.flags=FFX_FRAMEGENERATION_ENABLE_ASYNC_WORKLOAD_SUPPORT;create.backBufferFormat=ffxApiGetSurfaceFormatDX12(DXGI_FORMAT_R8G8B8A8_UNORM);
  ck(api->create(&api->ctx,&create.header,nullptr),"create FG context");
  ffxQueryGetProviderVersion actual{};actual.header.type=FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;ck(api->query(&api->ctx,&actual.header),"query provider version");
  if(actual.versionId!=selected||!actual.versionName||std::strcmp(actual.versionName,"3.1.6"))throw std::runtime_error("wrong provider");
  printf("FG provider=%s tearing=%d\n",actual.versionName,tearing);
  constexpr auto readState=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  depth=dx->image(DXGI_FORMAT_R32_FLOAT,D3D12_RESOURCE_FLAG_NONE,readState);
  motion=dx->image(DXGI_FORMAT_R32G32_FLOAT,D3D12_RESOURCE_FLAG_NONE,readState);
  depthUpload=dx->transfer(depth.Get(),D3D12_HEAP_TYPE_UPLOAD);motionUpload=dx->transfer(motion.Get(),D3D12_HEAP_TYPE_UPLOAD);
  std::fprintf(stderr,"HOST_FG_INPUT provider=fsr_swapchain mode=rgb_compat depth=constant_0.5 motion=zero game_inputs=0\n");
  std::vector<float> dep(size_t(w)*h,.5f),mv(size_t(w)*h*2,0.f);
  dx->upload(depth.Get(),depthUpload,dep.data(),w*4,readState);dx->upload(motion.Get(),motionUpload,mv.data(),w*8,readState);dx->submit();
 }
 static ffxReturnCode_t callback(ffxDispatchDescFrameGeneration* p,void* user){
  auto& self=*static_cast<Impl*>(user);
  std::lock_guard<std::mutex> l(self.apiMutex);
  auto ret=self.api->dispatch(&self.api->ctx,&p->header);
  self.callbackCount.fetch_add(1);
  if(ret!=FFX_API_RETURN_OK)self.callbackError.store(ret);
  return ret;
 }
 void present(const uint8_t* rgba,size_t stride,float delta,bool reset,bool rgb888){
  if(!rgba||stride<size_t(dx->W)*(rgb888?3:4))throw std::runtime_error("invalid input");
  if(callbackError.load())throw std::runtime_error("frame generation callback failed");
  UINT w=dx->W,h=dx->H;
  auto& slot=slots[frameID%3];
  if(dx->fence->GetCompletedValue()<slot.fence){hr(dx->fence->SetEventOnCompletion(slot.fence,dx->event),"slot event");if(WaitForSingleObject(dx->event,30000)!=WAIT_OBJECT_0)throw std::runtime_error("slot wait timeout");}
  hr(slot.alloc->Reset(),"slot reset allocator");hr(slot.cmd->Reset(slot.alloc.Get(),nullptr),"slot reset list");
  dx->cmd=slot.cmd;auto& colorUpload=slot.upload;
  if(enable){
   ffxConfigureDescFrameGeneration cfg{};cfg.header.type=FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;cfg.swapChain=swap.Get();cfg.frameGenerationEnabled=true;cfg.allowAsyncWorkloads=true;cfg.frameGenerationCallback=&callback;cfg.frameGenerationCallbackUserContext=this;cfg.generationRect={0,0,int(w),int(h)};cfg.frameID=frameID;
   // Configure may synchronize prior presents; never hold callback lock across this.
   ck(api->configure(&api->ctx,&cfg.header),"configure framegen");
   ffxDispatchDescFrameGenerationPrepareV2 prep{};prep.header.type=FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
   prep.frameID=frameID;prep.commandList=dx->cmd.Get();prep.renderSize={w,h};prep.motionVectorScale={1,1};prep.frameTimeDelta=delta;prep.reset=reset||frameID==0;
   prep.cameraNear=.1f;prep.cameraFar=100.f;prep.cameraFovAngleVertical=1.0472f;prep.viewSpaceToMetersFactor=1.f;prep.cameraUp[1]=1.f;prep.cameraRight[0]=1.f;prep.cameraForward[2]=1.f;
   prep.depth=ffxApiGetResourceDX12(depth.Get());prep.motionVectors=ffxApiGetResourceDX12(motion.Get());
   std::lock_guard<std::mutex> l(apiMutex);ck(api->dispatch(&api->ctx,&prep.header),"prepare framegen");
  }
  ComPtr<ID3D12Resource> back;hr(swap->GetBuffer(swap->GetCurrentBackBufferIndex(),IID_PPV_ARGS(&back)),"get current backbuffer");
  // The slot fence protects the mapped write until GPU copy completion.
  copyHostFrameToRgba(slot.mapped+colorUpload.fp.Offset,colorUpload.fp.Footprint.RowPitch,rgba,stride,w,h,rgb888);
  dx->barrier(back.Get(),D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_DEST);
  auto src=dx->location(colorUpload),dst=dx->location(back.Get());dx->cmd->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
  dx->barrier(back.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PRESENT);
  hr(slot.cmd->Close(),"slot close");ID3D12CommandList* list[]={slot.cmd.Get()};dx->queue->ExecuteCommandLists(1,list);hr(dx->queue->Signal(dx->fence.Get(),++dx->serial),"slot signal");slot.fence=dx->serial; hr(swap->Present(0,tearing?DXGI_PRESENT_ALLOW_TEARING:0),"present");
  ++frameID;
 }
};
FsrSwapchain::FsrSwapchain()=default;
FsrSwapchain::~FsrSwapchain()=default;
bool FsrSwapchain::open(HWND hwnd,unsigned w,unsigned h,const std::wstring& p,bool enable){
 try {impl=std::make_unique<Impl>();impl->open(hwnd,w,h,p,enable);return true;}catch(const std::exception& e){failure=e.what();impl.reset();return false;}
}
bool FsrSwapchain::present(const uint8_t* p,size_t stride,float delta,bool reset,bool rgb888){
 try {if(!impl)throw std::runtime_error("not open");impl->present(p,stride,delta,reset,rgb888);return true;}catch(const std::exception& e){failure=e.what();return false;}
}
uint32_t FsrSwapchain::presentCount()const{if(!impl)return 0;UINT n=0;if(impl->swap&&SUCCEEDED(impl->swap->GetLastPresentCount(&n)))impl->lastCount.store(n);return impl->lastCount.load();}
bool FsrSwapchain::drain(){try {if(!impl)throw std::runtime_error("not open");impl->drain();if(impl->callbackError.load())throw std::runtime_error("framegen callback failed");return true;}catch(const std::exception& e){failure=e.what();return false;}}
const char* FsrSwapchain::error()const{return failure.c_str();}
}
