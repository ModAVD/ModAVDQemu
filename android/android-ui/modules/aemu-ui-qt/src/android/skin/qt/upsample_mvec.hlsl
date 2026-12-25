// SPDX-License-Identifier: Apache-2.0
// Host GPU Optical Flow: Depth-guided bilateral upsample + scene-cut reduction (CS 6_0)

cbuffer UpsampleParams : register(b0) {
    uint width;
    uint height;
    uint ofW;
    uint ofH;
    uint gridW;
    uint gridH;
    uint gridSize;
    uint depthReversed;
    uint resetHistory;
    float flowSign;
    float sigmaZ;
    float pad0;
};

Texture2D<int2> flowGrid : register(t0);
Texture2D<float> currentDepth : register(t1);
Texture2D<float> previousDepth : register(t2);
Texture2D<float4> currentColor : register(t3);
Texture2D<float4> previousColor : register(t4);

RWTexture2D<unorm float> outLuma : register(u0);
RWTexture2D<float2> outMvec : register(u1);
RWStructuredBuffer<uint> outStats : register(u2);

[numthreads(1, 1, 1)]
void ClearStats(uint3 id : SV_DispatchThreadID) {
    if (id.x == 0) {
        outStats[0] = 0u;
        outStats[1] = 0u;
        outStats[2] = 0u;
        outStats[3] = 0u;
    }
}

[numthreads(16, 16, 1)]
void PrepLuma(uint3 id : SV_DispatchThreadID) {
    if (id.x >= ofW || id.y >= ofH) return;
    int2 coord = int2(min(id.x, width - 1u), min(id.y, height - 1u));
    float3 rgb = currentColor.Load(int3(coord, 0)).rgb;
    float luma = dot(rgb, float3(0.299f, 0.587f, 0.114f));
    outLuma[id.xy] = saturate(luma);
}

groupshared uint gsCount;
groupshared uint gsLumaSum;
groupshared uint gsDepthJumpSum;

[numthreads(16, 16, 1)]
void UpsampleMvec(uint3 id : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex) {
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
            int2 bc = int2(id.xy) / int(gridSize);
            float2 sumMV = float2(0.0f, 0.0f);
            float sumW = 0.0f;
            float2 fallbackMV = float2(0.0f, 0.0f);
            float fallbackW = 0.0f;
            const float invTwoSigmaS2 = -0.5f / max(float(gridSize * gridSize), 1.0f);
            const float invSigmaZ = 1.0f / max(sigmaZ, 1e-5f);

            [unroll]
            for (int dy = -1; dy <= 1; ++dy) {
                [unroll]
                for (int dx = -1; dx <= 1; ++dx) {
                    int2 b = clamp(bc + int2(dx, dy), int2(0, 0), int2(int(gridW) - 1, int(gridH) - 1));
                    int2 bp = min(b * int(gridSize) + int(gridSize / 2u), int2(int(width) - 1, int(height) - 1));
                    float Z_b = currentDepth.Load(int3(bp, 0)).r;
                    float2 dPos = float2(id.xy) - (float2(b) + 0.5f) * float(gridSize);
                    float wSpatial = exp(dot(dPos, dPos) * invTwoSigmaS2);
                    float wDepth = exp(-abs(Z_p - Z_b) * invSigmaZ);
                    float w = wSpatial * wDepth;
                    int2 raw = flowGrid.Load(int3(b, 0)).xy;
                    float2 mv = (float2(raw) / 32.0f) * flowSign;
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
