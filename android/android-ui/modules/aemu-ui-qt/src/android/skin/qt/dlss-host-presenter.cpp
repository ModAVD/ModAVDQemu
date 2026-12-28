// SPDX-License-Identifier: Apache-2.0
#define NOMINMAX
#include <windows.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <wrl/client.h>
#include "sl.h"
#include "sl_security.h"
#include "dlss-host-presenter.h"
#include "host-frame-upload.h"
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
#include "capture-v4-frame.h"
#include "host-optical-flow.h"
#include "host-v4-constants.h"
#include <cmath>
#include <mutex>
#endif
#ifdef MODAVD_HOST_DLSS_SR
#include "host-dlss-sr.h"
#include "explicit-render-input-frame.h"
#include "explicit-render-dlss-consumer.h"
#include "host-sr-scene-change.h"
#include "sl_dlss.h"
#endif
#ifdef MODAVD_HOST_SUPER_RESOLUTION
#include "host-fsr1-spatial.h"
#endif
#include <atomic>
#include <array>
#include <algorithm>
#include <iterator>
#include <string_view>
#include "sl_dlss_g.h"
#include "sl_reflex.h"
#include "sl_pcl.h"
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <vector>
#include <chrono>
#include <thread>
#include <cstring>
#include <cstddef>
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
static HMODULE runtimeSL=nullptr;
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
namespace {
struct V4Inbox {
 std::mutex mutex;
 uint64_t session=0,last=0;
 std::shared_ptr<modavd::CaptureV4Frame> pending;
};
V4Inbox& v4Inbox(){static V4Inbox value;return value;}
}
void modavd::beginCaptureV4Session(uint64_t s) noexcept {
 auto& b=v4Inbox();std::lock_guard<std::mutex> lock(b.mutex);
 b.pending.reset();b.session=s;b.last=0;
}
void modavd::endCaptureV4Session(uint64_t s) noexcept {
 auto& b=v4Inbox();std::lock_guard<std::mutex> lock(b.mutex);
 if(b.session==s){b.pending.reset();b.last=0;b.session=0;}
}
void modavd::offerCaptureV4Frame(std::shared_ptr<CaptureV4Frame> p) noexcept {
 auto& b=v4Inbox();std::lock_guard<std::mutex> lock(b.mutex);
 if(!p||!p->poolSlot||!b.session||p->packet.token.session!=b.session||
    p->packet.provenance.postSerial<=b.last||!capture_v4::sdkInputVerified(p->packet))return;
 b.last=p->packet.provenance.postSerial;
 b.pending=std::move(p);
}
bool modavd::captureV4Pending() noexcept {
 auto& b=v4Inbox();std::lock_guard<std::mutex> lock(b.mutex);return bool(b.pending);
}
std::shared_ptr<modavd::CaptureV4Frame> modavd::takeCaptureV4Frame() noexcept {
 auto& b=v4Inbox();std::lock_guard<std::mutex> lock(b.mutex);
 auto p=std::move(b.pending);
 if(!p||Clock::now()-p->admitted>std::chrono::milliseconds(150))return {};
 return p;
}
#endif

static std::atomic<bool> contextInUse{false};
static std::atomic<uint64_t> fgContextSequence{0};
// Separate configured/requested FG from the applied SDK mode. A failed mode
// call leaves ownership uncertain; shutdown still attempts an explicit Off.
struct DlssFgLifecycle {
    bool enabled=false,touched=false;
    template<class Apply> bool enable(Apply apply) {
        if(enabled)return false;
        touched=true;apply(true);enabled=true;return true;
    }
    template<class Apply> bool disable(Apply apply) {
        if(!touched)return false;
        apply(false);touched=false;enabled=false;return true;
    }
};
// Read-only subset of the public NVIDIA NVAPI SDK ABI (MIT).
// See nvapi.h NV_GET_SLEEP_STATUS_PARAMS_V1 / nvapi_interface.h.
// The current driver supplies these values, not Streamline frame counters
// or an inferred classification. Do not synthesize values if unavailable.
#pragma pack(push,8)
struct NvapiSleepStatusV1 {
    uint32_t version;
    uint8_t lowLatency,fullscreenVrr,cplVsync;
    uint32_t sleepIntervalUs;
    uint8_t gameSleep,fullscreenIFlip,fgMultiplier,dfgControl;
    uint32_t dfgFrameTimeTargetUs;
    uint8_t reserved[114];
};
#pragma pack(pop)
static_assert(sizeof(NvapiSleepStatusV1)==136);
static_assert(offsetof(NvapiSleepStatusV1,fgMultiplier)==14);
static bool queryDriverSleepStatus(ID3D12Device* device,NvapiSleepStatusV1& out,int& status) {
    if(!device)return false;
    HMODULE module{};
    // Use only the driver module already loaded by Streamline, holding a
    // temporary module reference through this read. No NVAPI setters.
    if(!GetModuleHandleExW(0,L"nvapi64.dll",&module))return false;
    using QueryInterface=void* (__cdecl*)(uint32_t);
    using GetSleepStatus=int (__cdecl*)(IUnknown*,NvapiSleepStatusV1*);
    const auto query=reinterpret_cast<QueryInterface>(GetProcAddress(module,"nvapi_QueryInterface"));
    const auto get=query?reinterpret_cast<GetSleepStatus>(query(0xaef96ca1u)):nullptr;
    out={};
    out.version=uint32_t(sizeof(out))|(1u<<16); // official MAKE_NVAPI_VERSION(...,1)
    if(get)status=get(device,&out);
    FreeLibrary(module);
    return get!=nullptr;
}
template<class T> T* slLoad(const char* name){return reinterpret_cast<T*>(GetProcAddress(runtimeSL,name));}
extern "C" sl::Result slInit(const sl::Preferences& p,uint64_t i){

 auto dll=std::filesystem::path(p.pathsToPlugins[0])/L"sl.interposer.dll";
 if(!runtimeSL)runtimeSL=LoadLibraryExW(dll.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
 if(!runtimeSL)return sl::Result::eErrorIO;
 auto f=slLoad<PFun_slInit>("slInit");return f?f(p,i):sl::Result::eErrorMissingOrInvalidAPI;
}
#define WRAP(name, args, call) extern "C" sl::Result name args {auto fn=slLoad<PFun_##name>(#name);return fn?fn call:sl::Result::eErrorMissingOrInvalidAPI;}
WRAP(slShutdown,(),())
WRAP(slSetD3DDevice,(void* d),(d))
WRAP(slIsFeatureSupported,(sl::Feature feature,const sl::AdapterInfo& info),(feature,info))
WRAP(slUpgradeInterface,(void** p),(p))
WRAP(slGetFeatureFunction,(sl::Feature feature,const char* name,void*& f),(feature,name,f))
WRAP(slGetNewFrameToken,(sl::FrameToken*& t,const uint32_t* i),(t,i))
WRAP(slSetConstants,(const sl::Constants& c,const sl::FrameToken& t,const sl::ViewportHandle& v),(c,t,v))
WRAP(slSetTagForFrame,(const sl::FrameToken& t,const sl::ViewportHandle& v,const sl::ResourceTag* tags,uint32_t n,sl::CommandBuffer* cmd),(t,v,tags,n,cmd))
#ifdef MODAVD_HOST_DLSS_SR
WRAP(slEvaluateFeature,(sl::Feature f,const sl::FrameToken& t,const sl::BaseStructure** in,uint32_t n,sl::CommandBuffer* cmd),(f,t,in,n,cmd))
WRAP(slFreeResources,(sl::Feature f,const sl::ViewportHandle& v),(f,v))
#endif
#undef WRAP
// Streamline cannot be started again reliably in a process that has presented
// with it. Hiding the window or changing its input size only ends a session:
// the runtime and its device stay until the window closes or the device is lost.
// Used on the worker that owns the presenter, under contextInUse.
struct SlRuntime {
    bool active=false,fg=false,sr=false;
    uint32_t nextFrame=0;
    ComPtr<ID3D12Device> native,device;
    bool usable(bool wantFg,bool wantSr) const {
        return active&&native&&fg==wantFg&&sr==wantSr&&SUCCEEDED(native->GetDeviceRemovedReason());
    }
    bool close() {
        if(!active)return true;
        if(slShutdown()!=sl::Result::eOk)return false;
        device.Reset();native.Reset();active=false;return true;
    }
};
static SlRuntime slRuntime;
static void hr(HRESULT v,const char* name){if(FAILED(v)){fprintf(stderr,"%s HRESULT=%08lx\n",name,(unsigned long)v);throw std::runtime_error(name);}}
static void ck(sl::Result v,const char* name){if(v!=sl::Result::eOk){fprintf(stderr,"%s SL=%d\n",name,int(v));throw std::runtime_error(name);}}
static void logMsg(sl::LogType type,const char* msg){if(type!=sl::LogType::eInfo)fprintf(stderr,"SL %d %s",int(type),msg);}
template<class T> void upgrade(ComPtr<T>& p){auto* raw=p.Detach();auto r=slUpgradeInterface(reinterpret_cast<void**>(&raw));p.Attach(raw);ck(r,"upgrade interface");}

static bool verifyNvidiaAuthenticode(const std::filesystem::path& path){
    static const auto trust=LoadLibraryExW(L"wintrust.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    static const auto crypt=LoadLibraryExW(L"crypt32.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!trust||!crypt)return false;
    const auto verify=reinterpret_cast<decltype(&WinVerifyTrust)>(GetProcAddress(trust,"WinVerifyTrust"));
    const auto data=reinterpret_cast<decltype(&WTHelperProvDataFromStateData)>(GetProcAddress(trust,"WTHelperProvDataFromStateData"));
    const auto signer=reinterpret_cast<decltype(&WTHelperGetProvSignerFromChain)>(GetProcAddress(trust,"WTHelperGetProvSignerFromChain"));
    const auto getName=reinterpret_cast<decltype(&CertGetNameStringW)>(GetProcAddress(crypt,"CertGetNameStringW"));
    if(!verify||!data||!signer||!getName)return false;
    WINTRUST_FILE_INFO file{};file.cbStruct=sizeof(file);file.pcwszFilePath=path.c_str();
    WINTRUST_DATA wtd{};wtd.cbStruct=sizeof(wtd);wtd.dwUIChoice=WTD_UI_NONE;wtd.fdwRevocationChecks=WTD_REVOKE_NONE;
    wtd.dwUnionChoice=WTD_CHOICE_FILE;wtd.pFile=&file;wtd.dwStateAction=WTD_STATEACTION_VERIFY;
    GUID action=WINTRUST_ACTION_GENERIC_VERIFY_V2;
    bool valid=false;
    if(verify(nullptr,&action,&wtd)==ERROR_SUCCESS){
        auto* provider=data(wtd.hWVTStateData);auto* author=provider?signer(provider,0,FALSE,0):nullptr;
        if(author&&author->csCertChain&&author->pasCertChain&&author->pasCertChain[0].pCert){
            wchar_t name[256]{};
            if(getName(author->pasCertChain[0].pCert,CERT_NAME_SIMPLE_DISPLAY_TYPE,0,nullptr,name,DWORD(std::size(name))))
                valid=std::wstring_view(name)==L"NVIDIA Corporation";
        }
    }
    wtd.dwStateAction=WTD_STATEACTION_CLOSE;verify(nullptr,&action,&wtd);
    return valid;
}
static bool verifyDlssRuntime(const std::wstring& dir){
    for(auto name:{L"sl.interposer.dll",L"sl.common.dll",L"sl.reflex.dll",L"sl.pcl.dll",L"sl.dlss_g.dll"}){
        const auto path=std::filesystem::path(dir)/name;
        if(!sl::security::verifyEmbeddedSignature(path.c_str()))return false;
    }
    // NGX/driver libraries use NVIDIA's regular Authenticode signature, not
    // Streamline's secondary plugin signature. Validate rather than bypass it.
    for(auto name:{L"nvngx_dlssg.dll",L"NvLowLatencyVk.dll"}){
        if(!verifyNvidiaAuthenticode(std::filesystem::path(dir)/name))return false;
    }
    return true;
}
#ifdef MODAVD_HOST_DLSS_SR
static bool verifyDlssSrRuntime(const std::wstring& dir){
    return sl::security::verifyEmbeddedSignature((std::filesystem::path(dir)/L"sl.interposer.dll").c_str())&&
           sl::security::verifyEmbeddedSignature((std::filesystem::path(dir)/L"sl.common.dll").c_str())&&
           sl::security::verifyEmbeddedSignature((std::filesystem::path(dir)/L"sl.dlss.dll").c_str())&&
           verifyNvidiaAuthenticode(std::filesystem::path(dir)/L"nvngx_dlss.dll");
}
#endif
constexpr auto readState=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
struct modavd::DlssHostPresenter::Impl{
 unsigned W=0,H=0,inW=0,inH=0,frameId=0;bool lockHeld=false,fgEnabled=true,srReported=false,useDlssSrRequested=false;
 PFun_slDLSSGGetState* getState=nullptr;PFun_slDLSSGSetOptions* setOptions=nullptr;PFun_slReflexSetOptions* setReflex=nullptr;PFun_slReflexSleep* sleepReflex=nullptr;PFun_slPCLSetMarker* markPCL=nullptr;
 bool active=false;HANDLE event{};UINT64 fenceId{};bool tearing=false;
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
 uint64_t v4Session=0,v4Post=0;
 modavd::capture_v4::DepthConvention v4LastDepthConv=modavd::capture_v4::DepthConvention::Unknown;
 bool v4History=false;
 std::unique_ptr<modavd::HostOpticalFlowEngine> opticalFlow;
 struct V4PoolCacheEntry {
  uint64_t generation=0;
  uint32_t width=0,height=0;
  ComPtr<ID3D12Resource> color,depth;
 };
 std::array<V4PoolCacheEntry,4> v4PoolCache;
#endif
 bool qaUpscale=false,qaAwaiting=false;
 uint64_t qaMisses=0;
 uint32_t fgGeneratedRequested=0;
 DlssFgLifecycle fgMode;
 const uint64_t fgSession=++fgContextSequence;
 Clock::time_point fgReport{};
 uint64_t fgAnchorSamples=0,fgSdkPresents=0;
 uint32_t fgSdkMin=UINT32_MAX,fgSdkMax=0;
 ComPtr<IDXGIFactory6> factory;ComPtr<ID3D12Device> dev,nativeDiagnosticsDevice;ComPtr<ID3D12CommandQueue> queue;ComPtr<ID3D12CommandAllocator> alloc;
 ComPtr<ID3D12GraphicsCommandList> list;ComPtr<ID3D12Fence> fence;ComPtr<IDXGISwapChain3> swap;
 struct Tex{ComPtr<ID3D12Resource> image,upload;D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};UINT64 bytes{};};
 // Two slots bound CPU/GPU overlap to one additional real input. Each owns
 // its upload bytes, HUD-less texture, allocator and both last-use fences.
 // The presenting thread still calls the proxy Present and GetState exactly once.
 struct FrameSlot{
  ComPtr<ID3D12CommandAllocator> allocator,postAllocator;
  Tex color,nativeColor;
  uint8_t* mapped=nullptr;
  UINT64 clientValue=0;
  ComPtr<ID3D12Fence> inputsFence;
  UINT64 inputsValue=0;
  bool inputsUnknown=false,presentSucceeded=false;
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
  std::shared_ptr<modavd::CaptureV4Frame> v4Frame;
  ComPtr<ID3D12Resource> v4Color,v4Depth;
#endif
#ifdef MODAVD_HOST_DLSS_SR
  std::shared_ptr<frame_inputs::PendingRendererFrame> rendererFrame;
  std::shared_ptr<frame_inputs::FrameSession> rendererSession;
  std::optional<frame_inputs::RendererGpuLease> rendererLease;
  ComPtr<ID3D12CommandAllocator> retireAllocator;
  ComPtr<ID3D12GraphicsCommandList> retireList;
  bool rendererReadState=false,rendererRetireScheduled=false,rendererEvaluated=false,rendererPresented=false;
#endif

 };
 std::array<FrameSlot,2> slots;
 DWORD presentOwner=0;
 Tex depth,motion,ui,ofDepth;
 bool ofHistory=false,ofLoggedOpen=false;
 // Independent provider timings; no synthetic output counters.
 struct Timings{
  Clock::time_point report=Clock::now();
  uint64_t frames=0,output=0;
  double slotWait=0,reflex=0,copy=0,record=0,present=0,state=0;
  double ageMax=0;
  void add(double waitMs,double reflexMs,double copyMs,double recordMs,double presentMs,double stateMs,
           double totalMs,uint32_t actualOutput){
   ++frames;output+=actualOutput;slotWait+=waitMs;reflex+=reflexMs;copy+=copyMs;
   record+=recordMs;present+=presentMs;state+=stateMs;ageMax=(std::max)(ageMax,totalMs);
   const auto now=Clock::now();const auto seconds=std::chrono::duration<double>(now-report).count();
   if(seconds<5)return;
   fprintf(stderr,"HOST_DLSS_DETAIL real=%.2f proxy=%.2f slotWaitMeanMs=%.3f reflexMeanMs=%.3f copyMeanMs=%.3f recordMeanMs=%.3f proxyPresentMeanMs=%.3f stateMeanMs=%.3f providerMaxMs=%.3f\n",
           frames/seconds,output/seconds,slotWait/frames,reflex/frames,copy/frames,record/frames,present/frames,state/frames,ageMax);
   *this=Timings{};report=now;
  }
 } timings;
#ifdef MODAVD_HOST_SUPER_RESOLUTION
 std::unique_ptr<HostFsr1SpatialPass> spatial;
#endif
#ifdef MODAVD_HOST_DLSS_SR
 std::unique_ptr<HostDlssSrPass> dlssSr;
 HostSrSceneChange srScene;
 std::shared_ptr<frame_inputs::FrameSession> explicitSession;
 frame_inputs::Producer explicitProducer{};
 std::unique_ptr<frame_inputs::RendererInputSanitizer> explicitSanitizer;
 bool lastExplicit=false,explicitReported=false;

#endif
 sl::ViewportHandle viewport{0};
 template<class T> void feature(sl::Feature id,const char* name,T*& out){void* f{};ck(slGetFeatureFunction(id,name,f),name);if(!f)throw std::runtime_error(name);out=reinterpret_cast<T*>(f);}
 void rememberInputs(FrameSlot& slot,const sl::DLSSGState& state){
  if(state.lastPresentInputsProcessingCompletionFenceValue){
   if(!state.inputsProcessingCompletionFence)throw std::runtime_error("DLSS input fence unavailable");
   slot.inputsFence=static_cast<ID3D12Fence*>(state.inputsProcessingCompletionFence);
   slot.inputsValue=state.lastPresentInputsProcessingCompletionFenceValue;
  }
  slot.inputsUnknown=false;
 }
 void applyFgMode(bool enable) {
  if(GetCurrentThreadId()!=presentOwner)throw std::runtime_error("DLSS mode owner changed");
  sl::DLSSGOptions options{};
  options.mode=enable?sl::DLSSGMode::eOn:sl::DLSSGMode::eOff;
  options.numFramesToGenerate=fgGeneratedRequested;
  options.numBackBuffers=3;
  options.mvecDepthWidth=inW;
  options.mvecDepthHeight=inH;
  options.colorWidth=W;
  options.colorHeight=H;
  options.colorBufferFormat=DXGI_FORMAT_R8G8B8A8_UNORM;
  options.mvecBufferFormat=DXGI_FORMAT_R32G32_FLOAT;
  options.depthBufferFormat=DXGI_FORMAT_R32_FLOAT;
  options.hudLessBufferFormat=DXGI_FORMAT_R8G8B8A8_UNORM;
  ck(setOptions(viewport,options),enable?"DLSS mode on":"DLSS mode off");
  fprintf(stderr,"HOST_DLSS_MODE session=%llu enabled=%u frame=%u swapchain=%p owner=%lu gen=%u\n",
          (unsigned long long)fgSession,unsigned(enable),frameId,static_cast<void*>(swap.Get()),
          (unsigned long)GetCurrentThreadId(),fgGeneratedRequested);
 }
 bool enableFgForReadyFrame() {
  if(!fgEnabled)return false;
  const bool changed=fgMode.enable([&](bool enable){applyFgMode(enable);});
  if(changed){
   fgReport={};fgAnchorSamples=fgSdkPresents=0;fgSdkMin=UINT32_MAX;fgSdkMax=0;
  }
  return changed;
 }
 void disableFgAfterDrain() {
  if(!fgMode.touched)return;
  for(auto& slot:slots)waitSlot(slot);
  fgMode.disable([&](bool enable){applyFgMode(enable);});
#ifdef MODAVD_HOST_DLSS_SR
  lastExplicit=false;if(explicitSession)explicitSession->breakHistory();
#endif
 }
 void observeFg(const sl::DLSSGState& state,uint32_t frame) {
  if(!fgMode.enabled)return;
  ++fgAnchorSamples;fgSdkPresents+=state.numFramesActuallyPresented;
  fgSdkMin=(std::min)(fgSdkMin,state.numFramesActuallyPresented);
  fgSdkMax=(std::max)(fgSdkMax,state.numFramesActuallyPresented);
  const auto now=Clock::now();
  if(fgReport!=Clock::time_point{}&&now-fgReport<std::chrono::seconds(5))return;
  NvapiSleepStatusV1 driver{};
  int nvStatus=0;
  const bool queried=queryDriverSleepStatus(nativeDiagnosticsDevice.Get(),driver,nvStatus);
  fprintf(stderr,"HOST_DLSS_DRIVER session=%llu frame=%u swapchain=%p sdk_status=%u sdk_anchors=%llu sdk_presents=%llu sdk_min=%u sdk_max=%u nvapi_queried=%u",
          (unsigned long long)fgSession,frame,static_cast<void*>(swap.Get()),unsigned(state.status),
          (unsigned long long)fgAnchorSamples,(unsigned long long)fgSdkPresents,fgSdkMin,fgSdkMax,unsigned(queried));
  if(queried)fprintf(stderr," nvapi_status=%d",nvStatus);
  if(queried&&nvStatus==0)fprintf(stderr," driver_fg_multiplier=%u driver_iflip=%u driver_game_sleep=%u driver_sleep_us=%u driver_dfg=%u",
          unsigned(driver.fgMultiplier),unsigned(driver.fullscreenIFlip),unsigned(driver.gameSleep),
          driver.sleepIntervalUs,unsigned(driver.dfgControl));
  fputc('\n',stderr);
  fgReport=now;fgAnchorSamples=fgSdkPresents=0;fgSdkMin=UINT32_MAX;fgSdkMax=0;
 }
 bool shutdown() {
  // A failed marker/GetState after Present cannot be treated as a known
  // input lifetime. Recover the most recent successful Present on the
  // owner thread, or retain the whole Impl if the device is still alive.
  if(dev&&SUCCEEDED(dev->GetDeviceRemovedReason())){
   for(auto& slot:slots)if(slot.inputsUnknown){
    if(!slot.presentSucceeded||GetCurrentThreadId()!=presentOwner||!getState)return false;
    try{sl::DLSSGState state{};ck(getState(viewport,state,nullptr),"recover DLSS input fence");rememberInputs(slot,state);}
    catch(...){return false;}
   }
  }
  if(queue&&fence&&event){try{
    sync();
    // GetState supplies the SDK's input-consumption fence. Even though all
    // mutations are on the presenting queue, drain this fence before release.
    for(auto& slot:slots)waitSlot(slot);
   }catch(...){if(!dev||SUCCEEDED(dev->GetDeviceRemovedReason()))return false;}}
  for(auto& slot:slots)slot.inputsFence.Reset();
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
  if(opticalFlow){opticalFlow->close();opticalFlow.reset();}
  for(auto& c:v4PoolCache){c.color.Reset();c.depth.Reset();c.generation=0;}
#endif
#ifdef MODAVD_HOST_DLSS_SR
  if(dlssSr){try{dlssSr->close();dlssSr.reset();}catch(...){return false;}}
#endif
  if(active){
   try{if(setOptions)fgMode.disable([&](bool enable){applyFgMode(enable);});}
   catch(...){return false;} // retain context if SDK mode/retirement is uncertain
   try{if(queue&&fence&&event&&dev&&SUCCEEDED(dev->GetDeviceRemovedReason()))sync();}catch(...){return false;}
   swap.Reset();slRuntime.nextFrame=frameId+1;active=false;
   if(!dev||FAILED(dev->GetDeviceRemovedReason()))if(!slRuntime.close())return false;
   getState=nullptr;setOptions=nullptr;setReflex=nullptr;sleepReflex=nullptr;markPCL=nullptr;
  }
  return true;
 }
 ~Impl(){
  for(auto& slot:slots)if(slot.mapped){
   auto& upload=slot.nativeColor.upload?slot.nativeColor.upload:slot.color.upload;
   upload->Unmap(0,nullptr);
  }
  if(event)CloseHandle(event);
  if(lockHeld)contextInUse.store(false);
 }
 void waitFence(ID3D12Fence* waitOn,UINT64 value){
   if(!value)return;
   if(!waitOn||value==UINT64_MAX)throw std::runtime_error("invalid DLSS completion fence");
   const auto val=waitOn->GetCompletedValue();
   if(val==UINT64_MAX)throw std::runtime_error("device removed");
   if(val<value){
    hr(waitOn->SetEventOnCompletion(value,event),"event");const auto deadline=GetTickCount64()+5000;
    // A still-registered earlier timeout can signal the shared event. Only
    // the actual requested SDK/client fence value authorizes resource reuse.
    for(;;){const auto completed=waitOn->GetCompletedValue();if(completed==UINT64_MAX)throw std::runtime_error("device removed");
     if(completed>=value)break;const auto now=GetTickCount64();
     if(now>=deadline||WaitForSingleObject(event,DWORD(deadline-now))!=WAIT_OBJECT_0)throw std::runtime_error("fence timeout");}
   }
 }
#ifdef MODAVD_HOST_DLSS_SR
 void scheduleRendererRetirement(FrameSlot& slot){
  if(!slot.rendererLease||slot.rendererRetireScheduled)return;
  auto& lease=*slot.rendererLease;const auto& m=lease.submission.metadata;
  if(slot.inputsUnknown)throw std::runtime_error("renderer SDK input lifetime unknown");
  if(slot.rendererReadState){
   if(slot.inputsFence&&slot.inputsValue)
      hr(queue->Wait(slot.inputsFence.Get(),slot.inputsValue),"wait genuine renderer FG use");
   hr(slot.retireAllocator->Reset(),"renderer retirement allocator");
   hr(slot.retireList->Reset(slot.retireAllocator.Get(),nullptr),"renderer retirement list");
   for(const auto& image:lease.resources){
    D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition={image.Get(),D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,readState,D3D12_RESOURCE_STATE_COMMON};
    slot.retireList->ResourceBarrier(1,&b);
   }
   hr(slot.retireList->Close(),"renderer retirement close");
   ID3D12CommandList* lists[]={slot.retireList.Get()};queue->ExecuteCommandLists(1,lists);
  }
  // This is ordered AFTER real SR work and SDK FG input-consumption fence,
  // not an estimate from a frame counter or successful Present alone.
  hr(queue->Signal(lease.retired.Get(),lease.submission.retired.value),"renderer retirement signal");
  slot.rendererFrame->markGpuUsed();
  if(slot.rendererSession->submitted(m.epoch,m.frame,slot.rendererEvaluated&&slot.rendererPresented)!=frame_inputs::Result::Ok)
      throw std::runtime_error("renderer retirement session order");
  slot.rendererRetireScheduled=true;
 }
 void finishRendererRetirement(FrameSlot& slot){
  if(!slot.rendererLease)return;
  scheduleRendererRetirement(slot);
  auto& lease=*slot.rendererLease;const auto& m=lease.submission.metadata;
  waitFence(lease.retired.Get(),lease.submission.retired.value);
  auto observed=lease.submission.retired;observed.value=lease.retired->GetCompletedValue();
  if(slot.rendererSession->retire(m.epoch,m.frame,observed)!=frame_inputs::Result::Ok)
      throw std::runtime_error("renderer retirement not completed");
  if(!slot.rendererFrame->finishGpu(lease,slot.rendererPresented?
        frame_inputs::ipc::Disposition::Presented:frame_inputs::ipc::Disposition::Rejected))
      throw std::runtime_error("renderer retirement acknowledgement rejected");
  if(slot.rendererPresented&&!explicitReported){
   fprintf(stderr,"HOST_DLSS_EXPLICIT status=gpu_retired real_depth=1 real_motion=1 jitter=(%.4f,%.4f) raw=%ux%u output=%ux%u\n",
          m.jitterX,m.jitterY,m.renderWidth,m.renderHeight,m.outputWidth,m.outputHeight);
   explicitReported=true;
  }
  slot.rendererLease.reset();slot.rendererFrame.reset();slot.rendererSession.reset();
  slot.rendererReadState=slot.rendererRetireScheduled=slot.rendererEvaluated=slot.rendererPresented=false;
 }
#endif
 void waitSlot(FrameSlot& slot){
   if(slot.inputsUnknown&&dev&&SUCCEEDED(dev->GetDeviceRemovedReason()))throw std::runtime_error("DLSS input lifetime unknown");
   waitFence(fence.Get(),slot.clientValue);
   waitFence(slot.inputsFence.Get(),slot.inputsValue);
#ifdef MODAVD_HOST_DLSS_SR
   finishRendererRetirement(slot);
#endif
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
   slot.v4Color.Reset();
   slot.v4Depth.Reset();
   slot.v4Frame.reset();
#endif
   slot.clientValue=slot.inputsValue=0;
   slot.inputsFence.Reset();
 }
 void sync(){hr(queue->Signal(fence.Get(),++fenceId),"signal");waitFence(fence.Get(),fenceId);}
 void begin(ID3D12CommandAllocator* allocator){hr(allocator->Reset(),"reset allocator");hr(list->Reset(allocator,nullptr),"reset list");}
 void execute(){hr(list->Close(),"close list");ID3D12CommandList* q[]={list.Get()};queue->ExecuteCommandLists(1,q);}
 void barrier(ID3D12Resource* r,D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to){D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;b.Transition={r,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,from,to};list->ResourceBarrier(1,&b);}
 Tex texture(DXGI_FORMAT fmt,unsigned width=0,unsigned height=0,bool allocateUpload=true,bool uav=false){Tex t;D3D12_RESOURCE_DESC d{};d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;d.Width=width?width:W;d.Height=height?height:H;d.DepthOrArraySize=1;d.MipLevels=1;d.Format=fmt;d.SampleDesc.Count=1;if(uav)d.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_DEFAULT;hp.CreationNodeMask=hp.VisibleNodeMask=1;
  hr(dev->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&d,readState,nullptr,IID_PPV_ARGS(&t.image)),"texture");
  if(!allocateUpload)return t;
  dev->GetCopyableFootprints(&d,0,1,0,&t.fp,nullptr,nullptr,&t.bytes);hp.Type=D3D12_HEAP_TYPE_UPLOAD;
  D3D12_RESOURCE_DESC b{};b.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;b.Width=t.bytes;b.Height=1;b.DepthOrArraySize=1;b.MipLevels=1;b.SampleDesc.Count=1;b.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  hr(dev->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&b,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&t.upload)),"upload buffer");return t;}
 void upload(Tex& t,const void* data,size_t stride){
  void* ptr{};D3D12_RANGE noRead{0,0};hr(t.upload->Map(0,&noRead,&ptr),"map");for(unsigned y=0;y<t.fp.Footprint.Height;y++)memcpy(static_cast<uint8_t*>(ptr)+t.fp.Offset+size_t(y)*t.fp.Footprint.RowPitch,static_cast<const uint8_t*>(data)+size_t(y)*stride,stride);t.upload->Unmap(0,nullptr);
  barrier(t.image.Get(),readState,D3D12_RESOURCE_STATE_COPY_DEST);
  D3D12_TEXTURE_COPY_LOCATION src{};src.pResource=t.upload.Get();src.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;src.PlacedFootprint=t.fp;
  D3D12_TEXTURE_COPY_LOCATION dst{};dst.pResource=t.image.Get();dst.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
  barrier(t.image.Get(),D3D12_RESOURCE_STATE_COPY_DEST,readState);}
 void openRuntimeDevice(bool useDlssSr){
  ComPtr<IDXGIFactory6> adapters;hr(CreateDXGIFactory2(0,IID_PPV_ARGS(&adapters)),"adapter factory");ComPtr<IDXGIAdapter1> a;
  for(UINT i=0;;i++){ComPtr<IDXGIAdapter1> candidate;if(adapters->EnumAdapters1(i,&candidate)==DXGI_ERROR_NOT_FOUND)break;DXGI_ADAPTER_DESC1 d{};candidate->GetDesc1(&d);
  if(d.VendorId!=0x10de||d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;sl::AdapterInfo ai{};ai.deviceLUID=(uint8_t*)&d.AdapterLuid;ai.deviceLUIDSizeInBytes=sizeof(LUID);if((!fgEnabled||slIsFeatureSupported(sl::kFeatureDLSS_G,ai)==sl::Result::eOk)&&(!useDlssSr||slIsFeatureSupported(sl::kFeatureDLSS,ai)==sl::Result::eOk)){a=candidate;break;}}
  if(!a)throw std::runtime_error("no compatible GPU");
  auto d3d=LoadLibraryExW(L"d3d12.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);auto create=reinterpret_cast<decltype(&D3D12CreateDevice)>(GetProcAddress(d3d,"D3D12CreateDevice"));
  if(!create)throw std::runtime_error("D3D12 missing");hr(create(a.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&slRuntime.native)),"device");
  ck(slSetD3DDevice(slRuntime.native.Get()),"set native device");
  slRuntime.device=slRuntime.native;upgrade(slRuntime.device);
 }
 void init(HWND wnd,unsigned w,unsigned h,const std::wstring& dir,unsigned multiplier,unsigned targetShortEdge){
  if(!wnd||!w||!h||multiplier<1||multiplier>6)throw std::runtime_error("invalid DLSS host configuration");
  if(contextInUse.exchange(true))throw std::runtime_error("DLSS accepts only one host swapchain per process");lockHeld=true;W=inW=w;H=inH=h;unsigned gen=multiplier-1;fgEnabled=gen!=0;
  wchar_t backendName[32]{};
  const auto backendLength=GetEnvironmentVariableW(L"MODAVD_HOST_SUPER_RESOLUTION_BACKEND",backendName,DWORD(std::size(backendName)));
  if(targetShortEdge&&backendLength>=std::size(backendName))throw std::runtime_error("invalid super resolution backend");
  const std::wstring_view srBackend=backendLength<std::size(backendName)?std::wstring_view(backendName,backendLength):std::wstring_view{};
  const bool useDlssSr=srBackend==L"dlss";
  useDlssSrRequested=useDlssSr;
  if(!fgEnabled&&(!useDlssSr||!targetShortEdge))throw std::runtime_error("DLSS host without FG requires DLSS SR");
  if(targetShortEdge&&!srBackend.empty()&&!useDlssSr&&srBackend!=L"fsr1")throw std::runtime_error("invalid super resolution backend");
  if(useDlssSr){
      if(targetShortEdge!=0&&targetShortEdge!=1080&&targetShortEdge!=1440&&targetShortEdge!=2160)throw std::runtime_error("invalid DLSS SR target");
      const auto shortEdge=(std::min)(w,h);
      if(targetShortEdge>shortEdge){
#ifdef MODAVD_HOST_DLSS_SR
          const auto scale=[&](unsigned n){return (uint64_t(n)*targetShortEdge+shortEdge/2)/shortEdge;};
          const auto width=scale(w),height=scale(h);
          if(width>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION||height>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)throw std::runtime_error("DLSS SR target exceeds GPU extent");
          W=unsigned(width);H=unsigned(height);
#else
          throw std::runtime_error("official DLSS SR not built");
#endif
      }
  }else{
#ifdef MODAVD_HOST_SUPER_RESOLUTION
      auto extent=hostSpatialExtent(w,h,targetShortEdge);W=extent.width;H=extent.height;
#else
      if(targetShortEdge)throw std::runtime_error("FSR1 super resolution not built");
#endif
  }
  if(!std::filesystem::path(dir).is_absolute())throw std::runtime_error("DLSS SDK path must be absolute");
  if(fgEnabled&&!verifyDlssRuntime(dir))throw std::runtime_error("NVIDIA FG runtime signature rejected");
  const wchar_t* paths[]={dir.c_str()};std::vector<sl::Feature> features;
  if(fgEnabled){features={sl::kFeatureDLSS_G,sl::kFeatureReflex,sl::kFeaturePCL};}
  if(useDlssSr){
#ifdef MODAVD_HOST_DLSS_SR
      if(!verifyDlssSrRuntime(dir))throw std::runtime_error("NVIDIA DLSS SR runtime signature rejected");
      features.push_back(sl::kFeatureDLSS);
#else
      throw std::runtime_error("official DLSS SR not built");
#endif
  }
  sl::Preferences p{};p.renderAPI=sl::RenderAPI::eD3D12;p.engine=sl::EngineType::eCustom;p.engineVersion="ModAVD host QA 0.56.0";p.projectId="7d2c53b0-998e-4eb5-a65c-58d9ec641824";
  p.flags=sl::PreferenceFlags::eUseManualHooking|sl::PreferenceFlags::eDisableCLStateTracking|sl::PreferenceFlags::eUseDXGIFactoryProxy|sl::PreferenceFlags::eUseFrameBasedResourceTagging;
  p.featuresToLoad=features.data();p.numFeaturesToLoad=uint32_t(features.size());p.pathsToPlugins=paths;p.numPathsToPlugins=1;p.pathToLogsAndData=nullptr;p.logMessageCallback=logMsg;
  if(!slRuntime.usable(fgEnabled,useDlssSr)){
   if(!slRuntime.close())throw std::runtime_error("previous Streamline runtime could not retire");
   ck(slInit(p),"SL init");slRuntime.active=true;slRuntime.fg=fgEnabled;slRuntime.sr=useDlssSr;
   try{openRuntimeDevice(useDlssSr);}catch(...){(void)slRuntime.close();throw;}
  }
  active=true;frameId=slRuntime.nextFrame;
  hr(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)),"factory");upgrade(factory);
  dev=slRuntime.device;
  if(fgEnabled)nativeDiagnosticsDevice=slRuntime.native; // NVAPI receives original device, not SL proxy.
  if(fgEnabled){feature(sl::kFeatureDLSS_G,"slDLSSGGetState",getState);feature(sl::kFeatureDLSS_G,"slDLSSGSetOptions",setOptions);feature(sl::kFeatureReflex,"slReflexSetOptions",setReflex);feature(sl::kFeatureReflex,"slReflexSleep",sleepReflex);feature(sl::kFeaturePCL,"slPCLSetMarker",markPCL);}
  D3D12_COMMAND_QUEUE_DESC q{};q.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;hr(dev->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)),"queue");
  hr(dev->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&alloc)),"allocator");
  hr(dev->CreateCommandList(0,q.Type,alloc.Get(),nullptr,IID_PPV_ARGS(&list)),"list");hr(list->Close(),"initial close");
  hr(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"fence");event=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!event)throw std::runtime_error("fence event unavailable");
  BOOL allow=FALSE;if(SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,&allow,sizeof(allow))))tearing=allow;
  DXGI_SWAP_CHAIN_DESC1 sc{};sc.Width=W;sc.Height=H;sc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;sc.SampleDesc.Count=1;sc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;sc.BufferCount=3;sc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;sc.Scaling=DXGI_SCALING_STRETCH;sc.AlphaMode=DXGI_ALPHA_MODE_IGNORE;sc.Flags=tearing?DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING:0;
  ComPtr<IDXGISwapChain1> temp;hr(factory->CreateSwapChainForHwnd(queue.Get(),wnd,&sc,nullptr,nullptr,&temp),"proxy swapchain");hr(temp.As(&swap),"swapchain3");temp.Reset();
  if(fgEnabled){
  presentOwner=GetCurrentThreadId();
  sl::ReflexOptions reflex{};reflex.mode=sl::ReflexMode::eLowLatency;ck(setReflex(reflex),"reflex");
  sl::DLSSGState state{};ck(getState(viewport,state,nullptr),"DLSS state");
  fprintf(stderr,"HOST_DLSS maxMultiplier=%u requested=%u dynamic=%d\n",state.numFramesToGenerateMax+1,multiplier,int(state.bIsDynamicMFGSupported));
  if(gen>state.numFramesToGenerateMax)throw std::runtime_error("unsupported multiplier");
  if(state.minWidthOrHeight&&(std::min)(W,H)<state.minWidthOrHeight)
      throw std::runtime_error("DLSS-G output resolution below supported minimum");
  fgGeneratedRequested=gen;
  // Initialize resources and the proxy while mode remains off. Enable
  // once, on this owner, only after the first valid input is ready.
  fprintf(stderr,"HOST_DLSS_MODE session=%llu deferred=1 gen=%u owner=%lu\n",
          (unsigned long long)fgSession,gen,(unsigned long)presentOwner);
  depth=texture(DXGI_FORMAT_R32_FLOAT);ui=texture(DXGI_FORMAT_R8_UNORM);
  fprintf(stderr,"HOST_DLSS motion=static_host_plane (fallback: no V4 3D bundle yet)\n");
  // Static vectors exist only when no V4 3D bundle has arrived yet.
  motion=texture(DXGI_FORMAT_R32G32_FLOAT);
  std::vector<float> z(size_t(W)*H,.5f); // Host display plane, not guest geometry.
  std::vector<uint8_t> alpha(size_t(W)*H,0);
  begin(alloc.Get());upload(depth,z.data(),W*4);
  if(motion.image){std::vector<float> mv(size_t(W)*H*2,0.f);upload(motion,mv.data(),W*8);}
  upload(ui,alpha.data(),W);execute();sync();
  // These inputs are immutable for the lifetime of this context. Their
  // initialization-only upload buffers can be released after the fence.
  depth.upload.Reset();motion.upload.Reset();ui.upload.Reset();
  }
  const bool upscale=W!=inW||H!=inH;
  if(upscale){
      if(useDlssSr){
#ifdef MODAVD_HOST_DLSS_SR
          dlssSr=std::make_unique<HostDlssSrPass>();dlssSr->open(dev.Get(),inW,inH,W,H);
#else
          throw std::runtime_error("official DLSS SR not built");
#endif
      }else{
#ifdef MODAVD_HOST_SUPER_RESOLUTION
          spatial=std::make_unique<HostFsr1SpatialPass>();spatial->open(dev.Get(),inW,inH,W,H);
          fprintf(stderr,"HOST_SR backend=AMD_FSR1 %ux%u -> %ux%u\n",inW,inH,W,H);
#else
          throw std::runtime_error("FSR1 super resolution not built");
#endif
      }
  }
  for(unsigned index=0;index<slots.size();++index){
   auto& slot=slots[index];
   hr(dev->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&slot.allocator)),"frame allocator");
  hr(dev->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&slot.postAllocator)),"post allocator");
   // When SR is active only the low-resolution image needs CPU upload.
   slot.color=texture(DXGI_FORMAT_R8G8B8A8_UNORM,W,H,!upscale,useDlssSr&&upscale);
   if(upscale)slot.nativeColor=texture(DXGI_FORMAT_R8G8B8A8_UNORM,inW,inH);
#ifdef MODAVD_HOST_DLSS_SR
   if(dlssSr)dlssSr->bind(index,slot.nativeColor.image.Get());
#endif
   auto& input=slot.nativeColor.upload?slot.nativeColor:slot.color;
   D3D12_RANGE noRead{0,0};hr(input.upload->Map(0,&noRead,reinterpret_cast<void**>(&slot.mapped)),"persistent color slot");
  }
  timings=Timings{};

 }
#ifdef MODAVD_HOST_DLSS_SR
 std::optional<sl::DLSSGState> frameRenderer(const std::shared_ptr<frame_inputs::PendingRendererFrame>& inputFrame){
  if(!inputFrame){disableFgAfterDrain();return {};}
  const auto& packet=inputFrame->packet();const auto& m=packet.metadata;
  frame_inputs::RendererGpuLease lease;
  auto reject=[&](){lease={};inputFrame->dropUnused();disableFgAfterDrain();
                    return std::optional<sl::DLSSGState>{};};
  if(m.renderWidth!=inW||m.renderHeight!=inH||m.outputWidth!=W||m.outputHeight!=H||
     !packet.producer.valid())return reject();
  if((W!=inW||H!=inH)&&qaUpscale&&!dlssSr){
   // This route receives the actual pre-HUD source and exactly matching metadata;
   // the diagnostic pair stream is neither needed nor a source of dimensions.
   auto sr=std::make_unique<HostDlssSrPass>();
   sr->open(dev.Get(),inW,inH,W,H,inW,inH);
   for(unsigned s=0;s<slots.size();++s)sr->bind(s,slots[s].nativeColor.image.Get());
   dlssSr=std::move(sr);
  }
  if((W!=inW||H!=inH) && (!dlssSr||!dlssSr->prepareRendererInput(inW,inH,W,H,m.preExposure)))return reject();
  if(!fgEnabled&&!dlssSr)return reject();
  if(!presentOwner)presentOwner=GetCurrentThreadId();
  if(presentOwner!=GetCurrentThreadId())throw std::runtime_error("renderer present thread changed");
  // The normal presenter owns this device. Transfer handles are imported here
  // only after authenticated IPC and exact same-post token validation.
  if(!inputFrame->import(dev.Get(),lease))return reject();
  // No FrameSession admission or SDK side effects before producer completion.
  // This is the existing bounded fence wait, only on the dedicated worker.
  try{waitFence(lease.ready.Get(),lease.submission.ready.value);}
  catch(const std::exception& e){
   fprintf(stderr,"HOST_DLSS_EXPLICIT status=producer_not_ready reason=%s\n",e.what());
   lastExplicit=false;if(explicitSession)explicitSession->breakHistory();
   return reject(); // no GPU use, exact NeverConsumed proof only
  }
  if(!frame_inputs::validRendererGpuLease(lease,dev.Get()))return reject();
  const bool restart=!lastExplicit||!explicitSession||!(packet.producer==explicitProducer)||
      explicitSession->needsHistoryRestart(m);
  if(restart){
   for(auto& pending:slots)waitSlot(pending);
   lease.submission.metadata.flags|=frame_inputs::Reset; // host history reset; never invent camera/velocity
  }
  if(!explicitSession||!(packet.producer==explicitProducer)){
   if(explicitSession&&!explicitSession->drained())return reject();
   frame_inputs::Negotiation negotiated{frame_inputs::kVersion,true,true,true,true,true,true};
   explicitSession=std::make_shared<frame_inputs::FrameSession>(packet.producer,negotiated);
   explicitProducer=packet.producer;
  }
  if(!explicitSanitizer){
   auto candidate=std::make_unique<frame_inputs::RendererInputSanitizer>();
   if(!candidate->open(dev.Get(),inW,inH))return reject();
   explicitSanitizer=std::move(candidate);
  }
  auto i=frameId++;auto& slot=slots[i%slots.size()];
  waitSlot(slot);
  if(!slot.retireAllocator){
   hr(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&slot.retireAllocator)),"renderer retire allocator");
   hr(dev->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,slot.retireAllocator.Get(),nullptr,IID_PPV_ARGS(&slot.retireList)),"renderer retire list");
   hr(slot.retireList->Close(),"renderer retire list init");
  }
  auto ready=lease.submission.ready;ready.value=lease.ready->GetCompletedValue();
  if(ready.value==UINT64_MAX||ready.value<lease.submission.ready.value)return reject();
  if(explicitSession->submit(packet.producer,lease.submission,restart)!=frame_inputs::Result::Ok)return reject();
  auto acquired=explicitSession->acquire(m.epoch,m.frame,ready,true);
  if(acquired!=frame_inputs::Result::Ok){
   // Explicitly drain the rejected lease with no SDK use; do not falsely
   // mark it evaluated or break ordering by deleting its resource pin.
   if(explicitSession->acquire(m.epoch,m.frame,ready,false)!=frame_inputs::Result::Ok)
       throw std::runtime_error("renderer rejection acquisition order");
   slot.rendererFrame=inputFrame;slot.rendererSession=explicitSession;slot.rendererLease=std::move(lease);
   scheduleRendererRetirement(slot);disableFgAfterDrain();return {};
  }
  slot.rendererFrame=inputFrame;slot.rendererSession=explicitSession;slot.rendererLease=std::move(lease);
  // SDK may retain tagged resources on any failure. Never acknowledge this lease as unused.
  inputFrame->markGpuUsed();
  auto& real=*slot.rendererLease;
  enableFgForReadyFrame(); // authenticated, actual ready fence observed
  sl::FrameToken* token{};ck(slGetNewFrameToken(token,&i),"renderer frame token");
  if(fgEnabled){ck(sleepReflex(*token),"renderer reflex sleep");ck(markPCL(sl::PCLMarker::eSimulationStart,*token),"renderer sim start");
                ck(markPCL(sl::PCLMarker::eSimulationEnd,*token),"renderer sim end");
                ck(markPCL(sl::PCLMarker::eRenderSubmitStart,*token),"renderer start");}
  ComPtr<ID3D12Resource> back;hr(swap->GetBuffer(swap->GetCurrentBackBufferIndex(),IID_PPV_ARGS(&back)),"renderer back buffer");
  hr(queue->Wait(real.ready.Get(),real.submission.ready.value),"renderer actual producer timeline");
  begin(slot.allocator.Get());
  for(const auto& resource:real.resources)barrier(resource.Get(),D3D12_RESOURCE_STATE_COMMON,readState);
  frame_inputs::RendererSdkResources sdk{};
  if(!explicitSanitizer->record(list.Get(),unsigned(i%slots.size()),real,sdk))
      throw std::runtime_error("renderer validity sanitizer failed");
  sdk.output=slot.color.image.Get();
  if(dlssSr){
   barrier(sdk.output,readState,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
   ck(frame_inputs::recordRendererDlssSr(list.Get(),*token,sl::ViewportHandle{1},*explicitSession,real,sdk),"true renderer DLSS SR");
   D3D12_RESOURCE_BARRIER u{};u.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;u.UAV.pResource=sdk.output;list->ResourceBarrier(1,&u);
   barrier(sdk.output,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,readState);
  }else{
   // No SR (equal render/output extents): directly preserve GPU source
   // color, never upload an unrelated Android screenshot.
   auto* source=real.resources[size_t(frame_inputs::Role::PreHudColor)].Get();
   barrier(source,readState,D3D12_RESOURCE_STATE_COPY_SOURCE);
   barrier(sdk.output,readState,D3D12_RESOURCE_STATE_COPY_DEST);list->CopyResource(sdk.output,source);
   barrier(sdk.output,D3D12_RESOURCE_STATE_COPY_DEST,readState);barrier(source,D3D12_RESOURCE_STATE_COPY_SOURCE,readState);
  }
  barrier(sdk.output,readState,D3D12_RESOURCE_STATE_COPY_SOURCE);
  barrier(back.Get(),D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_DEST);list->CopyResource(back.Get(),sdk.output);
  barrier(back.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PRESENT);barrier(sdk.output,D3D12_RESOURCE_STATE_COPY_SOURCE,readState);
  if(fgEnabled)slot.inputsUnknown=true;
  if(fgEnabled)ck(frame_inputs::tagRendererDlssG(list.Get(),*token,viewport,*explicitSession,real,sdk.sanitizedMotion,sdk.output),"true renderer DLSS-G");
  inputFrame->markGpuUsed();execute();slot.rendererReadState=true;slot.rendererEvaluated=true;
  slot.clientValue=++fenceId;hr(queue->Signal(fence.Get(),slot.clientValue),"renderer client slot signal");
  if(fgEnabled){ck(markPCL(sl::PCLMarker::eRenderSubmitEnd,*token),"renderer end");ck(markPCL(sl::PCLMarker::ePresentStart,*token),"renderer present start");}
  slot.inputsUnknown=fgEnabled;slot.presentSucceeded=false;
  auto result=swap->Present(tearing?0:1,tearing?DXGI_PRESENT_ALLOW_TEARING:0);hr(result,"renderer proxy present");
  slot.presentSucceeded=true;
  if(fgEnabled)ck(markPCL(sl::PCLMarker::ePresentEnd,*token),"renderer present end");
  sl::DLSSGState state{};
  if(fgEnabled){ck(getState(viewport,state,nullptr),"renderer DLSS present state");rememberInputs(slot,state);observeFg(state,i);}
  else{state.numFramesActuallyPresented=1;state.status=sl::DLSSGStatus::eOk;}
  slot.rendererPresented=state.status==sl::DLSSGStatus::eOk;
  scheduleRendererRetirement(slot);lastExplicit=slot.rendererPresented;return state;
 }
#endif
#if defined(MODAVD_CAPTURE_V4_PROTOCOL) && defined(MODAVD_HOST_DLSS_SR)
 std::optional<sl::DLSSGState> frameV4(const std::shared_ptr<modavd::CaptureV4Frame>& frame){
  auto reject=[&](){v4History=false;disableFgAfterDrain();return std::optional<sl::DLSSGState>{};};
  if(!frame||!frame->poolSlot||!modavd::capture_v4::sdkInputVerified(frame->packet))return reject();
  const auto& p=frame->packet;
  const auto& ps=*frame->poolSlot;
  if(p.width!=inW||p.height!=inH||ps.width!=inW||ps.height!=inH||
     !ps.colorHandle||!ps.depthHandle||ps.poolIndex>=v4PoolCache.size()||
     Clock::now()-frame->admitted>std::chrono::milliseconds(150))return reject();
  if(p.token.session==v4Session&&p.provenance.postSerial<=v4Post)return reject();
  LUID lid=dev->GetAdapterLuid();uint64_t adapter=0;static_assert(sizeof(lid)==sizeof(adapter));
  std::memcpy(&adapter,&lid,sizeof(adapter));if(adapter!=p.adapter||ps.adapterLuid!=adapter)return reject();
  if(!fgEnabled&&W==inW&&H==inH)return reject();
  if((W!=inW||H!=inH)&&useDlssSrRequested&&!dlssSr){
   auto sr=std::make_unique<HostDlssSrPass>();sr->open(dev.Get(),inW,inH,W,H,inW,inH);
   dlssSr=std::move(sr);
  }
  if(!opticalFlow||opticalFlow->width()!=inW||opticalFlow->height()!=inH){
   auto of=std::make_unique<modavd::HostOpticalFlowEngine>();
   if(!of->open(dev.Get(),queue.Get(),inW,inH))return reject();
   opticalFlow=std::move(of);
  }
  if(!presentOwner)presentOwner=GetCurrentThreadId();
  if(presentOwner!=GetCurrentThreadId())throw std::runtime_error("V4 present owner changed");
  auto i=frameId++;auto& slot=slots[i%slots.size()];waitSlot(slot);

  auto& cache=v4PoolCache[ps.poolIndex];
  if(cache.generation!=ps.generation||cache.width!=ps.width||cache.height!=ps.height||!cache.color||!cache.depth){
   cache.color.Reset();cache.depth.Reset();
   if(FAILED(dev->OpenSharedHandle(ps.colorHandle,IID_PPV_ARGS(&cache.color)))||
      FAILED(dev->OpenSharedHandle(ps.depthHandle,IID_PPV_ARGS(&cache.depth)))||
      !cache.color||!cache.depth)return reject();
   const auto dc=cache.color->GetDesc(),dd=cache.depth->GetDesc();
   if(dc.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D||dc.Width!=inW||dc.Height!=inH||dc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||
      dd.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D||dd.Width!=inW||dd.Height!=inH||dd.Format!=DXGI_FORMAT_R32_FLOAT){
    cache.color.Reset();cache.depth.Reset();return reject();
   }
   cache.generation=ps.generation;cache.width=ps.width;cache.height=ps.height;
  }

  const bool firstOrChanged=!v4History||p.token.session!=v4Session||p.conventions.depth!=v4LastDepthConv;
  const bool depthReversed=(p.conventions.depth==modavd::capture_v4::DepthConvention::Reversed);
  modavd::OpticalFlowOutput ofOut{};
  if(!opticalFlow->compute(i%modavd::HostOpticalFlowEngine::kMaxOutputSlots,
                           cache.color.Get(),cache.depth.Get(),depthReversed,
                           firstOrChanged,ofOut,D3D12_RESOURCE_STATE_COMMON)||
     !ofOut.motionVectors){
   return reject();
  }

  bool reset=firstOrChanged||ofOut.sceneCut||((p.flags&modavd::capture_v4::SceneCutSuggested)!=0);
  if(enableFgForReadyFrame())reset=true;
  sl::Constants constants{};
  if(!modavd::buildV4SlConstants(inW,inH,p.conventions.depth,reset,constants))return reject();

  slot.v4Frame=frame;slot.v4Color=cache.color;slot.v4Depth=cache.depth;
  slot.inputsUnknown=fgEnabled;slot.presentSucceeded=false;
  sl::FrameToken* token{};ck(slGetNewFrameToken(token,&i),"V4 frame token");
  if(fgEnabled){
   ck(sleepReflex(*token),"V4 reflex sleep");
   ck(markPCL(sl::PCLMarker::eSimulationStart,*token),"V4 simulation start");
   ck(markPCL(sl::PCLMarker::eSimulationEnd,*token),"V4 simulation end");
   ck(markPCL(sl::PCLMarker::eRenderSubmitStart,*token),"V4 render start");
   ck(slSetConstants(constants,*token,viewport),"V4 FG constants");
  }
  ComPtr<ID3D12Resource> back;hr(swap->GetBuffer(swap->GetCurrentBackBufferIndex(),IID_PPV_ARGS(&back)),"V4 backbuffer");
  begin(slot.allocator.Get());
  auto* color=slot.v4Color.Get();auto* depthRes=slot.v4Depth.Get();auto* motionRes=ofOut.motionVectors;
  auto* out=slot.color.image.Get();
  barrier(color,D3D12_RESOURCE_STATE_COMMON,readState);
  barrier(depthRes,D3D12_RESOURCE_STATE_COMMON,readState);
  if(dlssSr){
   dlssSr->recordMatched(list.Get(),*token,out,color,depthRes,motionRes,constants);
  }
#ifdef MODAVD_HOST_SUPER_RESOLUTION
  else if(spatial){
   spatial->record(list.Get(),color,readState,out,readState);
  }
#endif
  else{
   barrier(color,readState,D3D12_RESOURCE_STATE_COPY_SOURCE);
   barrier(out,readState,D3D12_RESOURCE_STATE_COPY_DEST);
   list->CopyResource(out,color);
   barrier(out,D3D12_RESOURCE_STATE_COPY_DEST,readState);
   barrier(color,D3D12_RESOURCE_STATE_COPY_SOURCE,readState);
  }
  barrier(out,readState,D3D12_RESOURCE_STATE_COPY_SOURCE);
  barrier(back.Get(),D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyResource(back.Get(),out);
  barrier(back.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PRESENT);
  barrier(out,D3D12_RESOURCE_STATE_COPY_SOURCE,readState);
  if(fgEnabled){
   sl::Extent full{0,0,W,H},render{0,0,inW,inH};
   sl::Resource dz(sl::ResourceType::eTex2d,depthRes,readState),
                mv(sl::ResourceType::eTex2d,motionRes,readState),
                hudless(sl::ResourceType::eTex2d,out,readState);
   auto life=sl::ResourceLifecycle::eValidUntilPresent;
   sl::ResourceTag tags[]={{nullptr,sl::kBufferTypeBackbuffer,life,&full},
                           {&dz,sl::kBufferTypeDepth,life,&render},
                           {&mv,sl::kBufferTypeMotionVectors,life,&render},
                           {&hudless,sl::kBufferTypeHUDLessColor,life,&full}};
   slot.inputsUnknown=true;slot.presentSucceeded=false;
   ck(slSetTagForFrame(*token,viewport,tags,4,list.Get()),"V4 FG tags");
  }
  execute();slot.clientValue=++fenceId;hr(queue->Signal(fence.Get(),slot.clientValue),"V4 real GPU fence");
  if(fgEnabled){ck(markPCL(sl::PCLMarker::eRenderSubmitEnd,*token),"V4 render end");ck(markPCL(sl::PCLMarker::ePresentStart,*token),"V4 present start");}
  hr(swap->Present(tearing?0:1,tearing?DXGI_PRESENT_ALLOW_TEARING:0),"V4 proxy present");slot.presentSucceeded=true;
  if(fgEnabled)ck(markPCL(sl::PCLMarker::ePresentEnd,*token),"V4 present end");
  sl::DLSSGState state{};
  if(fgEnabled){ck(getState(viewport,state,nullptr),"V4 FG state");rememberInputs(slot,state);observeFg(state,i);}
  else{state.numFramesActuallyPresented=1;state.status=sl::DLSSGStatus::eOk;}
  v4Session=p.token.session;v4Post=p.provenance.postSerial;v4LastDepthConv=p.conventions.depth;
  v4History=state.status==sl::DLSSGStatus::eOk&&state.numFramesActuallyPresented>0;
  if(!v4History)disableFgAfterDrain();
  if(p.token.capture<=3||p.token.capture%120==0||!v4History){
   fprintf(stderr,"HOST_CAPTURE_V4_SDK post=%llu capture=%llu of=%u reset=%u cut=%u sdk_status=%u sdk_presents=%u\n",
           (unsigned long long)v4Post,(unsigned long long)p.token.capture,
           unsigned(ofOut.backend),unsigned(reset),unsigned(ofOut.sceneCut),
           unsigned(state.status),state.numFramesActuallyPresented);
  }
  return state;
 }
#endif
 sl::DLSSGState frame(const uint8_t* pixels,size_t stride,bool reset,bool rgb888){
  if(!pixels||stride<size_t(inW)*(rgb888?3:4)){
   disableFgAfterDrain();throw std::runtime_error("invalid host frame");
  }
  static const bool strictNative=[](){
   wchar_t f[2]{};
   return GetEnvironmentVariableW(L"MODAVD_HOST_REQUIRE_RENDERER_INPUT",f,2)==1&&f[0]==L'1';
  }();
  qaAwaiting=strictNative;
  if(qaAwaiting){
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
   v4History=false;
#endif
   if(fgMode.enabled)disableFgAfterDrain();
#ifdef MODAVD_HOST_DLSS_SR
   if(lastExplicit){lastExplicit=false;if(explicitSession)explicitSession->breakHistory();}
#endif
   if(++qaMisses==1)fprintf(stderr,"HOST_DLSS original_rgb=1 sdk_submit=0 reason=awaiting_v4_3d_bundle\n");
   return {};
  }
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
  if(v4History){reset=true;v4History=false;}
  if(++qaMisses==1)fprintf(stderr,"HOST_DLSS mode=fallback_basic_fg reason=awaiting_v4_3d_bundle\n");
#endif
  uint32_t i=frameId++;
#ifdef MODAVD_HOST_DLSS_SR
  if(lastExplicit){reset=true;lastExplicit=false;if(explicitSession)explicitSession->breakHistory();}
#endif

  if(!presentOwner)presentOwner=GetCurrentThreadId();
  if(presentOwner!=GetCurrentThreadId())throw std::runtime_error("DLSS present thread changed");
  auto& slot=slots[i%slots.size()];
  auto ms=[](Clock::time_point a,Clock::time_point b){return std::chrono::duration<double,std::milli>(b-a).count();};
  const auto started=Clock::now();
  waitSlot(slot);
  if(enableFgForReadyFrame())reset=true;
  const auto slotReady=Clock::now();
  sl::FrameToken* token{};ck(slGetNewFrameToken(token,&i),"frame token");
  if(fgEnabled)ck(sleepReflex(*token),"reflex sleep");const auto reflexEnd=Clock::now();
  if(fgEnabled)ck(markPCL(sl::PCLMarker::eSimulationStart,*token),"sim start");
  sl::Constants c{};auto ident=[](){sl::float4x4 m{};for(unsigned j=0;j<4;j++)m[j]=sl::float4(j==0,j==1,j==2,j==3);return m;};
  c.cameraViewToClip=c.clipToCameraView=c.clipToLensClip=c.clipToPrevClip=c.prevClipToClip=ident();
  c.jitterOffset={0,0};c.mvecScale={1.f/W,1.f/H};c.cameraPinholeOffset={0,0};c.cameraPos={0,0,0};c.cameraUp={0,1,0};c.cameraRight={1,0,0};c.cameraFwd={0,0,1};c.cameraNear=.1f;c.cameraFar=100.f;c.cameraFOV=1.0472f;c.cameraAspectRatio=float(W)/H;c.motionVectorsInvalidValue=sl::INVALID_FLOAT;c.depthInverted=sl::eFalse;c.cameraMotionIncluded=sl::eTrue;c.motionVectors3D=sl::eFalse;c.reset=(i==0||reset)?sl::eTrue:sl::eFalse;c.orthographicProjection=sl::eTrue;
  // Constants are submitted after motion estimation so scene resets can be reflected.
  if(fgEnabled){ck(markPCL(sl::PCLMarker::eSimulationEnd,*token),"sim end");ck(markPCL(sl::PCLMarker::eRenderSubmitStart,*token),"render start");}
  ComPtr<ID3D12Resource> back;hr(swap->GetBuffer(swap->GetCurrentBackBufferIndex(),IID_PPV_ARGS(&back)),"proxy back buffer");
  if(fgEnabled){
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
   if(!opticalFlow||opticalFlow->width()!=inW||opticalFlow->height()!=inH){
    auto of=std::make_unique<modavd::HostOpticalFlowEngine>();
    if(of->open(dev.Get(),queue.Get(),inW,inH)){
     opticalFlow=std::move(of);ofHistory=false;
     fprintf(stderr,"HOST_DLSS_OF opened=1 backend=%u size=%ux%u grid=%u\n",
             unsigned(opticalFlow->backend()),opticalFlow->width(),opticalFlow->height(),opticalFlow->gridSize());
     fflush(stderr);
    }else if(!ofLoggedOpen){
     ofLoggedOpen=true;
     fprintf(stderr,"HOST_DLSS_OF opened=0 fallback=static_host_plane\n");
     fflush(stderr);
    }
   }
   if(opticalFlow&&(W!=inW||H!=inH)&&!ofDepth.image){
    ofDepth=texture(DXGI_FORMAT_R32_FLOAT,inW,inH);
    std::vector<float> oz(size_t(inW)*inH,.5f);
    begin(alloc.Get());upload(ofDepth,oz.data(),inW*4);execute();sync();
    ofDepth.upload.Reset();
   }
#endif
  }
  begin(slot.allocator.Get());
  auto& color=slot.color;
  auto& input=slot.nativeColor.upload?slot.nativeColor:color;
  const auto copyStart=Clock::now();
  copyHostFrameToRgba(slot.mapped+input.fp.Offset,input.fp.Footprint.RowPitch,pixels,stride,inW,inH,rgb888);
  const auto copyEnd=Clock::now();
  barrier(input.image.Get(),readState,D3D12_RESOURCE_STATE_COPY_DEST);
  D3D12_TEXTURE_COPY_LOCATION uploadSrc{};uploadSrc.pResource=input.upload.Get();uploadSrc.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;uploadSrc.PlacedFootprint=input.fp;
  D3D12_TEXTURE_COPY_LOCATION uploadDst{};uploadDst.pResource=input.image.Get();uploadDst.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  list->CopyTextureRegion(&uploadDst,0,0,0,&uploadSrc,nullptr);
  barrier(input.image.Get(),D3D12_RESOURCE_STATE_COPY_DEST,readState);
  ID3D12Resource* frameMotion=motion.image.Get();
  sl::Extent mvExtent{0,0,W,H};
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
  if(fgEnabled&&opticalFlow){
   execute();
   ID3D12Resource* ofDepthRes=ofDepth.image?ofDepth.image.Get():depth.image.Get();
   modavd::OpticalFlowOutput ofOut{};
   if(ofDepthRes&&opticalFlow->compute(i%modavd::HostOpticalFlowEngine::kMaxOutputSlots,
                                       input.image.Get(),ofDepthRes,false,
                                       i==0||reset||!ofHistory,ofOut,readState)&&
      ofOut.motionVectors){
    frameMotion=ofOut.motionVectors;
    mvExtent={0,0,inW,inH};
    c.mvecScale={1.f/inW,1.f/inH};
    if(ofOut.sceneCut){reset=true;c.reset=sl::eTrue;}
    ofHistory=true;
    if(i<=2||i%120==0){
     fprintf(stderr,"HOST_DLSS_OF frame=%u backend=%u cut=%u lumaDiff=%.4f size=%ux%u\n",
             i,unsigned(ofOut.backend),unsigned(ofOut.sceneCut),ofOut.meanLumaDiff,inW,inH);
     fflush(stderr);
    }
   }else{
    ofHistory=false;
   }
   begin(slot.postAllocator.Get());
  }
#endif
  if(fgEnabled){if(!frameMotion)throw std::runtime_error("motion texture unavailable");
  ck(slSetConstants(c,*token,viewport),"constants");}
#ifdef MODAVD_HOST_DLSS_SR
  if(dlssSr){
    // Raw frame is already resident in the CPU upload path. A bounded grid
    // observes broad content changes without reading any additional GPU data.
    const auto scene=srScene.observe(pixels,stride,inW,inH,rgb888);
    dlssSr->record(list.Get(),*token,unsigned(i%slots.size()),color.image.Get(),i,i==0||reset||scene.reset,true);
  }
#endif
#ifdef MODAVD_HOST_SUPER_RESOLUTION
  if(spatial)spatial->record(list.Get(),input.image.Get(),readState,color.image.Get(),readState);
#endif
  barrier(color.image.Get(),readState,D3D12_RESOURCE_STATE_COPY_SOURCE);
  barrier(back.Get(),D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_DEST);list->CopyResource(back.Get(),color.image.Get());barrier(back.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PRESENT);barrier(color.image.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,readState);
  if(fgEnabled){sl::Resource rd(sl::ResourceType::eTex2d,depth.image.Get(),readState),rm(sl::ResourceType::eTex2d,frameMotion,readState),rc(sl::ResourceType::eTex2d,color.image.Get(),readState),ru(sl::ResourceType::eTex2d,ui.image.Get(),readState);
  sl::Extent full{0,0,W,H};auto life=sl::ResourceLifecycle::eValidUntilPresent;
  sl::ResourceTag tags[]={{nullptr,sl::kBufferTypeBackbuffer,life,&full},{&rd,sl::kBufferTypeDepth,life,&full},{&rm,sl::kBufferTypeMotionVectors,life,&mvExtent},{&rc,sl::kBufferTypeHUDLessColor,life,&full},{&ru,sl::kBufferTypeUIAlpha,life,&full}};
  ck(slSetTagForFrame(*token,viewport,tags,5,list.Get()),"tag host plane");}execute();
#ifdef MODAVD_HOST_DLSS_SR
  if(dlssSr)dlssSr->markSubmitted();
#endif
  // This fence covers the slot's upload read and allocator use. Signal before
  // proxy Present instead of draining all queued generated frames on the CPU.
  slot.clientValue=++fenceId;
  hr(queue->Signal(fence.Get(),slot.clientValue),"signal frame slot");
  if(fgEnabled){ck(markPCL(sl::PCLMarker::eRenderSubmitEnd,*token),"render end");ck(markPCL(sl::PCLMarker::ePresentStart,*token),"present start");}
  const auto presentStart=Clock::now();
  slot.inputsUnknown=fgEnabled;slot.presentSucceeded=false;
  auto result=swap->Present(tearing?0:1,tearing?DXGI_PRESENT_ALLOW_TEARING:0);hr(result,"proxy present");slot.presentSucceeded=true;
  const auto presentEnd=Clock::now();
  if(fgEnabled)ck(markPCL(sl::PCLMarker::ePresentEnd,*token),"present end");
  // GetState is not thread safe: call it once on the Present owner thread,
  // with null options (no expensive VRAM query). Only its output is counted.
  sl::DLSSGState state{};
  if(fgEnabled){ck(getState(viewport,state,nullptr),"DLSS present state");rememberInputs(slot,state);observeFg(state,i);}
  else{state.numFramesActuallyPresented=1;state.status=sl::DLSSGStatus::eOk;} // exactly one successful native Present, no generated frames
#ifdef MODAVD_HOST_DLSS_SR
  if(dlssSr&&!srReported){
      // Prove the initial SDK evaluation completed on the GPU before announcing
      // success. Subsequent frames remain asynchronously queued.
      waitFence(fence.Get(),slot.clientValue);srReported=true;
      fprintf(stderr,"HOST_SR backend=NVIDIA_DLSS_SR status=gpu_evaluate_complete raw=%ux%u output=%ux%u fg=%s\n",inW,inH,W,H,fgEnabled?"DLSS":"off");
  }
#endif
  const auto finished=Clock::now();
  timings.add(ms(started,slotReady),ms(slotReady,reflexEnd),ms(copyStart,copyEnd),
              ms(reflexEnd,copyStart)+ms(copyEnd,presentStart),ms(presentStart,presentEnd),
              ms(presentEnd,finished),ms(started,finished),state.numFramesActuallyPresented);
  return state;
 }
};

namespace modavd {
DlssHostPresenter::DlssHostPresenter()=default;
DlssHostPresenter::~DlssHostPresenter(){if(impl&&!impl->shutdown())(void)impl.release();}
void DlssHostPresenter::closeRuntime() noexcept {if(!contextInUse.load())(void)slRuntime.close();}
void DlssHostPresenter::open(HWND hwnd,unsigned w,unsigned h,const std::wstring& dir,unsigned multiplier,unsigned targetShortEdge){
    if(impl){if(!impl->shutdown())throw std::runtime_error("previous DLSS session could not retire");impl.reset();}
    impl=std::make_unique<Impl>();
    try {impl->init(hwnd,w,h,dir,multiplier,targetShortEdge);}
    catch(...){if(!impl->shutdown())(void)impl.release();else impl.reset();throw;}
}
bool rendererMetadataConsumerBuilt() noexcept {
#ifdef MODAVD_HOST_DLSS_SR
    return true;
#else
    return false;
#endif
}
RendererFrameExtent rendererFrameExtent(const std::shared_ptr<frame_inputs::PendingRendererFrame>& frame) noexcept {
#ifdef MODAVD_HOST_DLSS_SR
    if(frame)return {frame->packet().metadata.renderWidth,frame->packet().metadata.renderHeight};
#else
    (void)frame;
#endif
    return {};
}
std::optional<DlssHostPresenter::Result> DlssHostPresenter::presentRenderer(
    const std::shared_ptr<frame_inputs::PendingRendererFrame>& frame){
#ifdef MODAVD_HOST_DLSS_SR
    if(!impl)return {};
    auto value=impl->frameRenderer(frame);if(!value)return {};
    return Result{value->numFramesActuallyPresented,uint32_t(value->status)};
#else
    (void)frame;return {};
#endif
}
#if defined(MODAVD_CAPTURE_V4_PROTOCOL) && defined(MODAVD_HOST_DLSS_SR)
std::optional<DlssHostPresenter::Result> DlssHostPresenter::presentV4(const std::shared_ptr<CaptureV4Frame>& frame){
    if(!impl)return {};
    auto state=impl->frameV4(frame);if(!state)return {};
    return Result{state->numFramesActuallyPresented,uint32_t(state->status),true};
}
#endif
DlssHostPresenter::Result DlssHostPresenter::present(const uint8_t* pixels,size_t stride,bool reset,bool rgb888){
    if(!impl)throw std::runtime_error("DLSS not open");
    auto state=impl->frame(pixels,stride,reset,rgb888);
    return {state.numFramesActuallyPresented,uint32_t(state.status),!impl->qaAwaiting};
}
}
namespace modavd {
// Read-only, short-lived hardware query; no swapchain, no emulator and no UI.
HostFgCapabilities queryDlssCapabilities(){
    // Capability queries are also Streamline sessions. Do not unload a live presenter.
    if(contextInUse.exchange(true))return {};
    bool supported=false,dynamic=false,initialized=false;
    unsigned maxMultiplier=0;
    char luid[32]{};
    std::string adapterName;
    ComPtr<ID3D12Device> nativeDevice;
    try{
        wchar_t exe[32768]{};DWORD n=GetModuleFileNameW(nullptr,exe,DWORD(std::size(exe)));
        if(!n||n>=std::size(exe))throw std::runtime_error("module path unavailable");
        auto dir=(std::filesystem::path(exe).parent_path()/L"dlss").wstring();
        if(!verifyDlssRuntime(dir))throw std::runtime_error("NVIDIA runtime signature rejected");
        const wchar_t* paths[]={dir.c_str()};sl::Feature features[]={sl::kFeatureDLSS_G,sl::kFeatureReflex,sl::kFeaturePCL};
        sl::Preferences p{};p.renderAPI=sl::RenderAPI::eD3D12;p.engine=sl::EngineType::eCustom;
        p.engineVersion="ModAVD host 0.56.0";p.projectId="7d2c53b0-998e-4eb5-a65c-58d9ec641824";
        p.flags=sl::PreferenceFlags::eUseManualHooking|sl::PreferenceFlags::eDisableCLStateTracking|sl::PreferenceFlags::eUseDXGIFactoryProxy|sl::PreferenceFlags::eUseFrameBasedResourceTagging;
        p.featuresToLoad=features;p.numFeaturesToLoad=3;p.pathsToPlugins=paths;p.numPathsToPlugins=1;p.logMessageCallback=logMsg;
        ck(slInit(p),"SL init");initialized=true;
        ComPtr<IDXGIFactory6> factory;hr(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)),"DXGI factory");
        ComPtr<IDXGIAdapter1> adapter;DXGI_ADAPTER_DESC1 chosen{};
        for(UINT i=0;;i++){
            ComPtr<IDXGIAdapter1> a;auto h=factory->EnumAdapters1(i,&a);if(h==DXGI_ERROR_NOT_FOUND)break;hr(h,"adapter enumeration");
            DXGI_ADAPTER_DESC1 d{};hr(a->GetDesc1(&d),"adapter description");
            if(d.VendorId!=0x10de||d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;
            sl::AdapterInfo info{};info.deviceLUID=reinterpret_cast<uint8_t*>(&d.AdapterLuid);info.deviceLUIDSizeInBytes=sizeof(LUID);
            if(slIsFeatureSupported(sl::kFeatureDLSS_G,info)==sl::Result::eOk){adapter=a;chosen=d;break;}
        }
        if(!adapter)throw std::runtime_error("no supported NVIDIA adapter");
        auto d3d=LoadLibraryExW(L"d3d12.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto create=d3d?reinterpret_cast<decltype(&D3D12CreateDevice)>(GetProcAddress(d3d,"D3D12CreateDevice")):nullptr;
        if(!create)throw std::runtime_error("D3D12 unavailable");
        hr(create(adapter.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&nativeDevice)),"D3D12 device");
        ck(slSetD3DDevice(nativeDevice.Get()),"set device");
        void* ptr{};ck(slGetFeatureFunction(sl::kFeatureDLSS_G,"slDLSSGGetState",ptr),"query function");
        if(!ptr)throw std::runtime_error("missing DLSS capability function");
        auto get=reinterpret_cast<PFun_slDLSSGGetState*>(ptr);sl::ViewportHandle viewport(0);sl::DLSSGState state{};
        ck(get(viewport,state,nullptr),"DLSS capability");
        if(!state.numFramesToGenerateMax||state.status!=sl::DLSSGStatus::eOk)throw std::runtime_error("DLSS capability unavailable");
        maxMultiplier=(std::min)(6u,state.numFramesToGenerateMax+1);dynamic=state.bIsDynamicMFGSupported==sl::eTrue;
        snprintf(luid,sizeof(luid),"%08x:%08x",unsigned(chosen.AdapterLuid.HighPart),unsigned(chosen.AdapterLuid.LowPart));
        char name[512]{};WideCharToMultiByte(CP_UTF8,0,chosen.Description,-1,name,sizeof(name),nullptr,nullptr);
        adapterName=name;
        supported=true;
    }catch(const std::exception& e){fprintf(stderr,"HOST_DLSS capability unavailable: %s\n",e.what());}
    // Do not admit a new session if shutdown could not retire this one.
    if(!initialized||slShutdown()==sl::Result::eOk){nativeDevice.Reset();contextInUse.store(false);}
    else supported=false;
    if(!supported){maxMultiplier=0;dynamic=false;luid[0]=0;adapterName.clear();}
    return {supported,maxMultiplier,luid,adapterName,dynamic};
}
#ifdef MODAVD_HOST_DLSS_SR
HostFgCapabilities queryDlssSrCapabilities(){
    if(contextInUse.exchange(true))return {};
    bool supported=false,dynamic=false,initialized=false;
    unsigned maxMultiplier=0;
    char luid[32]{};
    std::string adapterName;
    ComPtr<ID3D12Device> nativeDevice;
    try{
        wchar_t exe[32768]{};DWORD n=GetModuleFileNameW(nullptr,exe,DWORD(std::size(exe)));
        if(!n||n>=std::size(exe))throw std::runtime_error("module path unavailable");
        auto dir=(std::filesystem::path(exe).parent_path()/L"dlss").wstring();
        if(!verifyDlssSrRuntime(dir))throw std::runtime_error("NVIDIA runtime signature rejected");
        const wchar_t* paths[]={dir.c_str()};sl::Feature features[]={sl::kFeatureDLSS};
        sl::Preferences p{};p.renderAPI=sl::RenderAPI::eD3D12;p.engine=sl::EngineType::eCustom;
        p.engineVersion="ModAVD host 0.56.0";p.projectId="7d2c53b0-998e-4eb5-a65c-58d9ec641824";
        p.flags=sl::PreferenceFlags::eUseManualHooking|sl::PreferenceFlags::eDisableCLStateTracking|sl::PreferenceFlags::eUseDXGIFactoryProxy|sl::PreferenceFlags::eUseFrameBasedResourceTagging;
        p.featuresToLoad=features;p.numFeaturesToLoad=1;p.pathsToPlugins=paths;p.numPathsToPlugins=1;p.logMessageCallback=logMsg;
        ck(slInit(p),"SL init");initialized=true;
        ComPtr<IDXGIFactory6> factory;hr(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)),"DXGI factory");
        ComPtr<IDXGIAdapter1> adapter;DXGI_ADAPTER_DESC1 chosen{};
        for(UINT i=0;;i++){
            ComPtr<IDXGIAdapter1> a;auto h=factory->EnumAdapters1(i,&a);if(h==DXGI_ERROR_NOT_FOUND)break;hr(h,"adapter enumeration");
            DXGI_ADAPTER_DESC1 d{};hr(a->GetDesc1(&d),"adapter description");
            if(d.VendorId!=0x10de||d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;
            sl::AdapterInfo info{};info.deviceLUID=reinterpret_cast<uint8_t*>(&d.AdapterLuid);info.deviceLUIDSizeInBytes=sizeof(LUID);
            if(slIsFeatureSupported(sl::kFeatureDLSS,info)==sl::Result::eOk){adapter=a;chosen=d;break;}
        }
        if(!adapter)throw std::runtime_error("no supported NVIDIA adapter");
        auto d3d=LoadLibraryExW(L"d3d12.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto create=d3d?reinterpret_cast<decltype(&D3D12CreateDevice)>(GetProcAddress(d3d,"D3D12CreateDevice")):nullptr;
        if(!create)throw std::runtime_error("D3D12 unavailable");
        hr(create(adapter.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&nativeDevice)),"D3D12 device");
        ck(slSetD3DDevice(nativeDevice.Get()),"set device");
        void* ptr{};ck(slGetFeatureFunction(sl::kFeatureDLSS,"slDLSSGetOptimalSettings",ptr),"query SR function");
        if(!ptr)throw std::runtime_error("missing DLSS SR capability function");
        auto get=reinterpret_cast<PFun_slDLSSGetOptimalSettings*>(ptr);
        sl::DLSSOptions opts{};opts.mode=sl::DLSSMode::eMaxPerformance;opts.outputWidth=1280;opts.outputHeight=720;
        sl::DLSSOptimalSettings optimal{};ck(get(opts,optimal),"DLSS SR capability");
        if(!optimal.optimalRenderWidth||!optimal.optimalRenderHeight)throw std::runtime_error("DLSS SR capability unavailable");
        snprintf(luid,sizeof(luid),"%08x:%08x",unsigned(chosen.AdapterLuid.HighPart),unsigned(chosen.AdapterLuid.LowPart));
        char name[512]{};WideCharToMultiByte(CP_UTF8,0,chosen.Description,-1,name,sizeof(name),nullptr,nullptr);
        adapterName=name;
        supported=true;
    }catch(const std::exception& e){fprintf(stderr,"HOST_DLSS_SR capability unavailable: %s\n",e.what());}
    // Do not admit a new session if shutdown could not retire this one.
    if(!initialized||slShutdown()==sl::Result::eOk){nativeDevice.Reset();contextInUse.store(false);}
    else supported=false;
    if(!supported){maxMultiplier=0;dynamic=false;luid[0]=0;adapterName.clear();}
    return {supported,maxMultiplier,luid,adapterName,dynamic};
}
#else
HostFgCapabilities queryDlssSrCapabilities(){return {};}
#endif
}
