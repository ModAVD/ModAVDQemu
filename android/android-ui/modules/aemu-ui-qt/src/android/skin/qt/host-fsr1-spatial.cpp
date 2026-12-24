// SPDX-License-Identifier: Apache-2.0
#include "host-fsr1-spatial.h"
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include "host-fsr1-easu.h"
#include "host-fsr1-rcas.h"

using Microsoft::WRL::ComPtr;
namespace modavd {
namespace {
void check(HRESULT result,const char* msg){if(FAILED(result))throw std::runtime_error(msg);}
constexpr auto Read=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto Write=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
void transition(ID3D12GraphicsCommandList* list,ID3D12Resource* r,
                D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to){
    if(from==to)return;
    D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition={r,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,from,to};list->ResourceBarrier(1,&b);
}
D3D12_TEXTURE_COPY_LOCATION location(ID3D12Resource* r){
    D3D12_TEXTURE_COPY_LOCATION l{};l.pResource=r;l.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;return l;
}
void copyTexture(ID3D12GraphicsCommandList* list,ID3D12Resource* destination,ID3D12Resource* source){
    auto dst=location(destination),src=location(source);list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
}
ComPtr<ID3D12Resource> image(ID3D12Device* device,unsigned w,unsigned h,DXGI_FORMAT format,bool uav){
    D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;heap.CreationNodeMask=1;heap.VisibleNodeMask=1;
    D3D12_RESOURCE_DESC d{};d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;d.Width=w;d.Height=h;
    d.DepthOrArraySize=1;d.MipLevels=1;d.Format=format;d.SampleDesc.Count=1;d.Layout=D3D12_TEXTURE_LAYOUT_UNKNOWN;
    d.Flags=uav?D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS:D3D12_RESOURCE_FLAG_NONE;
    ComPtr<ID3D12Resource> r;check(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&d,uav?Write:Read,nullptr,IID_PPV_ARGS(&r)),"FSR1 texture");return r;
}
void verifyTexture(ID3D12Resource* r,unsigned w,unsigned h){
    if(!r)throw std::runtime_error("FSR1 null image");
    auto d=r->GetDesc();
    if(d.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D||d.Width!=w||d.Height!=h||
       d.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||d.SampleDesc.Count!=1||d.DepthOrArraySize!=1)
        throw std::runtime_error("FSR1 image extent/format mismatch");
}
void verifyUav(ID3D12Device* device,DXGI_FORMAT format){
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{format};
    check(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,&support,sizeof(support)),"FSR1 format support");
    if(!(support.Support2&D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE))throw std::runtime_error("FSR1 typed UAV store unavailable");
}
}
HostSpatialExtent hostSpatialExtent(unsigned w,unsigned h,unsigned target){
    if(!w||!h)throw std::invalid_argument("invalid source extent");
    if(target!=0&&target!=1080&&target!=1440&&target!=2160)throw std::invalid_argument("invalid FSR1 target");
    const auto shortEdge=(std::min)(w,h);
    if(!target||target<=shortEdge)return {w,h};
    const auto scale=[=](unsigned n){return (uint64_t(n)*target+shortEdge/2)/shortEdge;};
    const auto width=scale(w),height=scale(h);
    if(width>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION||height>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        throw std::invalid_argument("FSR1 target exceeds GPU texture extent");
    return {unsigned(width),unsigned(height)};
}
struct HostFsr1SpatialPass::Impl {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12Resource> source,intermediate,output;
    ComPtr<ID3D12RootSignature> signature;
    ComPtr<ID3D12PipelineState> easu,rcas;
    ComPtr<ID3D12DescriptorHeap> descriptors;
    unsigned iw=0,ih=0,ow=0,oh=0,step=0;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu(unsigned offset)const{
        auto h=descriptors->GetCPUDescriptorHandleForHeapStart();h.ptr+=SIZE_T(offset)*step;return h;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu(unsigned offset)const{
        auto h=descriptors->GetGPUDescriptorHandleForHeapStart();h.ptr+=UINT64(offset)*step;return h;
    }
    void srv(ID3D12Resource* r,DXGI_FORMAT fmt,unsigned i){
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};d.Format=fmt;d.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;d.Texture2D.MipLevels=1;
        device->CreateShaderResourceView(r,&d,cpu(i));
    }
    void uav(ID3D12Resource* r,DXGI_FORMAT fmt,unsigned i){
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};d.Format=fmt;d.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(r,nullptr,&d,cpu(i));
    }
    void open(ID3D12Device* d,unsigned inW,unsigned inH,unsigned outW,unsigned outH){
        if(!d||!inW||!inH||outW<=inW||outH<=inH)throw std::invalid_argument("FSR1 requires spatial upscale");
        iw=inW;ih=inH;ow=outW;oh=outH;device=d;
        verifyUav(d,DXGI_FORMAT_R16G16B16A16_FLOAT);verifyUav(d,DXGI_FORMAT_R8G8B8A8_UNORM);
        source=image(d,iw,ih,DXGI_FORMAT_R8G8B8A8_UNORM,false);
        intermediate=image(d,ow,oh,DXGI_FORMAT_R16G16B16A16_FLOAT,true);
        output=image(d,ow,oh,DXGI_FORMAT_R8G8B8A8_UNORM,true);
        D3D12_DESCRIPTOR_HEAP_DESC heap{};heap.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heap.NumDescriptors=4;heap.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        check(d->CreateDescriptorHeap(&heap,IID_PPV_ARGS(&descriptors)),"FSR1 descriptors");
        step=d->GetDescriptorHandleIncrementSize(heap.Type);
        srv(source.Get(),DXGI_FORMAT_R8G8B8A8_UNORM,0);uav(intermediate.Get(),DXGI_FORMAT_R16G16B16A16_FLOAT,1);
        srv(intermediate.Get(),DXGI_FORMAT_R16G16B16A16_FLOAT,2);uav(output.Get(),DXGI_FORMAT_R8G8B8A8_UNORM,3);
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0].RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_SRV;ranges[0].NumDescriptors=1;
        ranges[1].RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_UAV;ranges[1].NumDescriptors=1;
        D3D12_ROOT_PARAMETER params[3]{};
        for(unsigned i=0;i<2;i++){
            params[i].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[i].DescriptorTable.NumDescriptorRanges=1;params[i].DescriptorTable.pDescriptorRanges=&ranges[i];
            params[i].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        }
        params[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[2].Constants.Num32BitValues=4;params[2].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        D3D12_STATIC_SAMPLER_DESC sampler{};sampler.Filter=D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MaxAnisotropy=1;sampler.ComparisonFunc=D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.BorderColor=D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;sampler.MaxLOD=D3D12_FLOAT32_MAX;
        sampler.ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC rs{};rs.NumParameters=3;rs.pParameters=params;rs.NumStaticSamplers=1;rs.pStaticSamplers=&sampler;
        const auto dll=GetModuleHandleW(L"d3d12.dll");
        auto serialize=dll?reinterpret_cast<decltype(&D3D12SerializeRootSignature)>(GetProcAddress(dll,"D3D12SerializeRootSignature")):nullptr;
        if(!serialize)throw std::runtime_error("FSR1 root signature unavailable");
        ComPtr<ID3DBlob> blob,errors;
        check(serialize(&rs,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&errors),"FSR1 root signature serialization");
        check(d->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&signature)),"FSR1 root signature");
        D3D12_COMPUTE_PIPELINE_STATE_DESC p{};p.pRootSignature=signature.Get();
        p.CS={kHostFsr1Easu,sizeof(kHostFsr1Easu)};check(d->CreateComputePipelineState(&p,IID_PPV_ARGS(&easu)),"FSR1 EASU PSO");
        p.CS={kHostFsr1Rcas,sizeof(kHostFsr1Rcas)};check(d->CreateComputePipelineState(&p,IID_PPV_ARGS(&rcas)),"FSR1 RCAS PSO");
    }
    void record(ID3D12GraphicsCommandList* list,ID3D12Resource* in,D3D12_RESOURCE_STATES inState,
                ID3D12Resource* dst,D3D12_RESOURCE_STATES dstState){
        verifyTexture(in,iw,ih);verifyTexture(dst,ow,oh);
        transition(list,in,inState,D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(list,source.Get(),Read,D3D12_RESOURCE_STATE_COPY_DEST);
        copyTexture(list,source.Get(),in);
        transition(list,source.Get(),D3D12_RESOURCE_STATE_COPY_DEST,Read);
        transition(list,in,D3D12_RESOURCE_STATE_COPY_SOURCE,inState);
        ID3D12DescriptorHeap* heaps[]={descriptors.Get()};
        list->SetDescriptorHeaps(1,heaps);list->SetComputeRootSignature(signature.Get());
        const unsigned sizes[]={iw,ih,ow,oh};
        list->SetComputeRoot32BitConstants(2,4,sizes,0);
        list->SetPipelineState(easu.Get());list->SetComputeRootDescriptorTable(0,gpu(0));list->SetComputeRootDescriptorTable(1,gpu(1));
        list->Dispatch((ow+7)/8,(oh+7)/8,1);
        transition(list,intermediate.Get(),Write,Read);
        list->SetPipelineState(rcas.Get());list->SetComputeRootDescriptorTable(0,gpu(2));list->SetComputeRootDescriptorTable(1,gpu(3));
        list->Dispatch((ow+7)/8,(oh+7)/8,1);
        transition(list,intermediate.Get(),Read,Write);
        transition(list,output.Get(),Write,D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(list,dst,dstState,D3D12_RESOURCE_STATE_COPY_DEST);
        copyTexture(list,dst,output.Get());
        transition(list,dst,D3D12_RESOURCE_STATE_COPY_DEST,dstState);
        transition(list,output.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,Write);
    }
};
HostFsr1SpatialPass::HostFsr1SpatialPass()=default;
HostFsr1SpatialPass::~HostFsr1SpatialPass()=default;
void HostFsr1SpatialPass::open(ID3D12Device* d,unsigned iw,unsigned ih,unsigned ow,unsigned oh){
    auto next=std::make_unique<Impl>();next->open(d,iw,ih,ow,oh);impl=std::move(next);
}
void HostFsr1SpatialPass::record(ID3D12GraphicsCommandList* list,ID3D12Resource* source,
      D3D12_RESOURCE_STATES sourceState,ID3D12Resource* destination,D3D12_RESOURCE_STATES destinationState){
    if(!impl||!list)throw std::runtime_error("FSR1 not open");
    impl->record(list,source,sourceState,destination,destinationState);
}
}
