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

#include <QImage>
#include <QSize>

#include "android/skin/qt/frame-scaler.h"

// The newest guest screen frame, for the windows that get their picture over
// gRPC (fishtank). It keeps the full-resolution frame and a copy scaled to the
// size the window is painted at, so that painting a window smaller or larger
// than the guest screen goes through android::skin::FrameScaler instead of
// QPainter's nearest-neighbour scaling. Used on the UI thread only.
class GuestScreenImage {
public:
    // Takes a copy of `frame` (any QImage format); the pixels may live in
    // memory that is overwritten by the next frame.
    void setFrame(const QImage& frame);

    bool isNull() const { return mSource.isNull(); }
    QSize frameSize() const { return mSource.size(); }

    // The frame for a window that is `pixelSize` device pixels large. The
    // result is cached until the next frame or the next different size, and
    // is the unscaled frame itself when the size matches. Its devicePixelRatio
    // is set to `dpr`, so `QPainter::drawImage(topLeft, image)` paints it
    // pixel for pixel on a screen with that ratio.
    const QImage& scaledTo(const QSize& pixelSize, qreal dpr);

private:
    QImage mSource;  // Format_RGB32, full resolution
    QImage mScaled;
    bool mScaledValid = false;
    android::skin::FrameScaler mScaler;
};
