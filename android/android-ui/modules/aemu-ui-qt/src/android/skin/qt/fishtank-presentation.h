// Copyright 2026 jinghero
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#pragma once

#include <QImage>
#include <QRect>
#include <QTimer>
#include <QTransform>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "fishtank-rgb.h"
#include "modavd-native-contacts.h"

namespace fishtank {

// Queue the mapping and ticket together. For old engines, swap the inline
// pixel strings back through the queue to reuse their storage. At most one
// wakeup is needed even when a resize stalls the UI for many frames.
class LatestFrame {
public:
    struct Frame {
        int width = 0;
        int height = 0;
        int rotation = 0;
        uint64_t captured = 0;
        uint64_t stream = 0;
        std::string rgb;
        std::shared_ptr<RgbSlots> mapping;
        int64_t ticket = 0;

        // The mapping is let go of during a pause.
        bool hasPixels() const {
            return mapping || (width > 0 && height > 0 &&
                               rgb.size() == static_cast<size_t>(width) * height * 3);
        }

        // setFrame copies the view before the claim is released. Goldfish
        // packs RGB888 tightly, including odd widths.
        template <class Screen>
        bool install(Screen& screen) const {
            const auto convert = [&](const char* bytes) {
                screen.setFrame(QImage(reinterpret_cast<const uchar*>(bytes), width,
                                       height, 3 * width, QImage::Format_RGB888));
            };
            if (mapping) return mapping->read(width, height, ticket, convert);
            convert(rgb.data());
            return true;
        }
    };

    bool push(int width, int height, int rotation, uint64_t captured,
              std::string* rgb, std::shared_ptr<RgbSlots> mapping) {
        if (width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
            rotation < 0 || rotation > 3 ||
            (!mapping && rgb->size() != static_cast<size_t>(width) * height * 3)) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mMutex);
        mNext.mapping = std::move(mapping);
        if (mNext.mapping) {
            mNext.ticket = RgbSlots::ticketOf(*rgb);
        } else {
            mNext.rgb.swap(*rgb);
        }
        mNext.width = width;
        mNext.height = height;
        mNext.rotation = rotation;
        mNext.captured = captured;
        mNext.stream = mStream;
        return !std::exchange(mPending, true);
    }

    bool take(Frame* out) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mPending) return false;
        std::swap(mNext, *out);
        mPending = false;
        return true;
    }

    void disconnect() {
        std::lock_guard<std::mutex> lock(mMutex);
        ++mStream;
        mPending = false;
        mNext.mapping.reset();
    }

    uint64_t stream() const { return mStream.load(); }

private:
    std::mutex mMutex;
    Frame mNext;
    bool mPending = false;
    std::atomic<uint64_t> mStream{1};
};

inline uint64_t captureTime() {
    // Goldfish reports capture start in Unix microseconds on the same host.
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

// Angles here are counter-clockwise quarter turns from the physical canvas.
// The skin uses the opposite convention. The physical model need not follow
// Android's display rotation, e.g. when an app temporarily forces landscape.
inline int correction(int display, int pixels) {
    return (display + 4 - pixels) % 4;
}

inline QSize turned(QSize size, int turns) {
    return (turns & 1) ? size.transposed() : size;
}

// Paint the already scaled pixels directly. This avoids another full-size
// allocation and a second filter pass for a quarter turn.
inline QTransform toDisplay(QRect target, int turns) {
    const int x = target.x(), y = target.y();
    const int right = x + target.width(), bottom = y + target.height();
    switch (turns) {
        case 1: return QTransform(0, -1, 1, 0, x, bottom);
        case 2: return QTransform(-1, 0, 0, -1, right, bottom);
        case 3: return QTransform(0, 1, -1, 0, right, y);
        default: return QTransform::fromTranslate(x, y);
    }
}

}  // namespace fishtank

class FishtankView {
public:
    // Only the stream thread writes pending. All other state is UI-owned.
    fishtank::LatestFrame pending;
    fishtank::LatestFrame::Frame current;
    QTimer refresh;
    uint64_t revision = 0;
    uint64_t after = 0;
    int attached = -1;
    int display = -1;
    // The display rotation that was confirmed when a pause began. The observer
    // goes on during the pause, so it still holds unless turn() was called.
    int settled = -1;
    int turns = 0;
    bool sampling = false;
    bool paused = false;
    // adb is gone: display is the rotation it had last, and nobody can confirm
    // another one. The picture and the input stay turned by it.
    bool held = false;
    bool fresh = false;
    int failures = 0;
    QRect content;
    ModavdNativeContacts unmapped;
    unsigned mouseButtons = 0;

    bool connected() const {
        return !paused && current.stream == pending.stream();
    }

    void invalidate() {
        ++revision;
        refresh.stop();
        if (!connected()) current.mapping.reset();
        after = 0;
        fresh = false;
        content = {};
        failures = 0;
    }

    void pause(bool on) {
        if (on && fresh) settled = display;
        paused = on;
    }

    // Android has turned its display, or the observer cannot tell.
    void turn(int to) {
        display = to;
        settled = -1;
        held = false;
    }

    // The observer is gone and last is the rotation to go on with. True when
    // the picture has to be placed anew; otherwise nothing changes, and a
    // finger that is down stays down.
    bool hold(int last) {
        const bool placed = display == last && fresh;
        if (!placed) turn(last);
        held = true;
        return !placed;
    }

    // Without an observer the next frame is as good as any: it says how its
    // own pixels are turned, so what is under a finger is always the place on
    // the canvas that the finger is sent to.
    bool holds(uint64_t capture) {
        if (!held || display < 0 || fresh || !capture || !connected()) {
            return false;
        }
        after = capture;
        return true;
    }

    // Whether the first frame after a pause can be shown at once, and the ones
    // that follow it. Otherwise the rotation has to be confirmed again.
    bool resumes(uint64_t capture) {
        if (display < 0 || settled != display || after || !capture ||
            !connected()) {
            return false;
        }
        after = capture;
        return true;
    }

    bool accepts(uint64_t capture) const {
        return display >= 0 && connected() && after && capture >= after;
    }

    // Both timestamps come from the host's wall clock. If it steps back,
    // take a new display sample rather than comparing against a future time.
    bool needsNewClockSample(uint64_t now) const { return after > now; }

    QRect hitArea(QRect pixels, QRect target, int skinDisplay) const {
        // A one-pixel rounding error on each axis is possible at fractional
        // DPI. During a resize or half turn, keep the old picture read-only.
        const auto withinPixel = [](QPoint a, QPoint b) {
            return qAbs(a.x() - b.x()) <= 1 && qAbs(a.y() - b.y()) <= 1;
        };
        if (!fresh || !connected() || display != skinDisplay ||
            !withinPixel(pixels.topLeft(), target.topLeft()) ||
            !withinPixel(pixels.bottomRight(), target.bottomRight())) return {};
        return pixels.intersected(target);
    }

    bool ready() const {
        return connected() && fresh && content.isValid();
    }

    bool contains(QPoint pos) const { return ready() && content.contains(pos); }

    // Contacts that began on the picture can slide over its edges. Keep
    // their identity until release, independently of the other fingers.
    QPointF clipped(QPointF point) const {
        return {qBound(qreal(content.left()), point.x(), qreal(content.right())),
                qBound(qreal(content.top()), point.y(), qreal(content.bottom()))};
    }
};
