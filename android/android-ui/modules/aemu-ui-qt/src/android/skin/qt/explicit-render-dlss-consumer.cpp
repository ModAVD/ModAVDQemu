// SPDX-License-Identifier: Apache-2.0
#include "explicit-render-dlss-consumer.h"
namespace modavd::frame_inputs {
namespace {
using Microsoft::WRL::ComPtr;
constexpr auto Read=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto Write=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
bool sameObject(IUnknown* a,IUnknown* b) noexcept {
    ComPtr<IUnknown> ai,bi;
    return a&&b&&SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&ai)))&&
        SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&bi)))&&ai.Get()==bi.Get();
}
bool sameDevice(ID3D12DeviceChild* object,ID3D12Device* expected) noexcept {
    ComPtr<ID3D12Device> d;
    return object&&expected&&SUCCEEDED(object->GetDevice(IID_PPV_ARGS(&d)))&&sameObject(d.Get(),expected);
}
bool texture(ID3D12Resource* r,ID3D12Device* d,DXGI_FORMAT format,
             uint32_t width,uint32_t height,bool writable=false) noexcept {
    if(!sameDevice(r,d))return false;
    const auto x=r->GetDesc();
    return x.Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D&&x.Width==width&&x.Height==height&&
        x.DepthOrArraySize==1&&x.MipLevels==1&&x.SampleDesc.Count==1&&
        x.Format==format&&x.Layout==D3D12_TEXTURE_LAYOUT_UNKNOWN&&
        !(x.Flags&(D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE|D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER))&&
        (!writable||(x.Flags&D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
}
sl::float4x4 matrix(const Mat4& in) noexcept {
    sl::float4x4 out{};
    for(unsigned i=0;i<4;++i)out[i]=sl::float4(in[4*i],in[4*i+1],in[4*i+2],in[4*i+3]);
    return out;
}
sl::float3 vec3(const Vec3& v) noexcept{return sl::float3(v[0],v[1],v[2]);}
bool registeredAcquisition(const FrameSession& session,const Submission& frame) noexcept {
    const auto* accepted=session.acquiredForSdk(frame.metadata.epoch,frame.metadata.frame);
    if(!accepted||encodeMetadata(frame.metadata)!=encodeMetadata(accepted->metadata)||
       !(accepted->display.owner==frame.display.owner)||
       accepted->display.presentSerial!=frame.display.presentSerial||
       !(accepted->ready.object==frame.ready.object)||!(accepted->retired.object==frame.retired.object)||
       accepted->ready.value!=frame.ready.value||accepted->retired.value!=frame.retired.value||
       accepted->ready.keepAlive!=frame.ready.keepAlive||accepted->retired.keepAlive!=frame.retired.keepAlive)return false;
    for(size_t i=0;i<kRoles;++i){
        const auto& a=accepted->resources[i];const auto& b=frame.resources[i];
        if(!(a.object==b.object)||!(a.allocation==b.allocation)||a.keepAlive!=b.keepAlive||
           a.role!=b.role||a.format!=b.format||a.layout!=b.layout||
           a.allocationOffset!=b.allocationOffset||a.allocationBytes!=b.allocationBytes||
           !(a.owner==b.owner))return false;
    }
    return true;
}
}
static bool validateLease(const RendererGpuLease& l,ID3D12Device* device,bool requireReady) noexcept {
    const auto& s=l.submission;const auto& m=s.metadata;
    if(!device||!validMetadata(m)||!s.display.matchedExplicitPresent||s.display.protectedContent||
       s.display.epoch!=m.epoch||s.display.frame!=m.frame||
       !sameDevice(l.ready.Get(),device)||!sameDevice(l.retired.Get(),device)||
       sameObject(l.ready.Get(),l.retired.Get())||
       !validTimeline(s.ready,s.display.owner)||!validTimeline(s.retired,s.display.owner))return false;
    const auto ready=l.ready->GetCompletedValue(),retired=l.retired->GetCompletedValue();
    if(ready==UINT64_MAX||retired==UINT64_MAX||(requireReady&&ready<s.ready.value)||retired>=s.retired.value)return false;
    constexpr DXGI_FORMAT formats[]={DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R32_FLOAT,
        DXGI_FORMAT_R32G32_FLOAT,DXGI_FORMAT_R8_UNORM,DXGI_FORMAT_R8_UNORM};
    for(size_t i=0;i<kRoles;++i){
        if(!validResource(s.resources[i],Role(i),s.display.owner,m)||
           !texture(l.resources[i].Get(),device,formats[i],m.renderWidth,m.renderHeight))return false;
        for(size_t j=0;j<i;++j)if(sameObject(l.resources[i].Get(),l.resources[j].Get())||
           overlap(s.resources[i],s.resources[j]))return false;
    }
    return true;
}
bool validRendererGpuLease(const RendererGpuLease& l,ID3D12Device* device) noexcept {
    return validateLease(l,device,true);
}
bool makeRendererConstants(const FrameMetadata& m,sl::Constants& c) noexcept {
    if(!validMetadata(m))return false;
    c=sl::Constants{};
    c.cameraViewToClip=matrix(m.cameraViewToClip);
    c.clipToCameraView=matrix(m.clipToCameraView);
    c.clipToPrevClip=matrix(m.clipToPrevClip);
    c.prevClipToClip=matrix(m.prevClipToClip);
    // MFI1 no-distortion contract: no fabricated transform for the renderer.
    Mat4 noDistortion{};for(size_t i=0;i<4;++i)noDistortion[i*4+i]=1.f;
    c.clipToLensClip=matrix(noDistortion);
    c.jitterOffset={m.jitterX,m.jitterY};c.mvecScale={m.mvScaleX,m.mvScaleY};
    c.cameraPinholeOffset={m.pinholeX,m.pinholeY};
    c.cameraPos=vec3(m.cameraPos);c.cameraUp=vec3(m.cameraUp);
    c.cameraRight=vec3(m.cameraRight);c.cameraFwd=vec3(m.cameraFwd);
    c.cameraNear=m.cameraNear;c.cameraFar=m.cameraFar;c.cameraFOV=m.cameraFov;
    c.cameraAspectRatio=m.cameraAspect;c.motionVectorsInvalidValue=sl::INVALID_FLOAT;
    c.depthInverted=(m.flags&DepthInverted)?sl::eTrue:sl::eFalse;
    c.cameraMotionIncluded=sl::eTrue;c.motionVectors3D=sl::eFalse;c.motionVectorsJittered=sl::eFalse;
    c.orthographicProjection=(m.flags&Orthographic)?sl::eTrue:sl::eFalse;
    c.reset=(m.flags&Reset)?sl::eTrue:sl::eFalse;
    return true;
}
sl::Result recordRendererDlssSr(ID3D12GraphicsCommandList* list,const sl::FrameToken& token,
    sl::ViewportHandle viewport,const FrameSession& session,const RendererGpuLease& l,const RendererSdkResources& r) noexcept {
    ComPtr<ID3D12Device> device;
    if(!registeredAcquisition(session,l.submission)||!list||FAILED(list->GetDevice(IID_PPV_ARGS(&device)))||!validRendererGpuLease(l,device.Get()))
        return sl::Result::eErrorInvalidParameter;
    const auto& m=l.submission.metadata;
    if(!texture(r.sanitizedMotion,device.Get(),DXGI_FORMAT_R32G32_FLOAT,m.renderWidth,m.renderHeight)||
       !texture(r.currentColorBias,device.Get(),DXGI_FORMAT_R32_FLOAT,m.renderWidth,m.renderHeight)||
       !texture(r.exposure,device.Get(),DXGI_FORMAT_R32_FLOAT,1,1)||
       !texture(r.output,device.Get(),DXGI_FORMAT_R8G8B8A8_UNORM,m.outputWidth,m.outputHeight,true))
        return sl::Result::eErrorInvalidParameter;
    ID3D12Resource* generated[]={r.sanitizedMotion,r.currentColorBias,r.exposure,r.output};
    for(size_t i=0;i<4;++i){
        for(size_t j=0;j<i;++j)if(sameObject(generated[i],generated[j]))return sl::Result::eErrorInvalidParameter;
        for(const auto& source:l.resources)if(sameObject(generated[i],source.Get()))return sl::Result::eErrorInvalidParameter;
    }
    sl::Constants c{};
    if(!makeRendererConstants(m,c))return sl::Result::eErrorInvalidParameter;
    auto status=slSetConstants(c,token,viewport);
    if(status!=sl::Result::eOk)return status;
    sl::Resource in(sl::ResourceType::eTex2d,l.resources[size_t(Role::PreHudColor)].Get(),Read),
        out(sl::ResourceType::eTex2d,r.output,Write),
        depth(sl::ResourceType::eTex2d,l.resources[size_t(Role::Depth)].Get(),Read),
        motion(sl::ResourceType::eTex2d,r.sanitizedMotion,Read),
        bias(sl::ResourceType::eTex2d,r.currentColorBias,Read),
        exposure(sl::ResourceType::eTex2d,r.exposure,Read);
    auto life=sl::ResourceLifecycle::eValidUntilEvaluate;
    sl::Extent extent{0,0,m.renderWidth,m.renderHeight},output{0,0,m.outputWidth,m.outputHeight},one{0,0,1,1};
    sl::ResourceTag tags[]={{&in,sl::kBufferTypeScalingInputColor,life,&extent},
        {&out,sl::kBufferTypeScalingOutputColor,life,&output},
        {&depth,sl::kBufferTypeDepth,life,&extent},{&motion,sl::kBufferTypeMotionVectors,life,&extent},
        {&bias,sl::kBufferTypeBiasCurrentColorHint,life,&extent},{&exposure,sl::kBufferTypeExposure,life,&one}};
    status=slSetTagForFrame(token,viewport,tags,6,list);
    if(status!=sl::Result::eOk)return status;
    const sl::BaseStructure* args[]={&viewport};
    return slEvaluateFeature(sl::kFeatureDLSS,token,args,1,list);
}
sl::Result tagRendererDlssG(ID3D12GraphicsCommandList* list,const sl::FrameToken& token,
    sl::ViewportHandle viewport,const FrameSession& session,const RendererGpuLease& l,
    ID3D12Resource* sanitizedMotion,ID3D12Resource* hudlessOutput) noexcept {
    ComPtr<ID3D12Device> device;
    if(!registeredAcquisition(session,l.submission)||!list||
       FAILED(list->GetDevice(IID_PPV_ARGS(&device)))||!validRendererGpuLease(l,device.Get()))
        return sl::Result::eErrorInvalidParameter;
    const auto& m=l.submission.metadata;
    if(!texture(sanitizedMotion,device.Get(),DXGI_FORMAT_R32G32_FLOAT,m.renderWidth,m.renderHeight)||
       !texture(hudlessOutput,device.Get(),DXGI_FORMAT_R8G8B8A8_UNORM,m.outputWidth,m.outputHeight)||
       sameObject(sanitizedMotion,hudlessOutput))return sl::Result::eErrorInvalidParameter;
    for(const auto& source:l.resources) {
        if(sameObject(sanitizedMotion,source.Get())||sameObject(hudlessOutput,source.Get()))
            return sl::Result::eErrorInvalidParameter;
    }
    sl::Constants c{};
    if(!makeRendererConstants(m,c))return sl::Result::eErrorInvalidParameter;
    auto status=slSetConstants(c,token,viewport);
    if(status!=sl::Result::eOk)return status;
    sl::Resource depth(sl::ResourceType::eTex2d,l.resources[size_t(Role::Depth)].Get(),Read),
        motion(sl::ResourceType::eTex2d,sanitizedMotion,Read),
        hudless(sl::ResourceType::eTex2d,hudlessOutput,Read);
    auto life=sl::ResourceLifecycle::eValidUntilPresent;
    sl::Extent source{0,0,m.renderWidth,m.renderHeight},output{0,0,m.outputWidth,m.outputHeight};
    sl::ResourceTag tags[]={{nullptr,sl::kBufferTypeBackbuffer,life,&output},
        {&depth,sl::kBufferTypeDepth,life,&source},
        {&motion,sl::kBufferTypeMotionVectors,life,&source},
        {&hudless,sl::kBufferTypeHUDLessColor,life,&output}};
    return slSetTagForFrame(token,viewport,tags,4,list);
}
}

#include "explicit-render-input-frame.h"
#include <d3dcompiler.h>
#include <cstring>
#include <stdexcept>
namespace modavd::frame_inputs {
namespace {
using Microsoft::WRL::ComPtr;
uint64_t packedLuid(LUID id) noexcept {
    return (uint64_t(static_cast<uint32_t>(id.HighPart))<<32)|id.LowPart;
}
HANDLE asHandle(uint64_t raw) noexcept {
    return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(raw));
}
template<class T>std::shared_ptr<const void> comPin(const ComPtr<T>& value) {
    return std::make_shared<const ComPtr<T>>(value);
}
void changeState(ID3D12GraphicsCommandList* list,ID3D12Resource* resource,
                 D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition={resource,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,before,after};
    list->ResourceBarrier(1,&b);
}
constexpr char sanitizeShader[]=R"HLSL(
Texture2D<float2> motion : register(t0);
Texture2D<float> valid : register(t1);
Texture2D<float> hudAlpha : register(t2);
RWTexture2D<float2> sanitizedMotion : register(u0);
RWTexture2D<float> bias : register(u1);
RWTexture2D<float> exposure : register(u2);
cbuffer Params : register(b0){float exposureValue;uint reset;uint2 size;};
[numthreads(8,8,1)]
void Sanitise(uint3 id:SV_DispatchThreadID){
 if(any(id.xy>=size))return;
 float2 m=motion.Load(int3(id.xy,0));
 bool known=!reset&&valid.Load(int3(id.xy,0))>=0.5&&all(isfinite(m))&&all(abs(m)<=float2(size));
 const float invalid=asfloat(0x7f7fffff);
 sanitizedMotion[id.xy]=known?m:float2(invalid,invalid);
 bias[id.xy]=known?saturate(hudAlpha.Load(int3(id.xy,0))):1.0;
 if(all(id.xy==0))exposure[uint2(0,0)]=exposureValue;
}
)HLSL";
}
PendingRendererFrame::PendingRendererFrame(ipc::PresentPacket packet,Acknowledge ack)
    :mPacket(std::move(packet)),mAcknowledge(std::move(ack)) {}
PendingRendererFrame::~PendingRendererFrame(){
    // If GPU access became possible and the owner cannot prove retirement,
    // do not authorize exporter reuse. The transport's disconnect/device
    // loss protocol owns cleanup. The presenter retains this object in
    // its in-flight slot until normal retirement or device teardown.
    if(!mGpuUsed)dropUnused();
    else closeHandles();
}
void PendingRendererFrame::closeHandles() noexcept {
    for(auto& r:mPacket.resources)if(r.receiverHandle){CloseHandle(asHandle(r.receiverHandle));r.receiverHandle=0;}
    for(auto* t:{&mPacket.ready,&mPacket.retired})if(t->receiverHandle){CloseHandle(asHandle(t->receiverHandle));t->receiverHandle=0;}
}
void PendingRendererFrame::acknowledge(ipc::Disposition disposition) noexcept {
    if(mFinished)return;
    mFinished=true;closeHandles();
    if(mAcknowledge)try{mAcknowledge({mPacket.token,disposition,mPacket.retired.value});}catch(...){}
}
void PendingRendererFrame::dropUnused() noexcept {
    // This special authenticated proof is NOT a completed GPU fence.
    // The exporter may retire it only after verifying actual producer
    // readiness and the exact never-consumed token on the private channel.
    if(!mGpuUsed&&!mFinished)acknowledge(ipc::Disposition::NeverConsumed);
}
bool PendingRendererFrame::import(ID3D12Device* device,RendererGpuLease& lease) noexcept {
    try{
        if(mImported||mFinished||!device||packedLuid(device->GetAdapterLuid())!=mPacket.producer.adapter||
           !ipc::validPacket(mPacket))return false;
        std::array<HANDLE,kRoles+2> handles{};
        for(size_t i=0;i<kRoles;++i)handles[i]=asHandle(mPacket.resources[i].receiverHandle);
        handles[kRoles]=asHandle(mPacket.ready.receiverHandle);
        handles[kRoles+1]=asHandle(mPacket.retired.receiverHandle);
        using CompareFn=BOOL(WINAPI*)(HANDLE,HANDLE);
        auto compare=reinterpret_cast<CompareFn>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"),"CompareObjectHandles"));
        if(!compare)return false;
        for(size_t i=0;i<handles.size();++i)for(size_t j=0;j<i;++j)
            if(handles[i]==handles[j]||compare(handles[i],handles[j]))return false;
        RendererGpuLease imported{};
        auto& submission=imported.submission;submission.metadata=mPacket.metadata;
        submission.display={mPacket.producer,mPacket.token.epoch,mPacket.token.frame,mPacket.token.serial,true,false};
        // The authenticated exporter provides immutable registry IDs/ranges
        // for its dedicated shared allocations. The receiver imports each
        // actual native object; pointers or ownership cannot be wire claims.
        for(size_t i=0;i<kRoles;++i){
            const auto& src=mPacket.resources[i];auto& dst=submission.resources[i];
            // D32 source has already been faithfully copied to an R32 export.
            if(src.role==Role::Depth&&(src.format!=Format::R32Float||src.layout!=Layout::ShaderRead))return false;
            if(FAILED(device->OpenSharedHandle(handles[i],IID_PPV_ARGS(&imported.resources[i]))))return false;
            dst.role=src.role;dst.format=src.format;dst.layout=src.layout;
            dst.owner=mPacket.producer;dst.object=src.object;dst.allocation=src.allocation;
            dst.allocationOffset=src.allocationOffset;dst.allocationBytes=src.allocationBytes;
            dst.width=src.width;dst.height=src.height;dst.samples=src.samples;dst.mips=src.mips;dst.layers=src.layers;
            dst.exportedByProducer=true;dst.sampled=true;dst.stored=true;dst.protectedContent=false;
            dst.keepAlive=comPin(imported.resources[i]);
        }
        if(FAILED(device->OpenSharedHandle(handles[kRoles],IID_PPV_ARGS(&imported.ready)))||
           FAILED(device->OpenSharedHandle(handles[kRoles+1],IID_PPV_ARGS(&imported.retired))))return false;
        submission.ready={mPacket.producer,mPacket.ready.object,mPacket.ready.value,true,false,comPin(imported.ready)};
        submission.retired={mPacket.producer,mPacket.retired.object,mPacket.retired.value,true,false,comPin(imported.retired)};
        // Import ownership and shape first; the present worker waits for the actual timeline.
        if(!validateLease(imported,device,false))return false;
        closeHandles();mImported=true;lease=std::move(imported);return true;
    }catch(...){return false;}
}
bool PendingRendererFrame::finishGpu(const RendererGpuLease& lease,ipc::Disposition disposition) noexcept {
    if(!mGpuUsed||mFinished||!lease.retired)return false;
    const auto value=lease.retired->GetCompletedValue();
    if(value==UINT64_MAX||value<mPacket.retired.value)return false;
    acknowledge(disposition);return true;
}

struct RendererInputSanitizer::Impl {
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pso;
    ComPtr<ID3D12DescriptorHeap> heap;
    uint32_t width=0,height=0,step=0;
    struct Slot {ComPtr<ID3D12Resource> motion,bias,exposure;};
    std::array<Slot,2> slots;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu(unsigned n)const{auto h=heap->GetCPUDescriptorHandleForHeapStart();h.ptr+=size_t(n)*step;return h;}
    D3D12_GPU_DESCRIPTOR_HANDLE gpu(unsigned n)const{auto h=heap->GetGPUDescriptorHandleForHeapStart();h.ptr+=uint64_t(n)*step;return h;}
    bool texture(ComPtr<ID3D12Resource>& out,DXGI_FORMAT format,uint32_t w,uint32_t h) {
        D3D12_RESOURCE_DESC d{};d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;d.Width=w;d.Height=h;
        d.DepthOrArraySize=1;d.MipLevels=1;d.Format=format;d.SampleDesc.Count=1;d.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_DEFAULT;hp.CreationNodeMask=hp.VisibleNodeMask=1;
        return SUCCEEDED(dev->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&d,Read,nullptr,IID_PPV_ARGS(&out)));
    }
    bool open(ID3D12Device* d,uint32_t w,uint32_t h) {
        if(!d||!w||!h)return false;dev=d;width=w;height=h;
        D3D12_DESCRIPTOR_HEAP_DESC hd{};hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;hd.NumDescriptors=12;
        if(FAILED(dev->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&heap))))return false;
        step=dev->GetDescriptorHandleIncrementSize(hd.Type);
        for(unsigned i=0;i<slots.size();++i){
            auto& s=slots[i];
            if(!texture(s.motion,DXGI_FORMAT_R32G32_FLOAT,w,h)||!texture(s.bias,DXGI_FORMAT_R32_FLOAT,w,h)||
               !texture(s.exposure,DXGI_FORMAT_R32_FLOAT,1,1))return false;
            ID3D12Resource* outputs[]={s.motion.Get(),s.bias.Get(),s.exposure.Get()};
            for(unsigned j=0;j<3;++j){
                D3D12_UNORDERED_ACCESS_VIEW_DESC u{};u.Format=outputs[j]->GetDesc().Format;
                u.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
                dev->CreateUnorderedAccessView(outputs[j],nullptr,&u,cpu(i*6+3+j));
            }
        }
        D3D12_DESCRIPTOR_RANGE ranges[2]{};ranges[0].RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_SRV;ranges[0].NumDescriptors=3;
        ranges[1].RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_UAV;ranges[1].NumDescriptors=3;
        ranges[1].OffsetInDescriptorsFromTableStart=3;
        D3D12_ROOT_PARAMETER p[2]{};p[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[0].DescriptorTable={2,ranges};p[0].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        p[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;p[1].Constants={0,0,4};
        p[1].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC rd{};rd.NumParameters=2;rd.pParameters=p;
        auto d3d=GetModuleHandleW(L"d3d12.dll");
        static const auto compiler=LoadLibraryExW(L"d3dcompiler_47.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!d3d||!compiler)return false;
        auto serial=reinterpret_cast<decltype(&D3D12SerializeRootSignature)>(GetProcAddress(d3d,"D3D12SerializeRootSignature"));
        auto compile=reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(compiler,"D3DCompile"));
        if(!serial||!compile)return false;
        ComPtr<ID3DBlob> signature,blob,error;
        if(FAILED(serial(&rd,D3D_ROOT_SIGNATURE_VERSION_1,&signature,&error))||
           FAILED(dev->CreateRootSignature(0,signature->GetBufferPointer(),signature->GetBufferSize(),IID_PPV_ARGS(&root)))||
           FAILED(compile(sanitizeShader,sizeof(sanitizeShader)-1,"ExplicitRendererInput",nullptr,nullptr,"Sanitise","cs_5_0",
                          D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&blob,&error)))return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC ps{};ps.pRootSignature=root.Get();ps.CS={blob->GetBufferPointer(),blob->GetBufferSize()};
        return SUCCEEDED(dev->CreateComputePipelineState(&ps,IID_PPV_ARGS(&pso)));
    }
    bool record(ID3D12GraphicsCommandList* list,unsigned slot,const RendererGpuLease& lease,RendererSdkResources& out) {
        if(!list||slot>=slots.size()||!validRendererGpuLease(lease,dev.Get()))return false;
        const auto& m=lease.submission.metadata;
        if(m.renderWidth!=width||m.renderHeight!=height)return false;
        for(unsigned j=0;j<3;++j){
            auto* input=lease.resources[j+2].Get();
            D3D12_SHADER_RESOURCE_VIEW_DESC v{};v.Format=input->GetDesc().Format;
            v.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;v.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;v.Texture2D.MipLevels=1;
            dev->CreateShaderResourceView(input,&v,cpu(slot*6+j));
        }
        auto& s=slots[slot];ID3D12Resource* outputs[]={s.motion.Get(),s.bias.Get(),s.exposure.Get()};
        for(auto* o:outputs)changeState(list,o,Read,Write);
        ID3D12DescriptorHeap* h[]={heap.Get()};list->SetDescriptorHeaps(1,h);
        list->SetComputeRootSignature(root.Get());list->SetPipelineState(pso.Get());
        list->SetComputeRootDescriptorTable(0,gpu(slot*6));
        struct Params {float exposure;uint32_t reset,w,h;} params{m.exposure,uint32_t(bool(m.flags&Reset)),width,height};
        list->SetComputeRoot32BitConstants(1,4,&params,0);list->Dispatch((width+7)/8,(height+7)/8,1);
        for(auto* o:outputs)changeState(list,o,Write,Read);
        out.sanitizedMotion=s.motion.Get();out.currentColorBias=s.bias.Get();out.exposure=s.exposure.Get();return true;
    }
};
RendererInputSanitizer::RendererInputSanitizer()=default;
RendererInputSanitizer::~RendererInputSanitizer()=default;
bool RendererInputSanitizer::open(ID3D12Device* dev,uint32_t w,uint32_t h){
    auto candidate=std::make_unique<Impl>();if(!candidate->open(dev,w,h))return false;
    impl=std::move(candidate);return true;
}
bool RendererInputSanitizer::record(ID3D12GraphicsCommandList* list,unsigned slot,const RendererGpuLease& lease,
                                    RendererSdkResources& out){
    return impl&&impl->record(list,slot,lease,out);
}
} // namespace modavd::frame_inputs
