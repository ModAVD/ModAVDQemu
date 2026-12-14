// Copyright 2026 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#include "android/skin/qt/frame-scaler.h"

#include <libyuv.h>

#include <cstring>

namespace android {
namespace skin {

namespace {
constexpr int kBytesPerPixel = 4;
}  // namespace

// Scales one 8-bit plane. Shrinking: halve each axis that is still at least
// twice the target (a box filter, so each output pixel is the exact average of
// 2 or 4 source pixels), then one bilinear step of less than 2x per axis.
// Enlarging: bilinear.
bool FrameScaler::scalePlane(const uint8_t* src,
                             int srcStride,
                             int srcWidth,
                             int srcHeight,
                             uint8_t* dst,
                             int dstStride,
                             int dstWidth,
                             int dstHeight) {
    if (dstWidth > srcWidth || dstHeight > srcHeight) {
        libyuv::ScalePlane(src, srcStride, srcWidth, srcHeight, dst, dstStride,
                           dstWidth, dstHeight, libyuv::kFilterBilinear);
        return true;
    }
    const uint8_t* cur = src;
    int curStride = srcStride;
    int curWidth = srcWidth;
    int curHeight = srcHeight;
    int which = 0;
    while (curWidth / 2 >= dstWidth || curHeight / 2 >= dstHeight) {
        // An odd size loses its last row or column here: libyuv only does the
        // exact 2:1 average when the ratio is exactly 2.
        const bool halveWidth = curWidth / 2 >= dstWidth;
        const bool halveHeight = curHeight / 2 >= dstHeight;
        const int usedWidth = halveWidth ? curWidth & ~1 : curWidth;
        const int usedHeight = halveHeight ? curHeight & ~1 : curHeight;
        const int nextWidth = halveWidth ? usedWidth / 2 : curWidth;
        const int nextHeight = halveHeight ? usedHeight / 2 : curHeight;
        std::vector<uint8_t>& buf = mScratch[which];
        buf.resize(static_cast<size_t>(nextWidth) * nextHeight);
        libyuv::ScalePlane(cur, curStride, usedWidth, usedHeight, buf.data(),
                           nextWidth, nextWidth, nextHeight,
                           libyuv::kFilterBox);
        cur = buf.data();
        curStride = nextWidth;
        curWidth = nextWidth;
        curHeight = nextHeight;
        which ^= 1;
    }
    if (curWidth == dstWidth && curHeight == dstHeight) {
        for (int y = 0; y < dstHeight; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * dstStride,
                        cur + static_cast<size_t>(y) * curStride, dstWidth);
        }
        return true;
    }
    libyuv::ScalePlane(cur, curStride, curWidth, curHeight, dst, dstStride,
                       dstWidth, dstHeight, libyuv::kFilterBilinear);
    return true;
}

bool FrameScaler::scale(const uint8_t* src,
                        int srcStride,
                        int srcWidth,
                        int srcHeight,
                        uint8_t* dst,
                        int dstStride,
                        int dstWidth,
                        int dstHeight) {
    if (!src || !dst || srcWidth <= 0 || srcHeight <= 0 || dstWidth <= 0 ||
        dstHeight <= 0 || srcStride < srcWidth * kBytesPerPixel ||
        dstStride < dstWidth * kBytesPerPixel) {
        return false;
    }

    if (srcWidth == dstWidth && srcHeight == dstHeight) {
        for (int y = 0; y < dstHeight; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * dstStride,
                        src + static_cast<size_t>(y) * srcStride,
                        static_cast<size_t>(dstWidth) * kBytesPerPixel);
        }
        return true;
    }

    // libyuv's 32-bit scalers blend with 7-bit weights that add up to 127, so
    // they darken every pixel by 1/128 (250 becomes 248). The 8-bit plane
    // scalers do not, so scale the three colour planes one by one.
    const size_t srcPlane = static_cast<size_t>(srcWidth) * srcHeight;
    const size_t dstPlane = static_cast<size_t>(dstWidth) * dstHeight;
    for (int c = 0; c < 3; ++c) {
        mSrcPlanes[c].resize(srcPlane);
        mDstPlanes[c].resize(dstPlane);
    }
    libyuv::SplitARGBPlane(src, srcStride, mSrcPlanes[0].data(), srcWidth,
                           mSrcPlanes[1].data(), srcWidth,
                           mSrcPlanes[2].data(), srcWidth, nullptr, 0,
                           srcWidth, srcHeight);
    for (int c = 0; c < 3; ++c) {
        if (!scalePlane(mSrcPlanes[c].data(), srcWidth, srcWidth, srcHeight,
                        mDstPlanes[c].data(), dstWidth, dstWidth, dstHeight)) {
            return false;
        }
    }
    libyuv::MergeARGBPlane(mDstPlanes[0].data(), dstWidth,
                           mDstPlanes[1].data(), dstWidth,
                           mDstPlanes[2].data(), dstWidth, nullptr, 0, dst,
                           dstStride, dstWidth, dstHeight);
    return true;
}
bool FrameScaler::rgb888ToArgb(const uint8_t* src,
                               int srcStride,
                               uint8_t* dst,
                               int dstStride,
                               int width,
                               int height) {
    if (!src || !dst || width <= 0 || height <= 0 || srcStride < width * 3 ||
        dstStride < width * kBytesPerPixel) {
        return false;
    }
    // libyuv names formats by the order of the bytes in a little-endian word:
    // "RAW" is R, G, B in memory and "ARGB" is B, G, R, A in memory.
    return libyuv::RAWToARGB(src, srcStride, dst, dstStride, width, height) ==
           0;
}

}  // namespace skin
}  // namespace android
