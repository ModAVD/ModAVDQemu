// SPDX-License-Identifier: Apache-2.0
#pragma once
// Data consistency for official host DLSS SR. The raw RGB frame is the only
// observed source. Preserve the genuine high-resolution DLSS reconstruction
// while reducing its projection error back into the observed source pixels.
// This is not an unsharp mask, substitute model, or fabricated game data.
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cstdio>
#include <stdexcept>
namespace modavd {
class HostSrSourceConsistency {
    using Res=Microsoft::WRL::ComPtr<ID3D12Resource>;
    template<class T>using Ptr=Microsoft::WRL::ComPtr<T>;
    unsigned iw{},ih{},ow{},oh{},step{};
    Ptr<ID3D12Device> device;
    Res residual,corrected;
    Ptr<ID3D12RootSignature> root;
    Ptr<ID3D12PipelineState> measure,restore;
    Ptr<ID3D12DescriptorHeap> heap;
    std::array<Res,2> raw,model;
    static constexpr auto R=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    static constexpr auto U=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    static void check(HRESULT hr,const char* name){if(FAILED(hr)){fprintf(stderr,"HOST_SR consistency %s HRESULT=%08lx\n",name,(unsigned long)hr);throw std::runtime_error(name);}}
    static void transition(ID3D12GraphicsCommandList* list,ID3D12Resource* res,D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after){
        D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;b.Transition={res,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,before,after};list->ResourceBarrier(1,&b);
    }
    D3D12_CPU_DESCRIPTOR_HANDLE cpu(unsigned n)const{auto h=heap->GetCPUDescriptorHandleForHeapStart();h.ptr+=size_t(n)*step;return h;}
    D3D12_GPU_DESCRIPTOR_HANDLE gpu(unsigned n)const{auto h=heap->GetGPUDescriptorHandleForHeapStart();h.ptr+=uint64_t(n)*step;return h;}
    Res texture(unsigned w,unsigned h,DXGI_FORMAT fmt){
        D3D12_RESOURCE_DESC d{};d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;d.Width=w;d.Height=h;d.DepthOrArraySize=1;d.MipLevels=1;d.Format=fmt;d.SampleDesc.Count=1;d.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_DEFAULT;hp.CreationNodeMask=hp.VisibleNodeMask=1;
        Res t;check(device->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&d,R,nullptr,IID_PPV_ARGS(&t)),"texture");return t;
    }
    void srv(ID3D12Resource* r,unsigned n){
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};v.Format=r->GetDesc().Format;v.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;v.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;v.Texture2D.MipLevels=1;
        device->CreateShaderResourceView(r,&v,cpu(n));
    }
    void uav(ID3D12Resource* r,unsigned n){
        D3D12_UNORDERED_ACCESS_VIEW_DESC v{};v.Format=r->GetDesc().Format;v.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(r,nullptr,&v,cpu(n));
    }
    static constexpr char shader[]=R"HLSL(
Texture2D<float4> first : register(t0);
Texture2D<float4> second : register(t1);
RWTexture2D<float4> output : register(u0);
cbuffer Params : register(b0){uint2 rawSize;uint2 modelSize;};
float2 AreaWeight(float2 lo,float2 hi,int2 pixel) {
    return max(float2(0,0),min(hi,float2(pixel)+1.0)-max(lo,float2(pixel)));
}
[numthreads(8,8,1)]
void Measure(uint3 id:SV_DispatchThreadID){
    if(any(id.xy>=rawSize))return;
    const float2 ratio=float2(modelSize)/float2(rawSize);
    const float2 lo=float2(id.xy)*ratio,hi=float2(id.xy+1)*ratio;
    const int2 start=int2(floor(lo)),end=min(int2(ceil(hi)),int2(modelSize));
    float3 projected=0;float weight=0;
    [loop]for(int y=start.y;y<end.y;++y)[loop]for(int x=start.x;x<end.x;++x){
        const float2 area=AreaWeight(lo,hi,int2(x,y));const float w=area.x*area.y;
        projected+=second.Load(int3(x,y,0)).rgb*w;weight+=w;
    }
    const float3 observed=first.Load(int3(id.xy,0)).rgb;
    output[id.xy]=float4(observed-projected/max(weight,1e-6),0);
}
[numthreads(8,8,1)]
void Restore(uint3 id:SV_DispatchThreadID){
    if(any(id.xy>=modelSize))return;
    const float2 ratio=float2(rawSize)/float2(modelSize);
    const float2 lo=float2(id.xy)*ratio,hi=float2(id.xy+1)*ratio;
    const int2 start=int2(floor(lo)),end=min(int2(ceil(hi)),int2(rawSize));
    float3 residual=0;float weight=0;
    [loop]for(int y=start.y;y<end.y;++y)[loop]for(int x=start.x;x<end.x;++x){
        const float2 area=AreaWeight(lo,hi,int2(x,y));const float w=area.x*area.y;
        residual+=second.Load(int3(x,y,0)).rgb*w;weight+=w;
    }
    const float4 predicted=first.Load(int3(id.xy,0));
    const float3 delta=residual/max(weight,1e-6);
    // Limit a common gain before correction hits SDR gamut boundaries.
    // This preserves residual chromatic direction and the genuine DLSS
    // prediction, rather than clipping individual color channels. Existing
    // saturated model pixels are preserved but cannot be worsened by this pass.
    const float margin=1.0/255.0;
    float gain=1.0;
    [unroll]for(int c=0;c<3;c++){
      if(delta[c]>0&&predicted[c]+delta[c]>1.0-margin)
        gain=min(gain,max(0.0,(1.0-margin-predicted[c])/delta[c]));
      if(delta[c]<0&&predicted[c]+delta[c]<margin)
        gain=min(gain,max(0.0,(predicted[c]-margin)/(-delta[c])));
    }
    output[id.xy]=float4(saturate(predicted.rgb+gain*delta),predicted.a);
}
)HLSL";
    void bind(unsigned slot,ID3D12Resource* observed,ID3D12Resource* prediction){
        if(raw[slot]){if(raw[slot].Get()!=observed||model[slot].Get()!=prediction)throw std::runtime_error("SR consistency source changed");return;}
        const auto a=observed->GetDesc(),b=prediction->GetDesc();
        if(a.Width!=iw||a.Height!=ih||b.Width!=ow||b.Height!=oh||a.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||b.Format!=a.Format)throw std::runtime_error("SR consistency resource extent mismatch");
        raw[slot]=observed;model[slot]=prediction;const auto base=slot*6;
        srv(observed,base);srv(prediction,base+1);uav(residual.Get(),base+2);
        srv(prediction,base+3);srv(residual.Get(),base+4);uav(corrected.Get(),base+5);
    }
public:
    void open(ID3D12Device* dev,unsigned w,unsigned h,unsigned W,unsigned H){
        if(!dev||!w||!h||W<w||H<h)throw std::runtime_error("invalid SR consistency dimensions");
        iw=w;ih=h;ow=W;oh=H;device=dev;
        residual=texture(iw,ih,DXGI_FORMAT_R16G16B16A16_FLOAT);
        corrected=texture(ow,oh,DXGI_FORMAT_R8G8B8A8_UNORM);
        D3D12_DESCRIPTOR_HEAP_DESC hd{};hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;hd.NumDescriptors=12;
        check(device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&heap)),"descriptor heap");step=device->GetDescriptorHandleIncrementSize(hd.Type);
        D3D12_DESCRIPTOR_RANGE ranges[2]{};ranges[0].RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_SRV;ranges[0].NumDescriptors=2;
        ranges[1].RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_UAV;ranges[1].NumDescriptors=1;ranges[1].OffsetInDescriptorsFromTableStart=2;
        D3D12_ROOT_PARAMETER params[2]{};params[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;params[0].DescriptorTable={2,ranges};params[0].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;params[1].Constants={0,0,4};params[1].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC rd{};rd.NumParameters=2;rd.pParameters=params;
        const auto runtime=GetModuleHandleW(L"d3d12.dll"),compiler=GetModuleHandleW(L"d3dcompiler_47.dll");
        if(!runtime||!compiler)throw std::runtime_error("SR consistency compiler unavailable");
        auto serialize=reinterpret_cast<decltype(&D3D12SerializeRootSignature)>(GetProcAddress(runtime,"D3D12SerializeRootSignature"));
        auto compile=reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(compiler,"D3DCompile"));
        if(!serialize||!compile)throw std::runtime_error("SR consistency shader exports missing");
        Ptr<ID3DBlob> signature,error;
        check(serialize(&rd,D3D_ROOT_SIGNATURE_VERSION_1,&signature,&error),"root serialize");
        check(device->CreateRootSignature(0,signature->GetBufferPointer(),signature->GetBufferSize(),IID_PPV_ARGS(&root)),"root signature");
        auto pipeline=[&](const char* entry,Ptr<ID3D12PipelineState>& pso){
            Ptr<ID3DBlob> binary,err;
            auto status=compile(shader,sizeof(shader)-1,"HostSourceConsistency",nullptr,nullptr,entry,"cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&binary,&err);
            if(FAILED(status)){if(err)fprintf(stderr,"SR consistency shader %s\n",static_cast<const char*>(err->GetBufferPointer()));throw std::runtime_error("SR consistency shader compiler");}
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};pd.pRootSignature=root.Get();pd.CS={binary->GetBufferPointer(),binary->GetBufferSize()};
            check(device->CreateComputePipelineState(&pd,IID_PPV_ARGS(&pso)),"pipeline");
        };
        pipeline("Measure",measure);pipeline("Restore",restore);
    }
    // Both source and actual evaluated DLSS output must be in read state.
    // Preserve source; restore prediction to read state for the caller/FG.
    // One permanent scratch texture avoids optional typed RGBA8 UAV reads.
    void record(ID3D12GraphicsCommandList* list,unsigned slot,ID3D12Resource* source,ID3D12Resource* prediction){
        if(slot>=raw.size()||!source||!prediction)throw std::runtime_error("SR consistency invalid slot");
        bind(slot,source,prediction);
        ID3D12DescriptorHeap* heaps[]={heap.Get()};list->SetDescriptorHeaps(1,heaps);list->SetComputeRootSignature(root.Get());
        const unsigned constants[]={iw,ih,ow,oh};
        transition(list,residual.Get(),R,U);
        list->SetPipelineState(measure.Get());list->SetComputeRootDescriptorTable(0,gpu(slot*6));list->SetComputeRoot32BitConstants(1,4,constants,0);list->Dispatch((iw+7)/8,(ih+7)/8,1);
        transition(list,residual.Get(),U,R);
        transition(list,corrected.Get(),R,U);
        list->SetPipelineState(restore.Get());list->SetComputeRootDescriptorTable(0,gpu(slot*6+3));list->SetComputeRoot32BitConstants(1,4,constants,0);list->Dispatch((ow+7)/8,(oh+7)/8,1);
        transition(list,corrected.Get(),U,D3D12_RESOURCE_STATE_COPY_SOURCE);transition(list,prediction,R,D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(prediction,corrected.Get());transition(list,prediction,D3D12_RESOURCE_STATE_COPY_DEST,R);transition(list,corrected.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,R);
    }
};
}
