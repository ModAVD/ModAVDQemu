// Copyright 2026 qiyinxi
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
#include "android/lean-window-frame.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace android {
namespace lean_window {

namespace {

// A point of the buttons: the maximize / restore button or another one.
Hit buttonAt(const Layout& l, int x) {
    return x >= l.maxButtonLeft && x < l.maxButtonRight ? Hit::MaxButton
                                                        : Hit::Client;
}

}  // namespace

Hit hitTest(const Layout& l, int x, int y) {
    if (x < 0 || y < 0 || x >= l.width || y >= l.height) {
        return Hit::Nowhere;
    }
    const bool left = x < l.border;
    const bool right = x >= l.width - l.border;
    const bool top = y < l.topBorder;
    const bool bottom = y >= l.height - l.border;
    const bool nearLeft = x < l.corner;
    const bool nearRight = x >= l.width - l.corner;
    const bool nearTop = y < l.corner;
    const bool nearBottom = y >= l.height - l.corner;

    if (bottom) {
        return nearLeft ? Hit::BottomLeft
                        : (nearRight ? Hit::BottomRight : Hit::Bottom);
    }
    if (top) {
        if (nearLeft) {
            return Hit::TopLeft;
        }
        if (nearRight) {
            return Hit::TopRight;
        }
        // The buttons reach up to the top edge.
        return x >= l.buttonsLeft ? buttonAt(l, x) : Hit::Top;
    }
    if (left) {
        return nearTop ? Hit::TopLeft
                       : (nearBottom ? Hit::BottomLeft : Hit::Left);
    }
    if (right) {
        return nearTop ? Hit::TopRight
                       : (nearBottom ? Hit::BottomRight : Hit::Right);
    }
    if (y < l.titleHeight) {
        if (x >= l.buttonsLeft) {
            return buttonAt(l, x);
        }
        const Rect& tabs = l.appTabs;
        return x >= tabs.left && x < tabs.right &&
                       y >= tabs.top && y < tabs.bottom
                       ? Hit::Client
                       : Hit::Caption;
    }
    return Hit::Client;
}

MaxButtonFace maxButtonFace(bool maximized) {
    return maximized ? MaxButtonFace::Restore : MaxButtonFace::Maximize;
}

unsigned maxButtonCommand(bool maximized) {
    // SC_RESTORE and SC_MAXIMIZE.
    return maximized ? 0xF120u : 0xF030u;
}

void MaxButtonTracker::move(Hit hit) {
    hot = hit == Hit::MaxButton;
    if (!hot) {
        down = false;
    }
}

void MaxButtonTracker::press(Hit hit) {
    hot = hit == Hit::MaxButton;
    down = hot;
}

bool MaxButtonTracker::release(Hit hit) {
    const bool clicked = down && hit == Hit::MaxButton;
    hot = hit == Hit::MaxButton;
    down = false;
    return clicked;
}

void MaxButtonTracker::leave() {
    hot = false;
    down = false;
}

bool needsLeaveNotice(const MaxButtonTracker& tracker) {
    return tracker.hot || tracker.down;
}

bool isResize(Hit hit) {
    return static_cast<int>(hit) >= static_cast<int>(Hit::Left) &&
           static_cast<int>(hit) <= static_cast<int>(Hit::BottomRight);
}

Hit sizingEdge(unsigned wparam) {
    // WMSZ_LEFT (1) ... WMSZ_BOTTOMRIGHT (8) are in the order of HTLEFT (10)
    // ... HTBOTTOMRIGHT (17).
    return wparam >= 1 && wparam <= 8 ? static_cast<Hit>(wparam + 9)
                                      : Hit::Nowhere;
}

Rect sizingRect(const Rect& proposed,
                Hit edge,
                int titleHeight,
                double aspect,
                int minGuestWidth,
                int minGuestHeight) {
    if (!isResize(edge) || aspect <= 0) {
        return proposed;
    }
    const bool left = edge == Hit::Left || edge == Hit::TopLeft ||
                      edge == Hit::BottomLeft;
    const bool right = edge == Hit::Right || edge == Hit::TopRight ||
                       edge == Hit::BottomRight;
    const bool top =
            edge == Hit::Top || edge == Hit::TopLeft || edge == Hit::TopRight;
    const bool bottom = edge == Hit::Bottom || edge == Hit::BottomLeft ||
                        edge == Hit::BottomRight;

    // The guest height each dragged edge asks for; the larger one wins, so a
    // corner follows the cursor along whichever edge it moved further.
    double height = 0;
    if (left || right) {
        height = proposed.width() / aspect;
    }
    if (top || bottom) {
        height = std::max(height,
                          static_cast<double>(proposed.height() - titleHeight));
    }
    height = std::max({height, static_cast<double>(minGuestHeight),
                       minGuestWidth / aspect, 1.0});
    const int guestHeight = static_cast<int>(std::lround(height));
    const int guestWidth = std::max(
            1, static_cast<int>(std::lround(guestHeight * aspect)));

    Rect r = proposed;
    if (left) {
        r.left = proposed.right - guestWidth;
    } else {
        r.right = proposed.left + guestWidth;
    }
    if (top) {
        r.top = proposed.bottom - guestHeight - titleHeight;
    } else {
        r.bottom = proposed.top + titleHeight + guestHeight;
    }
    return r;
}

Rect visiblePart(const Rect& window, const Rect& work) {
    const Rect r = {std::max(window.left, work.left),
                    std::max(window.top, work.top),
                    std::min(window.right, work.right),
                    std::min(window.bottom, work.bottom)};
    return r.width() > 0 && r.height() > 0 ? r : window;
}

Size fitInto(const Size& guest, const Size& chrome, const Rect& work) {
    const long long gw = std::max(1, guest.width);
    const long long gh = std::max(1, guest.height);
    const long long roomW = std::max(1, work.width() - chrome.width);
    const long long roomH = std::max(1, work.height() - chrome.height);
    if (gw <= roomW && gh <= roomH) {
        return {static_cast<int>(gw), static_cast<int>(gh)};
    }
    // The tighter of the two sides sets the scale: roomW / gw against
    // roomH / gh, cross-multiplied.
    long long w = 0;
    long long h = 0;
    if (roomW * gh <= roomH * gw) {
        w = roomW;
        h = gh * roomW / gw;
    } else {
        h = roomH;
        w = gw * roomH / gh;
    }
    return {static_cast<int>(std::max(1LL, w)),
            static_cast<int>(std::max(1LL, h))};
}

Rect placeKeepingCenter(const Rect& before, int width, int height,
                        const Rect& work) {
    // Half the difference, rounded down also when the window grows.
    const auto start = [](int from, int oldLength, int newLength) {
        const int diff = oldLength - newLength;
        return from + (diff >= 0 ? diff / 2 : -((-diff + 1) / 2));
    };
    int left = start(before.left, before.width(), width);
    int top = start(before.top, before.height(), height);
    // Inside the work area; when it does not fit, its top-left is.
    left = std::max(std::min(left, work.right - width), work.left);
    top = std::max(std::min(top, work.bottom - height), work.top);
    return {left, top, left + width, top + height};
}

double scaleToFit(const Size& original, const Size& target, double dpr,
                  bool allowBelowMinimum) {
    if (original.width <= 0 || original.height <= 0 || target.width <= 0 ||
        target.height <= 0 || dpr <= 0.0) {
        return 0.2;
    }
    const double minScale = allowBelowMinimum ? 0.0 : 0.2;
    const double maxW = dpr > 1.0 ? std::floor(target.width * dpr)
                                  : static_cast<double>(target.width);
    const double maxH = dpr > 1.0 ? std::floor(target.height * dpr)
                                  : static_cast<double>(target.height);
    double scale = std::min(maxW / original.width, maxH / original.height);
    if (scale <= minScale) {
        return minScale;
    }
    const auto fits = [&](double s) {
        double w = std::ceil(original.width * s);
        double h = std::ceil(original.height * s);
        if (dpr > 1.0) {
            w = std::ceil(w / dpr);
            h = std::ceil(h / dpr);
        }
        return static_cast<int>(w) <= target.width &&
               static_cast<int>(h) <= target.height;
    };
    for (int i = 0; i < 4 && scale > minScale && !fits(scale); ++i) {
        scale = std::nextafter(scale, 0.0);
    }
    return std::max(minScale, scale);
}

void RotationMemory::beginTurn(const Rect& currentFrame,
                               const Size& currentGuest,
                               bool wide) {
    constexpr int kTolerance = 2;
    const auto close = [](int a, int b) {
        return std::abs(a - b) <= kTolerance;
    };
    const bool sameAsPlaced = hasPlaced && placedWide == wide;
    const bool sameSize =
            sameAsPlaced && close(currentFrame.width(), placedFrame.width()) &&
            close(currentFrame.height(), placedFrame.height());
    const bool samePos = sameSize && close(currentFrame.left, placedFrame.left) &&
                         close(currentFrame.top, placedFrame.top);
    if (hasSaved && savedWide == !wide && sameSize) {
        restoreSize = true;
        restoreGuest = savedGuest;
        restorePosition = samePos;
        restoreFrame = samePos ? savedFrame : Rect{0, 0, 0, 0};
    } else {
        restoreSize = false;
        restoreGuest = {0, 0};
        restorePosition = false;
        restoreFrame = {0, 0, 0, 0};
    }
    pendingWide = wide;
    pendingFrame = currentFrame;
    pendingGuest = currentGuest;
}

Size RotationMemory::targetGuest(bool targetWide,
                                 const Size& guest,
                                 const Size& around,
                                 const Rect& work) const {
    const Size desired = (restoreSize && hasSaved && savedWide == targetWide)
                                 ? restoreGuest
                                 : guest;
    return fitInto(desired, around, work);
}

Rect RotationMemory::targetFrame(bool targetWide,
                                 const Rect& before,
                                 int frameWidth,
                                 int frameHeight,
                                 const Rect& work) const {
    const Rect anchor =
            (restorePosition && hasSaved && savedWide == targetWide)
                    ? restoreFrame
                    : before;
    return placeKeepingCenter(anchor, frameWidth, frameHeight, work);
}

void RotationMemory::finishTurn(const Rect& finalFrame, bool wide) {
    hasPlaced = true;
    placedWide = wide;
    placedFrame = finalFrame;

    hasSaved = true;
    savedWide = pendingWide;
    savedFrame = pendingFrame;
    savedGuest = pendingGuest;

    restoreSize = false;
    restorePosition = false;
}

void RotationMemory::clear() {
    *this = RotationMemory();
}

Point normalPositionFromWorkspace(Point workspacePos,
                                  const Rect& monitor,
                                  const Rect& work) {
    return {workspacePos.x + (work.left - monitor.left),
            workspacePos.y + (work.top - monitor.top)};
}

}  // namespace lean_window
}  // namespace android
