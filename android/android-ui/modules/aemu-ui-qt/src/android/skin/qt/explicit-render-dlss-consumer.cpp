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
bool validRendererGpuLease(const RendererGpuLease& l,ID3D12Device* device) noexcept {
    const auto& s=l.submission;const auto& m=s.metadata;
    if(!device||!validMetadata(m)||!s.display.matchedExplicitPresent||s.display.protectedContent||
       s.display.epoch!=m.epoch||s.display.frame!=m.frame||
       !sameDevice(l.ready.Get(),device)||!sameDevice(l.retired.Get(),device)||
       sameObject(l.ready.Get(),l.retired.Get())||
       !validTimeline(s.ready,s.display.owner)||!validTimeline(s.retired,s.display.owner))return false;
    const auto ready=l.ready->GetCompletedValue(),retired=l.retired->GetCompletedValue();
    if(ready==UINT64_MAX||retired==UINT64_MAX||ready<s.ready.value||retired>=s.retired.value)return false;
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
    sl::ResourceTag tags[]={{&depth,sl::kBufferTypeDepth,life,&source},
        {&motion,sl::kBufferTypeMotionVectors,life,&source},
        {&hudless,sl::kBufferTypeHUDLessColor,life,&output}};
    return slSetTagForFrame(token,viewport,tags,3,list);
}
}
