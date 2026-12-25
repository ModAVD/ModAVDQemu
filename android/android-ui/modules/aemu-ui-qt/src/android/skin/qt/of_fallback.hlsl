// SPDX-License-Identifier: Apache-2.0
// Pure D3D12 HLSL 3-level hierarchical block-matching optical flow fallback (CS 6_0)
// Outputs CurrentToPreviousPixels (R32G32_FLOAT, W x H) + bilateral depth weights & sceneCut.

cbuffer FallbackParams : register(b0) {
    uint width;
    uint height;
    uint srcW;
    uint srcH;
    uint dstW;
    uint dstH;
    uint gw;
    uint gh;
    uint prevGw;
    uint prevGh;
    uint searchRadius;
    uint doSubpixel;
    uint depthReversed;
    uint resetHistory;
    float sigmaZ;
    float pad0;
};

Texture2D<float4> currentColor : register(t0);
Texture2D<float4> previousColor : register(t1);
Texture2D<float> currentDepth : register(t2);
Texture2D<float> previousDepth : register(t3);
Texture2D<float> curLuma : register(t4);
Texture2D<float> prevLuma : register(t5);
Texture2D<float2> coarseFlow : register(t6);

RWTexture2D<unorm float> outCurL0 : register(u0);
RWTexture2D<unorm float> outPrevL0 : register(u1);
RWTexture2D<unorm float> outDownLuma : register(u2);
RWTexture2D<float2> outFlow : register(u3);
RWTexture2D<float2> outMvec : register(u4);
RWStructuredBuffer<uint> outStats : register(u5);

[numthreads(16, 16, 1)]
void BuildLumaPair(uint3 id : SV_DispatchThreadID) {
    if (id.x >= width || id.y >= height) return;
    float3 c = currentColor.Load(int3(id.xy, 0)).rgb;
    float3 p = previousColor.Load(int3(id.xy, 0)).rgb;
    outCurL0[id.xy] = saturate(dot(c, float3(0.299f, 0.587f, 0.114f)));
    outPrevL0[id.xy] = saturate(dot(p, float3(0.299f, 0.587f, 0.114f)));
}

[numthreads(16, 16, 1)]
void Downsample2x(uint3 id : SV_DispatchThreadID) {
    if (id.x >= dstW || id.y >= dstH) return;
    int2 hi = int2(int(srcW) - 1, int(srcH) - 1);
    int2 p0 = int2(id.xy) * 2;
    float s = curLuma.Load(int3(min(p0 + int2(0, 0), hi), 0)).r
            + curLuma.Load(int3(min(p0 + int2(1, 0), hi), 0)).r
            + curLuma.Load(int3(min(p0 + int2(0, 1), hi), 0)).r
            + curLuma.Load(int3(min(p0 + int2(1, 1), hi), 0)).r;
    outDownLuma[id.xy] = s * 0.25f;
}

float patchSad(int2 centerCur, int2 centerPrev, int2 hi) {
    float sad = 0.0f;
    [unroll]
    for (int py = -2; py <= 2; ++py) {
        [unroll]
        for (int px = -2; px <= 2; ++px) {
            int2 cp = clamp(centerCur + int2(px, py), int2(0, 0), hi);
            int2 pp = clamp(centerPrev + int2(px, py), int2(0, 0), hi);
            sad += abs(curLuma.Load(int3(cp, 0)).r - prevLuma.Load(int3(pp, 0)).r);
        }
    }
    return sad;
}

[numthreads(8, 8, 1)]
void MatchBlock(uint3 id : SV_DispatchThreadID) {
    if (id.x >= gw || id.y >= gh) return;
    int2 hi = int2(int(srcW) - 1, int(srcH) - 1);
    int2 center = min(int2(id.xy) * 4 + int2(2, 2), hi);

    int2 base = int2(0, 0);
    if (prevGw > 0u && prevGh > 0u) {
        int2 cCoord = clamp(int2(id.xy) / 2, int2(0, 0), int2(int(prevGw) - 1, int(prevGh) - 1));
        base = int2(round(coarseFlow.Load(int3(cCoord, 0)).xy * 2.0f));
    }

    int rad = int(searchRadius);
    int2 bestOffset = base;
    float bestCost = 1e30f;

    for (int dy = -rad; dy <= rad; ++dy) {
        for (int dx = -rad; dx <= rad; ++dx) {
            int2 cand = base + int2(dx, dy);
            float cost = patchSad(center, center + cand, hi);
            if (cand.x == 0 && cand.y == 0) {
                cost *= 0.985f;
            }
            if (cost < bestCost) {
                bestCost = cost;
                bestOffset = cand;
            }
        }
    }

    float2 mv = float2(bestOffset);
    if (doSubpixel != 0u) {
        float cL = patchSad(center, center + bestOffset + int2(-1, 0), hi);
        float cR = patchSad(center, center + bestOffset + int2(1, 0), hi);
        float cU = patchSad(center, center + bestOffset + int2(0, -1), hi);
        float cD = patchSad(center, center + bestOffset + int2(0, 1), hi);
        float denomX = cL - 2.0f * bestCost + cR;
        float denomY = cU - 2.0f * bestCost + cD;
        if (denomX > 1e-4f) {
            mv.x += clamp(0.5f * (cL - cR) / denomX, -0.5f, 0.5f);
        }
        if (denomY > 1e-4f) {
            mv.y += clamp(0.5f * (cU - cD) / denomY, -0.5f, 0.5f);
        }
    }

    outFlow[id.xy] = mv;
}

groupshared uint gsCount;
groupshared uint gsLumaSum;
groupshared uint gsDepthJumpSum;

[numthreads(16, 16, 1)]
void FallbackUpsample(uint3 id : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex) {
    if (groupIndex == 0) {
        gsCount = 0u;
        gsLumaSum = 0u;
        gsDepthJumpSum = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    if (id.x < width && id.y < height) {
        float Z_p = currentDepth.Load(int3(id.xy, 0)).r;
        float Z_prev = previousDepth.Load(int3(id.xy, 0)).r;
        float3 cCur = currentColor.Load(int3(id.xy, 0)).rgb;
        float3 cPrev = previousColor.Load(int3(id.xy, 0)).rgb;

        float lumaCur = dot(cCur, float3(0.299f, 0.587f, 0.114f));
        float lumaPrev = dot(cPrev, float3(0.299f, 0.587f, 0.114f));
        float lumaDiff = abs(lumaCur - lumaPrev);

        float linCur = depthReversed ? (1.0f / max(Z_p, 1e-4f)) : (1.0f / max(1.0f - Z_p, 1e-4f));
        float linPrev = depthReversed ? (1.0f / max(Z_prev, 1e-4f)) : (1.0f / max(1.0f - Z_prev, 1e-4f));
        float relJump = abs(linCur - linPrev) / max(max(linCur, linPrev), 1e-4f);
        uint dJump = (relJump > 0.60f) ? 1u : 0u;

        InterlockedAdd(gsCount, 1u);
        InterlockedAdd(gsLumaSum, uint(lumaDiff * 1024.0f + 0.5f));
        InterlockedAdd(gsDepthJumpSum, dJump);

        if (resetHistory != 0u) {
            outMvec[id.xy] = float2(0.0f, 0.0f);
        } else {
            int2 bc = int2(id.xy) / 4;
            float2 sumMV = float2(0.0f, 0.0f);
            float sumW = 0.0f;
            float2 fallbackMV = float2(0.0f, 0.0f);
            float fallbackW = 0.0f;
            const float invTwoSigmaS2 = -0.5f / 16.0f;
            const float invSigmaZ = 1.0f / max(sigmaZ, 1e-5f);

            [unroll]
            for (int dy = -1; dy <= 1; ++dy) {
                [unroll]
                for (int dx = -1; dx <= 1; ++dx) {
                    int2 b = clamp(bc + int2(dx, dy), int2(0, 0), int2(int(gw) - 1, int(gh) - 1));
                    int2 bp = min(b * 4 + int2(2, 2), int2(int(width) - 1, int(height) - 1));
                    float Z_b = currentDepth.Load(int3(bp, 0)).r;
                    float2 dPos = float2(id.xy) - (float2(b) + 0.5f) * 4.0f;
                    float wSpatial = exp(dot(dPos, dPos) * invTwoSigmaS2);
                    float wDepth = exp(-abs(Z_p - Z_b) * invSigmaZ);
                    float w = wSpatial * wDepth;
                    float2 mv = coarseFlow.Load(int3(b, 0)).xy;
                    if (all(isfinite(mv))) {
                        sumMV += w * mv;
                        sumW += w;
                        fallbackMV += wSpatial * mv;
                        fallbackW += wSpatial;
                    }
                }
            }

            float2 finalMV = (sumW > 1e-6f) ? (sumMV / sumW)
                           : ((fallbackW > 1e-6f) ? (fallbackMV / fallbackW) : float2(0.0f, 0.0f));
            if (length(finalMV) < 0.08f || any(!isfinite(finalMV))) {
                finalMV = float2(0.0f, 0.0f);
            }
            outMvec[id.xy] = finalMV;
        }
    }

    GroupMemoryBarrierWithGroupSync();
    if (groupIndex == 0 && gsCount > 0u) {
        InterlockedAdd(outStats[0], gsCount);
        InterlockedAdd(outStats[1], gsLumaSum);
        InterlockedAdd(outStats[2], gsDepthJumpSum);
    }
}
