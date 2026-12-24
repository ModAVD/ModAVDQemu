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
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace android {
namespace skin {

// Scales a 32-bit image (bytes B, G, R, A in memory, which is
// QImage::Format_RGB32 / libyuv "ARGB") to another size.
//
// Fishtank draws the guest screen on the CPU, so the way the picture is
// shrunk decides how sharp a small window looks. Qt's QPainter scales with
// nearest neighbour unless SmoothPixmapTransform is set, which drops most of
// the source pixels: thin lines and small text turn ragged and faint, and
// the smaller the window the worse it gets.
//
//  - Shrinking: halve each axis with a box filter (every output pixel is the
//    exact average of 2 or 4 source pixels) while the next halving still fits
//    the target, then finish with one bilinear step of less than 2x on each
//    axis. This is what a GPU does with mipmaps plus a linear filter, so at
//    every size every source pixel contributes to the output.
//  - Anything else (enlarging, or enlarging one side): bilinear.
//  - Same size: a plain copy.
//
// The filters are those of libyuv's 8-bit plane scalers. libyuv's 32-bit (ARGB)
// scalers blend with 7-bit weights that add up to 127, so they darken every pixel
// by 1/128 (250 becomes 248); the plane scalers do not. With AVX2 the pixels stay
// as they are for that; otherwise, and for a few exact ratios, the three colour
// planes are scaled one by one. The result is the same byte for byte.
// The alpha byte of the result is always 255.
//
// The object keeps its scratch buffers between calls so that a window that
// repaints every frame does not allocate every frame. Not thread safe.
//
// Large pictures are scaled in bands, on the calling thread and a few threads
// that belong to the object. The bands do not show: the result is the same byte
// for byte, whatever the number of threads.
class FrameScaler {
public:
    // `helpers` is the number of threads that may help the calling one, by
    // default as many as suit this computer. They end with the object.
    explicit FrameScaler(int helpers = -1);
    ~FrameScaler();

    // Returns false when a size is not positive or a stride is too small.
    bool scale(const uint8_t* src,
               int srcStride,
               int srcWidth,
               int srcHeight,
               uint8_t* dst,
               int dstStride,
               int dstWidth,
               int dstHeight);

    // Converts packed R, G, B bytes (QImage::Format_RGB888) to the 32-bit
    // layout above, with alpha 255.
    static bool rgb888ToArgb(const uint8_t* src,
                             int srcStride,
                             uint8_t* dst,
                             int dstStride,
                             int width,
                             int height);

private:
    class Workers;
    std::unique_ptr<Workers> mWorkers;
};

}  // namespace skin
}  // namespace android
