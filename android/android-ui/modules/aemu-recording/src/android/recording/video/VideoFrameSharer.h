// Copyright (C) 2018 The Android Open Source Project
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

#include <stddef.h>                            // for size_t
#include <stdint.h>                            // for uint32_t, uint64_t
#include <atomic>                              // for atomic
#include <memory>                              // for unique_ptr
#include <mutex>                               // for mutex
#include <string>                              // for string, basic_string
#include "aemu/base/memory/SharedMemory.h"  // for SharedMemory
#include "android/recording/video/LatestFrameCopier.h"
#include "host-common/opengles.h"                  // for ReadPixelsFunc

namespace android {
namespace recording {
class Producer;

// A class that produces video frames in the YUV-I420 pixel format.
// It has the luma "luminance" plane Y first, then the U chroma plane and last
// the V chroma plane.
//
// The two chroma planes (blue and red projections) are sub-sampled in both the
// horizontal and vertical dimensions by a factor of 2. That is to say, for a
// 2x2 square of pixels, there are 4 Y samples but only 1 U sample and 1 V
// sample.
//
// This format requires 4*8+8+8=48 bits for 4 pixels, so its depth is 12 bits
// per pixel.
//
// The VideoFrameSharer will listen to frame events from the Producer and
// convert the incoming video format to I420 and copy it to the shared memory
// location. It will produce AT MOST "fps" frames per second.
//
// Note, that the existing frame is overwritten in place. To let readers tell
// a complete frame from one that is being written (screen tearing, see
// https://en.wikipedia.org/wiki/Screen_tearing), VideoInfo::frameNumber is a
// seqlock sequence number, see kSeqlockFlag below.
//
// The process on the other side can feed this data to the WebRTC system that
// will take care of the actual encoding and serialization of the video frames.
class VideoFrameSharer {
public:
    // The 24 byte header of the shared memory, the pixels follow it. Its
    // layout and size must not change: readers find the pixels at offset 24.
    struct VideoInfo {
        uint32_t width;
        uint32_t height;
        // Target framerate. In the shared memory bit 31 is kSeqlockFlag, the
        // low 31 bits are the framerate.
        uint32_t fps;
        // Seqlock sequence number, see kSeqlockFlag. Frames are ordered.
        uint32_t frameNumber;
        uint64_t tsUs;  // Timestamp when this frame was received.
    };

    // Set in bit 31 of VideoInfo::fps in the shared memory: this emulator
    // writes frameNumber as a seqlock sequence number. Starts at 0, is
    // incremented before the pixels are written (odd: frame being written,
    // pixels may be torn) and once more after the pixels and tsUs are written
    // (even: complete frame). It advances by 2 per frame and wraps at 2^32
    // (even stays even). A reader copies the pixels only when it sees the same
    // even value before and after the copy. Older emulators do not set the
    // bit: their frameNumber is a plain increasing counter, where an odd value
    // does not mean the frame is being written. In memory mVideo.fps is the
    // plain framerate, only the header in the shared memory has the flag.
    static constexpr uint32_t kSeqlockFlag = 0x80000000u;

    VideoFrameSharer(uint32_t fbWidth,
                     uint32_t fbHeight,
                     const std::string& handle);
    ~VideoFrameSharer();

    bool initialize();
    void start();
    void stop();
    // Stops the copy thread and drops later frames, but leaves the frame
    // callback registered. For emulator exit, before the renderer that the
    // copy reads from is torn down.
    void quiesce();

private:
    static void frameCallbackForwarder(void* opaque);
    void frameAvailable();
    void copyFrame();
    static size_t getPixelBytes(VideoInfo info);

    VideoInfo mVideo = {0};
    std::string mHandle;
    base::SharedMemory mMemory;
    ReadPixelsFunc mReadPixels;
    std::unique_ptr<Producer> mVideoProducer;
    size_t mPixelBufferSize;
    // start() registered the frame callback; stop() only undoes a real start.
    bool mStarted = false;
    // The seqlock needs a single writer. With the synchronous copy (the
    // default) copyFrame() can run on several render threads at once.
    std::mutex mCopyLock;
    // Last sequence number written to VideoInfo::frameNumber, guarded by
    // mCopyLock.
    uint32_t mSeq = 0;
    // Copies the newest frame on the renderer's thread, or on its own thread
    // (ModAVD/ModAVD#254) with ANDROID_EMU_SHM_SYNC_COPY=0. Declared last:
    // it calls copyFrame(), which uses the members above.
    LatestFrameCopier mCopier;
};
}  // namespace recording
}  // namespace android
