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
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace android {

// Scrolls Android with one finger as the mouse wheel or a touchpad asks for it;
// the guest has no wheel of its own (ModAVD#862).
//
//  - A turn scrolls the same distance wherever the pointer is and whichever way
//    it goes. A finger that comes to the edge of the picture is put down again
//    at the pointer.
//  - As long as the wheel turns, the finger stays down and follows evenly. It
//    rests before it is lifted, or Android would let the page fly on.
//  - Android ignores the first few pixels of a drag, so every drag begins with
//    those pixels.
//  - A drag that is shorter than that is a click. On a busy computer an app may
//    notice the finger late, and where it is by then. So the finger only comes
//    down for a way that is well above it.
//
// Lengths are in window pixels, times in milliseconds. Downwards is positive.
class WheelFinger {
public:
    enum class Do { Down, Move, Up };
    struct Event {
        Do what;
        double y;
        bool operator==(const Event& other) const {
            return what == other.what && y == other.y;
        }
    };
    using Events = std::vector<Event>;

    // step() wants to be called about this often while the finger is in use.
    static constexpr int kStepMs = 8;

    // The picture's upper and lower edge, and the pixels that Android ignores.
    // It has to stay the same as long as the finger is in use.
    struct Screen {
        double top;
        double bottom;
        double slop;
    };

    // The wheel asks to move the page by |distance|; the pointer is at |y|.
    void turn(double distance, double y, const Screen& screen, double now) {
        if (distance == 0 || screen.bottom - screen.top < 20 * screen.slop) {
            return;
        }
        mPointer = y;
        mTurnedAt = now;
        if (!mInUse) {
            mInUse = true;
            mScreen = screen;
            mLast = now - kStepMs;
        }
        // Turned back: at once, not after the rest of the way. Touchpads tremble
        // a little, that is something else.
        const bool back = mLeft * distance < 0 && std::abs(distance) > screen.slop;
        mLeft = back ? distance : mLeft + distance;
        mHalted = false;
    }

    // What the finger does now.
    Events step(double now) {
        Events events;
        if (!mInUse || (mFresh && now - mDownAt < stillMs())) {
            return events;
        }
        if (!mDown) {
            if (std::abs(mLeft) >= kWorth * mScreen.slop) {
                putDown(events, now);
            } else if (now - mTurnedAt >= kForgetMs) {
                return lift(now);  // Too little to be anything but a click.
            }
            return events;
        }
        const double height = mScreen.bottom - mScreen.top;
        const double passed = std::max(0.0, now - mLast);
        mLast = now;
        if (mFresh && !mHalted && std::abs(mLeft) < kWorth * mScreen.slop) {
            // Turned back in the meantime: still not a click.
            mLeft = std::copysign(kWorth * mScreen.slop, mLeft);
        }
        const double way = mLeft == 0 ? mWay : std::copysign(1.0, mLeft);
        const double margin = height * kMargin;
        const double end = way > 0 ? mScreen.bottom - margin : mScreen.top + margin;
        const double edge = way > 0 ? mScreen.bottom : mScreen.top;
        const double room = std::max(0.0, (end - mY) * way);
        double most = (edge - mY) * way - 1 - littleMove();
        if (most < 0.01) {
            most = 0;  // It is there, up to rounding.
        }
        const double worth = kWorth * mScreen.slop;
        if (!mFresh && (mLeft == 0 || (most == 0 && std::abs(mLeft) < worth))) {
            if (now - mMovedAt < kRestMs) {
                return events;
            }
            if (!looksLikeAClick()) {
                // A rest that is not worth another finger waits for more.
                const double left = mLeft;
                events = lift(now);
                mInUse = left != 0;
                mLeft = left;
                return events;
            }
            halt(now);
            return events;
        }
        // Most of the way at once, the rest ever slower, but not for ever.
        const double follow =
                mShort && now - mDownAt < kVeryLateMs ? 2 * kFollowMs : kFollowMs;
        double go = std::max(std::abs(mLeft) * -std::expm1(-passed / follow),
                             height * passed / kSlowestMs);
        if (mHalted || go > std::abs(mLeft) - height / 10000) {
            go = std::abs(mLeft);
        }
        double after = std::abs(mLeft) - go;
        if (mFresh) {
            go += mScreen.slop;
        }
        if (!mHalted && now - mDownAt < kVeryLateMs) {
            // Not all the way to the edge yet, for the same reason as mShort.
            const double free = std::max(0.0, room - 2 * mScreen.slop);
            if (free == 0) {
                return events;
            }
            after += std::max(0.0, go - free);
            go = std::min(go, free);
        }
        mFresh = false;
        mWay = way;
        mMovedAt = now;
        if (go > room && go - room + after >= worth) {
            mLeft = way * (go - room + after);
            if (room > 0) {
                mY += way * room;
                events.push_back({Do::Move, mY});
            }
            events.push_back({Do::Up, mY});
            putDown(events, now);
            return events;
        }
        // The last bit may go into the margin.
        after += std::max(0.0, go - most);
        mLeft = way * after;
        mY += way * std::min(go, most);
        mFarthest = std::max(mFarthest, std::abs(mY - mDownY));
        events.push_back({Do::Move, mY});
        return events;
    }

    // The finger is wanted for a click: it goes no further. Returns how long it
    // has to rest before lift(), with step() going on meanwhile. Lifted while it
    // moves, Android would let the page fly on and take the click for stopping it;
    // lifted before it has really moved, it would be a click itself.
    double halt(double now) {
        mLeft = 0;
        mHalted = true;
        if (mDown && looksLikeAClick()) {
            mFresh = true;
            mLeft = std::copysign(mScreen.slop, middle() - mY);
            return stillMs() + kStepMs + kStoppedMs;
        }
        return mDown ? std::max(0.0, kStoppedMs - (now - mMovedAt)) : 0;
    }

    // The finger goes, and at once.
    Events lift(double now) {
        Events events;
        if (mDown) {
            if (looksLikeAClick()) {
                // Without halt(). Better a little too far than a click.
                mY += std::copysign(2 * mScreen.slop, middle() - mY);
                events.push_back({Do::Move, mY});
            } else if (now - mMovedAt >= kLooksBackMs) {
                // Chrome goes by the speed before the finger stopped, unless it
                // moves once more after that.
                mY += std::copysign(littleMove(), mWay);
                events.push_back({Do::Move, mY});
            }
            events.push_back({Do::Up, mY});
        }
        mDown = mFresh = mInUse = mHalted = false;
        mLeft = 0;
        return events;
    }

    bool inUse() const { return mInUse; }

private:
    double middle() const { return (mScreen.top + mScreen.bottom) / 2; }
    bool looksLikeAClick() const { return mFarthest < 1.5 * mScreen.slop; }
    double stillMs() const { return mShort ? kLateMs : kStillMs; }
    double littleMove() const { return std::max(1.0, mScreen.slop / 8); }

    // Where the pointer is, with room for a good part of the picture in this
    // direction.
    void putDown(Events& events, double now) {
        const double height = mScreen.bottom - mScreen.top;
        const double margin = height * kMargin;
        const double room = height * kRoom;
        mY = mLeft > 0 ? std::clamp(mPointer, mScreen.top + 2 * margin,
                                    mScreen.bottom - margin - room)
                       : std::clamp(mPointer, mScreen.top + margin + room,
                                    mScreen.bottom - 2 * margin);
        // An app that notices the finger late misses what it did until then. Of a
        // short way too little would be left for a drag, so that begins slowly.
        mShort = std::abs(mLeft) < 2.5 * kWorth * mScreen.slop;
        mDown = mFresh = true;
        mLast = mDownAt = now;
        mDownY = mY;
        mFarthest = 0;
        events.push_back({Do::Down, mY});
    }

    // The way that is worth a finger, as a multiple of what Android ignores.
    static constexpr double kWorth = 3;
    // The finger lies still that long before it moves. Android takes a move that
    // comes together with it for the place it was put down at.
    static constexpr double kStillMs = 15;
    // How late a busy computer lets an app notice it, mostly and at worst.
    static constexpr double kLateMs = 39;
    static constexpr double kVeryLateMs = 110;
    // How closely the page follows the wheel: after this time a third of the
    // way is left.
    static constexpr double kFollowMs = 45;
    // The slowest the finger goes: the height of the picture in this time.
    static constexpr double kSlowestMs = 3000;
    // Without a move for this time a finger has stopped for Android; and the
    // same with some more for the way there.
    static constexpr double kLooksBackMs = 40;
    static constexpr double kStoppedMs = 48;
    // How long the finger waits for the wheel to turn on.
    static constexpr double kRestMs = 120;
    // And how long a way that is not worth a finger waits for more. Some wheels
    // turn in small steps, and slowly.
    static constexpr double kForgetMs = 1000;
    // Kept free at the edges, where a finger means something to Android itself,
    // and the least room a new drag gets; both as part of the height.
    static constexpr double kMargin = 0.05;
    static constexpr double kRoom = 0.35;

    Screen mScreen = {};
    double mPointer = 0;
    double mLeft = 0;  // The way still to go.
    double mY = 0;
    double mDownY = 0;
    double mFarthest = 0;  // From there.
    double mWay = 1;  // The direction it went last.
    double mLast = 0;
    double mDownAt = 0;
    double mMovedAt = 0;
    double mTurnedAt = 0;
    bool mInUse = false;
    bool mDown = false;
    bool mFresh = false;  // Down, but not moved yet.
    bool mHalted = false;
    bool mShort = false;
};

}  // namespace android
