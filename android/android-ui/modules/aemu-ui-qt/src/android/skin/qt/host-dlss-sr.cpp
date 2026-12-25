// SPDX-License-Identifier: Apache-2.0
#include "host-dlss-sr.h"
#include "host-sr-source-consistency.h"
#include <windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include "sl_dlss.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
using Microsoft::WRL::ComPtr;
namespace {
constexpr auto R=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto U=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
void hr(HRESULT r,const char* text){if(FAILED(r))throw std::runtime_error(text);}
void ck(sl::Result r,const char* text){if(r!=sl::Result::eOk){fprintf(stderr,"DLSS-SR %s SL=%d\n",text,int(r));throw std::runtime_error(text);}}
void barrier(ID3D12GraphicsCommandList* l,ID3D12Resource* res,D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to){
 D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;b.Transition={res,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,from,to};l->ResourceBarrier(1,&b);
}
void uavBarrier(ID3D12GraphicsCommandList* l,ID3D12Resource* res){D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;b.UAV.pResource=res;l->ResourceBarrier(1,&b);}
constexpr char shader[]=R"HLSL(
Texture2D<float4> source : register(t0);
Texture2D<float4> previous : register(t1);
RWTexture2D<float4> color : register(u0);
RWTexture2D<float> depth : register(u1);
RWTexture2D<float2> velocity : register(u2);
RWTexture2D<float> bias : register(u3);
SamplerState linearClamp : register(s0);
cbuffer Params : register(b0){float2 jitter; uint2 size; uint rejectHistory;uint nativeInput;};
float4 CubicWeights(float x) {
 // Cardinal interpolating Catmull-Rom kernel. Unlike bilinear, the negative
 // side lobes preserve high-frequency texture samples at subpixel positions.
 const float x2=x*x,x3=x2*x;
 return float4(-0.5*x+x2-0.5*x3,1.0-2.5*x2+1.5*x3,
               0.5*x+2.0*x2-1.5*x3,-0.5*x2+0.5*x3);
}
float3 SampleHostPlane(float2 uv) {
 uint w,h;source.GetDimensions(w,h);
 const float2 p=uv*float2(w,h)-0.5;
 const int2 base=int2(floor(p));
 const float2 f=frac(p);
 const float4 wx=CubicWeights(f.x),wy=CubicWeights(f.y);
 const int2 hi=int2(w,h)-1;
 float3 sum=0,lo=1,upper=0;
 [unroll]for(int y=0;y<4;y++){
   [unroll]for(int x=0;x<4;x++){
     const float3 v=source.Load(int3(clamp(base+int2(x-1,y-1),int2(0,0),hi),0)).rgb;
     sum+=wx[x]*wy[y]*v;
     // Clamp only to the four samples spanning this actual source coordinate:
     // retain sharp interpolating edges while rejecting new color ringing.
     if(x>=1&&x<=2&&y>=1&&y<=2){lo=min(lo,v);upper=max(upper,v);}
   }
 }
 return clamp(sum,lo,upper);
}
// Native RGB is already in the render-plane extent. Share exact per-texel
// source deltas across the 8x8 region and one-pixel halo. The pre-upsampling
// path retains its original bilinear sample locations and exact math.
#if NATIVE_INPUT
groupshared float sharedDelta[100];
#endif
[numthreads(8,8,1)]
void RenderPlane(uint3 id:SV_DispatchThreadID,uint3 groupId:SV_GroupID,
                 uint3 localId:SV_GroupThreadID,uint localIndex:SV_GroupIndex) {
#if NATIVE_INPUT
 // Uniform per-dispatch branch: all threads, including padded lanes, must
 // reach the group barrier before any out-of-bounds lane returns.
 if(!rejectHistory){
   const int2 origin=int2(groupId.xy)*8-1;
   const int2 hi=int2(size)-1;
   [loop]for(uint n=localIndex;n<100;n+=64){
     const int2 q=clamp(origin+int2(n%10,n/10),int2(0,0),hi);
     const float3 d=abs(source.Load(int3(q,0)).rgb-previous.Load(int3(q,0)).rgb);
     sharedDelta[n]=max(d.r,max(d.g,d.b));
   }
   GroupMemoryBarrierWithGroupSync();
 }
#endif
 if(id.x>=size.x||id.y>=size.y)return;
 // The actual rendered primitive is a fixed orthographic screen plane.
 // Applying subpixel sample shifts to its texture is genuine host jitter.
 const float2 uv=(float2(id.xy)+0.5-jitter)/float2(size);
#if !NATIVE_INPUT
 color[id.xy]=float4(SampleHostPlane(uv),1.0);
#endif
#if QA_COLOR_ONLY
 return; // no writes to depth, motion or bias in QA; a resize of colour only
#endif
 // Compile the steady-state variant without UAV accesses to immutable
 // resources. This also lets the D3D12 validation layer see the exact state.
#if INITIALIZE_PLANE
 depth[id.xy]=0.5;
 velocity[id.xy]=float2(0,0);
#endif
 // Color change, not inferred game object velocity: reject temporal history
 // conservatively in changed neighborhoods; static areas may accumulate.
 if(rejectHistory){bias[id.xy]=1.0;return;}
 float delta=0;
#if NATIVE_INPUT
 const uint start=localId.y*10+localId.x;
 [unroll]for(uint y=0;y<3;y++)[unroll]for(uint x=0;x<3;x++)
   delta=max(delta,sharedDelta[start+y*10+x]);
#else
 const float2 stableUV=(float2(id.xy)+0.5)/float2(size);
 [unroll]for(int y=-1;y<=1;y++)[unroll]for(int x=-1;x<=1;x++){
    float2 q=stableUV+float2(x,y)/float2(size);
    float3 d=abs(source.SampleLevel(linearClamp,q,0).rgb-previous.SampleLevel(linearClamp,q,0).rgb);
    delta=max(delta,max(d.r,max(d.g,d.b)));
 }
#endif
 bias[id.xy]=saturate(delta*85.0);
}
)HLSL";
}
namespace modavd {
struct HostDlssSrPass::Impl {
 ComPtr<ID3D12Device> dev;
 ComPtr<ID3D12Resource> color,depth,motion,bias;
 ComPtr<ID3D12RootSignature> root;ComPtr<ID3D12PipelineState> psoInitial,psoSteady;ComPtr<ID3D12DescriptorHeap> heap;
 std::array<ComPtr<ID3D12Resource>,2> sources;
 unsigned rw{},rh{},ow{},oh{},iw{},ih{},stride{};bool configured=false, evaluationAttempted=false,qaOnly=false;
 bool planeSubmitted=false, planeRecorded=false;
 sl::DLSSOptions ordinaryOptions{};bool rendererOptions=false;
 sl::ViewportHandle viewport{1};
 HostSrSourceConsistency consistency;
 // SDK inline SR helpers cache plugin code addresses in static variables.
 // slShutdown unloads those plugins; a new presenter must resolve fresh
 // addresses or recreation (e.g. resize) jumps into the old DLL mapping.
 PFun_slDLSSGetOptimalSettings* getOptimal=nullptr;
 PFun_slDLSSSetOptions* setOptions=nullptr;
 template<class T> void resolve(T*& out,const char* name){
  void* address=nullptr;
  ck(slGetFeatureFunction(sl::kFeatureDLSS,name,address),name);
  if(!address)throw std::runtime_error("missing DLSS SR feature function");
  out=reinterpret_cast<T*>(address);
 }
 ComPtr<ID3D12Resource> texture(DXGI_FORMAT fmt){
  auto desc=D3D12_RESOURCE_DESC{};desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;desc.Width=rw;desc.Height=rh;desc.DepthOrArraySize=1;
  desc.MipLevels=1;desc.Format=fmt;desc.SampleDesc.Count=1;desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_DEFAULT;hp.CreationNodeMask=hp.VisibleNodeMask=1;
  ComPtr<ID3D12Resource> r;hr(dev->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&desc,R,nullptr,IID_PPV_ARGS(&r)),"DLSS SR plane texture");return r;
 }
 D3D12_CPU_DESCRIPTOR_HANDLE cpu(unsigned i){auto h=heap->GetCPUDescriptorHandleForHeapStart();h.ptr+=size_t(i)*stride;return h;}
 D3D12_GPU_DESCRIPTOR_HANDLE gpu(unsigned i){auto h=heap->GetGPUDescriptorHandleForHeapStart();h.ptr+=uint64_t(i)*stride;return h;}
 void open(ID3D12Device* d,unsigned inW,unsigned inH,unsigned outW,unsigned outH,unsigned qaW,unsigned qaH){
  qaOnly=qaW!=0&&qaH!=0;
  if(!d||!inW||!inH||outW<inW||outH<inH)throw std::runtime_error("invalid DLSS SR plane extent");
  dev=d;iw=inW;ih=inH;ow=outW;oh=outH;
  resolve(getOptimal,"slDLSSGetOptimalSettings");
  resolve(setOptions,"slDLSSSetOptions");
  sl::DLSSOptions opts{};opts.outputWidth=ow;opts.outputHeight=oh;opts.colorBuffersHDR=sl::eFalse;opts.useAutoExposure=sl::eTrue;
  // Query every supported preset; choose a valid render extent nearest the
  // actual supplied texture. Never pretend that pre-resampled input is native.
  double best=1e300;sl::DLSSOptimalSettings chosen{};
  const std::array<sl::DLSSMode,6> modes{
      sl::DLSSMode::eMaxQuality,sl::DLSSMode::eBalanced,sl::DLSSMode::eMaxPerformance,
      sl::DLSSMode::eUltraPerformance,sl::DLSSMode::eUltraQuality,sl::DLSSMode::eDLAA};
  opts.qualityPreset=opts.balancedPreset=opts.ultraQualityPreset=opts.dlaaPreset=sl::DLSSPreset::ePresetK;
  opts.performancePreset=sl::DLSSPreset::ePresetM;opts.ultraPerformancePreset=sl::DLSSPreset::ePresetL;
  sl::DLSSOptions selected=opts;
  for(size_t mi=0;mi<modes.size();++mi){
   const auto mode=modes[mi];
   if(!qaOnly&&mi>=4)break;
   opts.mode=mode;sl::DLSSOptimalSettings r{};
   if(getOptimal(opts,r)!=sl::Result::eOk||!r.optimalRenderWidth||!r.optimalRenderHeight)continue;
   const auto minW=r.renderWidthMin?r.renderWidthMin:r.optimalRenderWidth,maxW=r.renderWidthMax?r.renderWidthMax:r.optimalRenderWidth;
   const auto minH=r.renderHeightMin?r.renderHeightMin:r.optimalRenderHeight,maxH=r.renderHeightMax?r.renderHeightMax:r.optimalRenderHeight;
   if(minW>maxW||minH>maxH)continue;
   const auto w=qaOnly?qaW:std::clamp(iw,minW,maxW), h=qaOnly?qaH:std::clamp(ih,minH,maxH);
   if(qaOnly?(w<minW||w>maxW||h<minH||h>maxH):(w<iw||h<ih))continue; // never ask SDK to pre-downsample the observed guest frame
   // Prefer exact original-size input in the accepted dynamic-resolution range,
   // then mode nominal size closest to input; otherwise explicit resampling.
   const double dist=std::abs(std::log(double(w)/iw))+std::abs(std::log(double(h)/ih));
   const double nominal=std::abs(std::log(double(r.optimalRenderWidth)/iw))+std::abs(std::log(double(r.optimalRenderHeight)/ih));
   const double score=10*dist+nominal;
   if(score<best){best=score;rw=w;rh=h;chosen=r;selected=opts;}
  }
  if(best==1e300||!rw||!rh||rw>ow||rh>oh)throw std::runtime_error("no valid DLSS SR render extent");
  // Explicit official Transformer presets; requested does not imply the
  // driver resolved the same preset. Runtime provenance remains separate.
  ordinaryOptions=selected;
  ck(setOptions(viewport,selected),"DLSS SR options");configured=true;
  const char* preset=selected.mode==sl::DLSSMode::eMaxPerformance?"M":selected.mode==sl::DLSSMode::eUltraPerformance?"L":"K";
  fprintf(stderr,"HOST_SR_INIT backend=NVIDIA_DLSS_SR mode=%u requestedTransformerPreset=%s resolvedPreset=unverified raw=%ux%u renderPlane=%ux%u output=%ux%u sdkOptimal=%ux%u sdkRange=%ux%u..%ux%u sourceFilter=%s correction=source-consistency-box-v2-gamut history=scene-change-and-local-bias\n",
          unsigned(selected.mode),preset,iw,ih,rw,rh,ow,oh,chosen.optimalRenderWidth,chosen.optimalRenderHeight,chosen.renderWidthMin,chosen.renderHeightMin,chosen.renderWidthMax,chosen.renderHeightMax,(rw==iw&&rh==ih)?"raw-texture-zero-jitter":"catmull-rom-preupsample-zero-jitter");
  color=texture(DXGI_FORMAT_R8G8B8A8_UNORM);
  if(!qaOnly){depth=texture(DXGI_FORMAT_R32_FLOAT);motion=texture(DXGI_FORMAT_R32G32_FLOAT);bias=texture(DXGI_FORMAT_R32_FLOAT);}
  D3D12_DESCRIPTOR_HEAP_DESC hd{};hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;hd.NumDescriptors=12;
  hr(dev->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&heap)),"DLSS SR descriptors");stride=dev->GetDescriptorHandleIncrementSize(hd.Type);
  for(unsigned slot=0;slot<2;++slot){
   ID3D12Resource* res[]={color.Get(),depth.Get(),motion.Get(),bias.Get()};for(unsigned i=0;i<4;++i){
    D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};const DXGI_FORMAT formats[]={DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R32_FLOAT,DXGI_FORMAT_R32G32_FLOAT,DXGI_FORMAT_R32_FLOAT};desc.Format=formats[i];desc.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(res[i],nullptr,&desc,cpu(slot*6+2+i));
   }
  }
  D3D12_DESCRIPTOR_RANGE ranges[2]{};ranges[0].RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_SRV;ranges[0].NumDescriptors=2;ranges[1].RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_UAV;ranges[1].NumDescriptors=4;ranges[1].OffsetInDescriptorsFromTableStart=2;
  D3D12_ROOT_PARAMETER params[2]{};params[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;params[0].DescriptorTable={2,ranges};params[0].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
  params[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;params[1].Constants={0,0,6};params[1].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
  D3D12_STATIC_SAMPLER_DESC sampler{};sampler.Filter=D3D12_FILTER_MIN_MAG_MIP_LINEAR;sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP;sampler.ComparisonFunc=D3D12_COMPARISON_FUNC_ALWAYS;sampler.MaxLOD=D3D12_FLOAT32_MAX;sampler.MaxAnisotropy=1;sampler.ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
  D3D12_ROOT_SIGNATURE_DESC rd{};rd.NumParameters=2;rd.pParameters=params;rd.NumStaticSamplers=1;rd.pStaticSamplers=&sampler;
  const auto d3d=LoadLibraryExW(L"d3d12.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32),compiler=LoadLibraryExW(L"d3dcompiler_47.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
  if(!d3d||!compiler)throw std::runtime_error("D3D12 shader compiler unavailable");
  auto serialize=reinterpret_cast<decltype(&D3D12SerializeRootSignature)>(GetProcAddress(d3d,"D3D12SerializeRootSignature"));
  auto compile=reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(compiler,"D3DCompile"));
  if(!serialize||!compile)throw std::runtime_error("D3D shader exports missing");
  ComPtr<ID3DBlob> signature,err;
  hr(serialize(&rd,D3D_ROOT_SIGNATURE_VERSION_1,&signature,&err),"DLSS SR root serialize");
  hr(dev->CreateRootSignature(0,signature->GetBufferPointer(),signature->GetBufferSize(),IID_PPV_ARGS(&root)),"DLSS SR root signature");
  auto createPlanePso=[&](bool initialize,ComPtr<ID3D12PipelineState>& pso){
   const D3D_SHADER_MACRO defines[]={{"NATIVE_INPUT",(rw==iw&&rh==ih)?"1":"0"},{"INITIALIZE_PLANE",initialize?"1":"0"},{"QA_COLOR_ONLY",qaOnly?"1":"0"},{nullptr,nullptr}};
   ComPtr<ID3DBlob> bytecode,shaderErr;
   auto status=compile(shader,sizeof(shader)-1,"HostPlane",defines,nullptr,"RenderPlane","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&bytecode,&shaderErr);
   if(FAILED(status)){if(shaderErr)fprintf(stderr,"DLSS SR shader %s\n",static_cast<const char*>(shaderErr->GetBufferPointer()));throw std::runtime_error("DLSS SR host plane compiler");}
   D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};pd.pRootSignature=root.Get();pd.CS={bytecode->GetBufferPointer(),bytecode->GetBufferSize()};
   hr(dev->CreateComputePipelineState(&pd,IID_PPV_ARGS(&pso)),"DLSS SR plane PSO");
  };
  if(!qaOnly)createPlanePso(true,psoInitial);
  createPlanePso(false,psoSteady);
  if(!qaOnly)consistency.open(dev.Get(),iw,ih,ow,oh);
 }
 void bind(unsigned slot,ID3D12Resource* source){
  if(slot>=sources.size()||!source)throw std::runtime_error("invalid DLSS SR slot");
  auto d=source->GetDesc();if(d.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||d.Width!=iw||d.Height!=ih)throw std::runtime_error("DLSS SR source mismatch");
  sources[slot]=source;D3D12_SHADER_RESOURCE_VIEW_DESC v{};v.Format=d.Format;v.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;v.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;v.Texture2D.MipLevels=1;
  dev->CreateShaderResourceView(source,&v,cpu(slot*6));dev->CreateShaderResourceView(source,&v,cpu((1-slot)*6+1));
 }
 bool prepareRendererInput(unsigned rW,unsigned rH,unsigned oW,unsigned oH,float preExposure){
  // Genuine game-native metadata is never silently resampled to satisfy a
  // model. Use the existing official SDK mode only at exact accepted input.
  if(!configured||rw!=iw||rh!=ih||rW!=rw||rH!=rh||oW!=ow||oH!=oh)return false;
  auto options=ordinaryOptions;options.useAutoExposure=sl::eFalse;options.preExposure=preExposure;
  if(setOptions(viewport,options)!=sl::Result::eOk)return false;
  rendererOptions=true;evaluationAttempted=true;return true;
 }
 void record(ID3D12GraphicsCommandList* list,const sl::FrameToken& token,unsigned slot,ID3D12Resource* output,unsigned frame,bool reset,bool retainHistory){
  if(rendererOptions){
   ck(setOptions(viewport,ordinaryOptions),"DLSS SR restore host-plane options");
   rendererOptions=false;reset=true;retainHistory=false;
  }

  if(slot>=sources.size()||!sources[slot]||!output)throw std::runtime_error("DLSS SR unbound slot");
  auto d=output->GetDesc();if(d.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||d.Width!=ow||d.Height!=oh||!(d.Flags&D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS))throw std::runtime_error("DLSS SR target mismatch");
  // BiasCurrentColor is actual per-pixel image change, not guest motion.
  // Initial/unknown/cut frames reject all history; stable areas accumulate.
  if(!sources[1-slot])throw std::runtime_error("DLSS SR previous slot not bound");
  (void)frame;
  const bool nativeInput=rw==iw&&rh==ih;
  const bool initializePlane=!planeSubmitted;
  struct Params {float x,y;uint32_t w,h,reject,native;} p{0.f,0.f,rw,rh,(reset||!retainHistory)?1u:0u,nativeInput?1u:0u};
  // The native-input branch never writes color; skip unnecessary transitions.
  // Immutable static-plane depth/motion are initialized only on the first
  // submitted list, and remain shader-readable in this direct-queue context.
  if(!nativeInput)barrier(list,color.Get(),R,U);
  if(initializePlane){barrier(list,depth.Get(),R,U);barrier(list,motion.Get(),R,U);}
  barrier(list,bias.Get(),R,U);
  ID3D12DescriptorHeap* heaps[]={heap.Get()};list->SetDescriptorHeaps(1,heaps);list->SetComputeRootSignature(root.Get());list->SetPipelineState(initializePlane?psoInitial.Get():psoSteady.Get());
  list->SetComputeRootDescriptorTable(0,gpu(slot*6));list->SetComputeRoot32BitConstants(1,6,&p,0);list->Dispatch((rw+7)/8,(rh+7)/8,1);
  if(!nativeInput)barrier(list,color.Get(),U,R);
  if(initializePlane){barrier(list,depth.Get(),U,R);barrier(list,motion.Get(),U,R);}
  barrier(list,bias.Get(),U,R);
  barrier(list,output,R,U);
  auto id=[](){sl::float4x4 m{};for(unsigned i=0;i<4;++i)m[i]=sl::float4(i==0,i==1,i==2,i==3);return m;};
  sl::Constants c{};c.cameraViewToClip=c.clipToCameraView=c.clipToLensClip=c.clipToPrevClip=c.prevClipToClip=id();
  c.jitterOffset={p.x,p.y};c.mvecScale={1.f/rw,1.f/rh};c.cameraPinholeOffset={0,0};c.cameraPos={0,0,0};c.cameraUp={0,1,0};c.cameraRight={1,0,0};c.cameraFwd={0,0,1};c.cameraNear=0.f;c.cameraFar=1.f;c.cameraFOV=1.0472f;c.cameraAspectRatio=float(rw)/rh;
  c.motionVectorsInvalidValue=sl::INVALID_FLOAT;c.depthInverted=sl::eFalse;c.cameraMotionIncluded=sl::eTrue;c.motionVectors3D=sl::eFalse;c.motionVectorsJittered=sl::eFalse;c.orthographicProjection=sl::eTrue;c.reset=(reset||!retainHistory)?sl::eTrue:sl::eFalse;
  ck(slSetConstants(c,token,viewport),"DLSS SR constants");
  sl::Resource ci(sl::ResourceType::eTex2d,nativeInput?sources[slot].Get():color.Get(),R),co(sl::ResourceType::eTex2d,output,U),de(sl::ResourceType::eTex2d,depth.Get(),R),mv(sl::ResourceType::eTex2d,motion.Get(),R),mask(sl::ResourceType::eTex2d,bias.Get(),R);
  sl::Extent in{0,0,rw,rh},out{0,0,ow,oh};auto now=sl::ResourceLifecycle::eValidUntilEvaluate;
  sl::ResourceTag tags[]={{&ci,sl::kBufferTypeScalingInputColor,now,&in},{&co,sl::kBufferTypeScalingOutputColor,now,&out},{&de,sl::kBufferTypeDepth,now,&in},{&mv,sl::kBufferTypeMotionVectors,now,&in},{&mask,sl::kBufferTypeBiasCurrentColorHint,now,&in}};
  ck(slSetTagForFrame(token,viewport,tags,5,list),"DLSS SR tags");
  const sl::BaseStructure* inputs[]={&viewport};
  evaluationAttempted=true; // May allocate provider resources even on a failed evaluation.
  ck(slEvaluateFeature(sl::kFeatureDLSS,token,inputs,1,list),"DLSS SR evaluation");
  uavBarrier(list,output);barrier(list,output,U,R);
  consistency.record(list,slot,sources[slot].Get(),output);
  // Recording alone does not prove execution. A discarded list must leave
  // the next record eligible to initialize its immutable plane again.
  planeRecorded=initializePlane;
 }
 void recordQa(ID3D12GraphicsCommandList* list,const sl::FrameToken& token,unsigned slot,
               ID3D12Resource* output,ID3D12Resource* z,ID3D12Resource* mv,const sl::Constants& c){
  if(!qaOnly||slot>=sources.size()||!sources[slot]||!output||!z||!mv)throw std::runtime_error("invalid V3 QA inputs");
  ID3D12Resource* ci=sources[slot].Get();
  if(rw!=iw||rh!=ih){
   barrier(list,color.Get(),R,U);
   struct Params {float x,y;uint32_t w,h,reject,native;} p{0,0,rw,rh,1,0};
   ID3D12DescriptorHeap* heaps[]={heap.Get()};list->SetDescriptorHeaps(1,heaps);
   list->SetComputeRootSignature(root.Get());list->SetPipelineState(psoSteady.Get());
   list->SetComputeRootDescriptorTable(0,gpu(slot*6));list->SetComputeRoot32BitConstants(1,6,&p,0);
   list->Dispatch((rw+7)/8,(rh+7)/8,1);barrier(list,color.Get(),U,R);ci=color.Get();
  }
  ck(slSetConstants(c,token,viewport),"V3 QA SR constants");barrier(list,output,R,U);
  sl::Resource src(sl::ResourceType::eTex2d,ci,R),dst(sl::ResourceType::eTex2d,output,U),
               dep(sl::ResourceType::eTex2d,z,R),vec(sl::ResourceType::eTex2d,mv,R);
  sl::Extent in{0,0,rw,rh},out{0,0,ow,oh};auto life=sl::ResourceLifecycle::eValidUntilEvaluate;
  sl::ResourceTag tags[]={{&src,sl::kBufferTypeScalingInputColor,life,&in},{&dst,sl::kBufferTypeScalingOutputColor,life,&out},
                          {&dep,sl::kBufferTypeDepth,life,&in},{&vec,sl::kBufferTypeMotionVectors,life,&in}};
  ck(slSetTagForFrame(token,viewport,tags,4,list),"V3 QA SR tags");
  const sl::BaseStructure* inputs[]={&viewport};evaluationAttempted=true;
  ck(slEvaluateFeature(sl::kFeatureDLSS,token,inputs,1,list),"V3 QA SR evaluate");
  uavBarrier(list,output);barrier(list,output,U,R);
 }
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
 void recordMatched(ID3D12GraphicsCommandList* list,const sl::FrameToken& token,ID3D12Resource* output,
               ID3D12Resource* ci,ID3D12Resource* z,ID3D12Resource* mv,const sl::Constants& c){
  if(!qaOnly||rw!=iw||rh!=ih||!ci||!output||!z||!mv)throw std::runtime_error("V4 SR source validation");
  if(rendererOptions){ck(setOptions(viewport,ordinaryOptions),"V4 SR auto exposure options");rendererOptions=false;}
  ck(slSetConstants(c,token,viewport),"V4 SR constants");barrier(list,output,R,U);
  sl::Resource src(sl::ResourceType::eTex2d,ci,R),dst(sl::ResourceType::eTex2d,output,U),
               dep(sl::ResourceType::eTex2d,z,R),vec(sl::ResourceType::eTex2d,mv,R);
  sl::Extent in{0,0,rw,rh},out{0,0,ow,oh};auto life=sl::ResourceLifecycle::eValidUntilEvaluate;
  sl::ResourceTag tags[]={{&src,sl::kBufferTypeScalingInputColor,life,&in},{&dst,sl::kBufferTypeScalingOutputColor,life,&out},
                          {&dep,sl::kBufferTypeDepth,life,&in},{&vec,sl::kBufferTypeMotionVectors,life,&in}};
  ck(slSetTagForFrame(token,viewport,tags,4,list),"V4 SR tags");
  const sl::BaseStructure* inputs[]={&viewport};evaluationAttempted=true;
  ck(slEvaluateFeature(sl::kFeatureDLSS,token,inputs,1,list),"V4 real SR evaluate");
  uavBarrier(list,output);barrier(list,output,U,R);
 }
#endif
 void markSubmitted(){
  if(planeRecorded)planeSubmitted=true;
  planeRecorded=false;
 }
 void close(){
  if(!configured)return;
  sl::DLSSOptions off{};ck(setOptions(viewport,off),"DLSS SR off");
  // A cancelled presentation epoch may configure the feature without
  // evaluating it. Streamline creates the viewport on first evaluation,
  // and slFreeResources rejects a viewport that does not yet exist.
  // Never ignore a failed free after evaluation has been attempted.
  if(evaluationAttempted){
   ck(slFreeResources(sl::kFeatureDLSS,viewport),"DLSS SR free");
   fprintf(stderr,"HOST_SR_CLOSE backend=NVIDIA_DLSS_SR evaluated=1 freed=1\n");
  }else{
   fprintf(stderr,"HOST_SR_CLOSE backend=NVIDIA_DLSS_SR evaluated=0 freed=0\n");
  }
  configured=false;
  evaluationAttempted=false;
  planeSubmitted=planeRecorded=false;
 }
};
HostDlssSrPass::HostDlssSrPass()=default;
HostDlssSrPass::~HostDlssSrPass()=default;
void HostDlssSrPass::open(ID3D12Device* d,unsigned iw,unsigned ih,unsigned ow,unsigned oh,unsigned qw,unsigned qh){impl=std::make_unique<Impl>();try{impl->open(d,iw,ih,ow,oh,qw,qh);}catch(...){try{impl->close();}catch(...){}throw;}}
void HostDlssSrPass::bind(unsigned i,ID3D12Resource* s){impl->bind(i,s);}
bool HostDlssSrPass::prepareRendererInput(unsigned rw,unsigned rh,unsigned ow,unsigned oh,float pre){return impl&&impl->prepareRendererInput(rw,rh,ow,oh,pre);}
void HostDlssSrPass::record(ID3D12GraphicsCommandList* l,const sl::FrameToken& t,unsigned i,ID3D12Resource* o,unsigned f,bool reset,bool retain){impl->record(l,t,i,o,f,reset,retain);}
void HostDlssSrPass::recordQa(ID3D12GraphicsCommandList* l,const sl::FrameToken& t,unsigned i,ID3D12Resource* o,ID3D12Resource* d,ID3D12Resource* m,const sl::Constants& c){impl->recordQa(l,t,i,o,d,m,c);}
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
void HostDlssSrPass::recordMatched(ID3D12GraphicsCommandList* l,const sl::FrameToken& t,ID3D12Resource* o,ID3D12Resource* c,ID3D12Resource* d,ID3D12Resource* m,const sl::Constants& s){impl->recordMatched(l,t,o,c,d,m,s);}
#endif
void HostDlssSrPass::markSubmitted(){if(impl)impl->markSubmitted();}
void HostDlssSrPass::close(){if(impl){impl->close();impl.reset();}}
}
