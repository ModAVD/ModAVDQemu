// SPDX-License-Identifier: Apache-2.0
// Host spatial-only FSR1 wrapper around AMD FidelityFX SDK 2.4.0's MIT
// ffx_fsr1.h. The SDK's EASU and RCAS algorithms are not reimplemented here.
#define FFX_GPU 1
#define FFX_HLSL 1
#define FFX_HALF 0
#define FFX_FSR_EASU_FLOAT
#define FSR_RCAS_F
#include "ffx_core.h"
Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Destination : register(u0);
SamplerState ClampSampler : register(s0);
cbuffer Sizes : register(b0) { uint2 sourceExtent; uint2 outputExtent; };
float4 FsrEasuRF(float2 p){return Source.GatherRed(ClampSampler,p);}
float4 FsrEasuGF(float2 p){return Source.GatherGreen(ClampSampler,p);}
float4 FsrEasuBF(float2 p){return Source.GatherBlue(ClampSampler,p);}
float4 FsrRcasLoadF(int2 p) {
    return Source.Load(int3(clamp(p,int2(0,0),int2(outputExtent)-1),0));
}
void FsrRcasInputF(inout float r,inout float g,inout float b){}
#include "ffx_fsr1.h"
[numthreads(8,8,1)]
void Easu(uint3 id : SV_DispatchThreadID){
    if(any(id.xy>=outputExtent))return;
    uint4 c0=0,c1=0,c2=0,c3=0;
    ffxFsrPopulateEasuConstants(c0,c1,c2,c3,
        float(sourceExtent.x),float(sourceExtent.y),float(sourceExtent.x),float(sourceExtent.y),
        float(outputExtent.x),float(outputExtent.y));
    float3 rgb;
    ffxFsrEasuFloat(rgb,id.xy,c0,c1,c2,c3);
    Destination[id.xy]=float4(saturate(rgb),1.0f);
}
[numthreads(8,8,1)]
void Rcas(uint3 id : SV_DispatchThreadID){
    if(any(id.xy>=outputExtent))return;
    // FSR1 RCAS sharpness is specified in stops. One stop yields 0.5 of the
    // maximum sharpening; this is a fixed conservative spatial filter, not a FPS policy.
    uint4 con=uint4(asuint(exp2(-1.0f)),0,0,0);
    float r,g,b;
    FsrRcasF(r,g,b,id.xy,con);
    Destination[id.xy]=float4(saturate(float3(r,g,b)),1.0f);
}
