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
#include "android/skin/qt/guest-screen-image.h"

void GuestScreenImage::setFrame(const QImage& frame) {
    mScaledValid = false;
    if (frame.isNull()) {
        mSource = QImage();
        mScaled = QImage();
        return;
    }
    // RGB888 is the format the screenshot stream uses; convert it with libyuv
    // into a QImage of our own, which also takes the frame out of the shared
    // memory region. Anything else goes through Qt.
    if (frame.format() == QImage::Format_RGB888) {
        if (mSource.size() != frame.size() ||
            mSource.format() != QImage::Format_RGB32 || mSource.isNull()) {
            mSource = QImage(frame.size(), QImage::Format_RGB32);
        }
        if (android::skin::FrameScaler::rgb888ToArgb(
                    frame.constBits(), static_cast<int>(frame.bytesPerLine()),
                    mSource.bits(), static_cast<int>(mSource.bytesPerLine()),
                    frame.width(), frame.height())) {
            return;
        }
    }
    mSource = frame.format() == QImage::Format_RGB32
                      ? frame.copy()
                      : frame.convertToFormat(QImage::Format_RGB32);
}

const QImage& GuestScreenImage::scaledTo(const QSize& pixelSize, qreal dpr) {
    if (mSource.isNull() || pixelSize.isEmpty() || pixelSize == mSource.size()) {
        mSource.setDevicePixelRatio(dpr);
        return mSource;
    }
    mScaled.setDevicePixelRatio(1.0);
    if (mScaledValid && mScaled.size() == pixelSize) {
        mScaled.setDevicePixelRatio(dpr);
        return mScaled;
    }
    if (mScaled.size() != pixelSize || mScaled.format() != QImage::Format_RGB32) {
        mScaled = QImage(pixelSize, QImage::Format_RGB32);
    }
    mScaledValid = mScaler.scale(
            mSource.constBits(), static_cast<int>(mSource.bytesPerLine()),
            mSource.width(), mSource.height(), mScaled.bits(),
            static_cast<int>(mScaled.bytesPerLine()), mScaled.width(),
            mScaled.height());
    if (!mScaledValid) {
        // Cannot happen with a non-empty source and size; show the frame
        // unscaled rather than nothing.
        mSource.setDevicePixelRatio(dpr);
        return mSource;
    }
    mScaled.setDevicePixelRatio(dpr);
    return mScaled;
}
