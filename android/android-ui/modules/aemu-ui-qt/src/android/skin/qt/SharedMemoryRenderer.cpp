// Copyright 2025 The Android Open Source Project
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

#include "android/skin/qt/SharedMemoryRenderer.h"

#include <QImage>
#include <limits>

#include "aemu/base/logging/CLog.h"

SharedMemoryRenderer::SharedMemoryRenderer(const std::string& name,
                                           size_t capacity,
                                           ImgFormat format,
                                           QObject* parent)
    : QObject(parent), mSharedMemory(name, capacity), mFormat(format) {}

SharedMemoryRenderer::~SharedMemoryRenderer() = default;

bool SharedMemoryRenderer::initialize() {
    if (const int err = mSharedMemory.create(0600); err != 0) {
        derror("Failed to open shared memory region: %s (%d) of size: %zu",
               mSharedMemory.name().c_str(), err, mSharedMemory.size());
        return false;
    }

    if (!mSharedMemory.isMapped()) {
        derror("Failed to map shared memory region: %s",
               mSharedMemory.name().c_str());
        return false;
    }

    return true;
}

void SharedMemoryRenderer::update(int width, int height) {
    if (!mSharedMemory.isMapped() || width <= 0 || height <= 0) {
        return;
    }

    const uchar* data = static_cast<const uchar*>(mSharedMemory.get());
    QImage image;

    switch (mFormat) {
        case ImgFormat::RGBA8888:
        case ImgFormat::RGB888: {
            // 映射容量按行对齐预留，截图本身逐行紧排。
            const bool rgb = mFormat == ImgFormat::RGB888;
            const int bpp = rgb ? 3 : 4;
            if (width > std::numeric_limits<int>::max() / bpp ||
                static_cast<size_t>(width) * bpp > mSharedMemory.size() / height) {
                derror("Screenshot %dx%d exceeds shared memory layout",
                       width, height);
                return;
            }
            image = QImage(data, width, height, width * bpp,
                           rgb ? QImage::Format_RGB888 : QImage::Format_RGBA8888);
            break;
        }
        case ImgFormat::PNG:
            // loadFromData will read the PNG data from the buffer and decode
            // it.
            if (!image.loadFromData(data, mSharedMemory.size())) {
                derror("Failed to load PNG from shared memory.");
                return;
            }
            break;
        default:
            // Should not happen if constructor logic is correct.
            return;
    }

    if (image.isNull()) {
        derror("Failed to create QImage from shared memory data.");
        return;
    }

    emit frameReady(image);
}
