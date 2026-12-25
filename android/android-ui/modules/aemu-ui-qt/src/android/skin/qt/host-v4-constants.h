// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
#include <capture-v4-wire.h>
#include "sl_consts.h"
#include "sl_matrix_helpers.h"
#include <cmath>
#include <cstdint>

namespace modavd {

inline sl::float4x4 identityFloat4x4() noexcept {
    sl::float4x4 m{};
    for (uint32_t i = 0; i < 4; ++i) {
        m[i] = sl::float4(i == 0 ? 1.0f : 0.0f,
                          i == 1 ? 1.0f : 0.0f,
                          i == 2 ? 1.0f : 0.0f,
                          i == 3 ? 1.0f : 0.0f);
    }
    return m;
}

// Builds Streamline sl::Constants for Capture-V4 host GPU optical flow frames.
// Exact row-major Standard vs Reversed projection + sl::matrixFullInvert.
inline bool buildV4SlConstants(uint32_t inW,
                               uint32_t inH,
                               capture_v4::DepthConvention depthConv,
                               bool reset,
                               sl::Constants& out) noexcept {
    if (!inW || !inH || depthConv == capture_v4::DepthConvention::Unknown) {
        return false;
    }

    constexpr float kFovY = 1.0471975512f;  // 60 degrees in radians
    constexpr float kNear = 0.1f;
    constexpr float kFar = 10000.0f;
    const float aspect = static_cast<float>(inW) / static_cast<float>(inH);
    const float fy = 1.0f / std::tan(kFovY * 0.5f);
    const float fx = fy / aspect;
    const bool reversed = (depthConv == capture_v4::DepthConvention::Reversed);

    sl::float4x4 proj{};
    proj[0] = sl::float4(fx, 0.0f, 0.0f, 0.0f);
    proj[1] = sl::float4(0.0f, fy, 0.0f, 0.0f);
    if (!reversed) {
        // Standard Z: [0, 1] left-handed clip space
        proj[2] = sl::float4(0.0f, 0.0f, kFar / (kFar - kNear), 1.0f);
        proj[3] = sl::float4(0.0f, 0.0f, (-kNear * kFar) / (kFar - kNear), 0.0f);
    } else {
        // Reversed-Z: [1, 0] left-handed clip space
        proj[2] = sl::float4(0.0f, 0.0f, -kNear / (kFar - kNear), 1.0f);
        proj[3] = sl::float4(0.0f, 0.0f, (kNear * kFar) / (kFar - kNear), 0.0f);
    }

    out = sl::Constants{};
    out.cameraViewToClip = proj;
    sl::matrixFullInvert(out.clipToCameraView, out.cameraViewToClip);
    out.clipToLensClip = identityFloat4x4();
    out.clipToPrevClip = identityFloat4x4();
    out.prevClipToClip = identityFloat4x4();

    out.jitterOffset = {0.0f, 0.0f};
    out.mvecScale = {1.0f / static_cast<float>(inW), 1.0f / static_cast<float>(inH)};
    out.cameraPinholeOffset = {0.0f, 0.0f};
    out.cameraPos = {0.0f, 0.0f, 0.0f};
    out.cameraUp = {0.0f, 1.0f, 0.0f};
    out.cameraRight = {1.0f, 0.0f, 0.0f};
    out.cameraFwd = {0.0f, 0.0f, 1.0f};
    out.cameraNear = kNear;
    out.cameraFar = kFar;
    out.cameraFOV = kFovY;
    out.cameraAspectRatio = aspect;
    out.motionVectorsInvalidValue = sl::INVALID_FLOAT;

    out.depthInverted = reversed ? sl::eTrue : sl::eFalse;
    out.cameraMotionIncluded = sl::eTrue;
    out.motionVectors3D = sl::eFalse;
    out.reset = reset ? sl::eTrue : sl::eFalse;
    out.orthographicProjection = sl::eFalse;
    out.motionVectorsDilated = sl::eFalse;
    out.motionVectorsJittered = sl::eFalse;
    return true;
}

}  // namespace modavd
#endif
