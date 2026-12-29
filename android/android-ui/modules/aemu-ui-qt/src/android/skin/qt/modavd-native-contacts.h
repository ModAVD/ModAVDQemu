// Copyright 2026 ModAVD contributors. SPDX-License-Identifier: Apache-2.0
#pragma once

#include <QPointF>

#include <algorithm>
#include <array>
#include <optional>

// The pressure to send for a finger, out of |max|. The engine takes 0 for a
// lifted finger, and many touch screens report no pressure at all: a finger
// that is down needs one above 0, and a lifted one has none.
inline int modavdTouchPressure(bool down, double reported, int max) {
    if (!down) return 0;
    if (!(reported > 0)) return max / 2;  // Not reported; as for mapped keys.
    return std::clamp(int(std::min(reported, 1.0) * max), 1, max);
}

// The window must be able to retire native contacts even without a mapping
// profile. Key mapping adds its own admission rules and queues releases while
// the guest is paused, but device identity and contact lifetime are the same.
class ModavdNativeContacts {
public:
    enum class Touch { Down, Move, Up };

    std::optional<int> touch(quintptr device, int id, Touch phase, QPointF position) {
        if (!device) return {};
        auto point = std::find_if(mTouches.begin(), mTouches.end(),
                [=](const Contact& p) { return p.device == device && p.point == id; });
        if (phase == Touch::Down) {
            if (point != mTouches.end()) return {};
            point = std::find_if(mTouches.begin(), mTouches.end(),
                                 [](const Contact& p) { return !p.device; });
            if (point == mTouches.end()) return {};
            *point = {device, id, position};
        } else {
            if (point == mTouches.end()) return {};
            if (phase == Touch::Up) *point = {};
            else point->pos = position;
        }
        return kFirstId + int(point - mTouches.begin());
    }

    bool pen(Touch phase, bool inContact) {
        if (phase == Touch::Move) return mPenDown || !inContact;
        const bool down = phase == Touch::Down;
        if (mPenDown == down) return false;
        mPenDown = down;
        return true;
    }

    bool penDown() const { return mPenDown; }

    template <class Release>
    void cancelTouches(std::optional<quintptr> device, Release release) {
        for (unsigned i = 0; i < mTouches.size(); ++i) {
            auto& point = mTouches[i];
            if (!point.device || (device && point.device != *device)) continue;
            release(kFirstId + i, point.pos);
            point = {};
        }
    }

    int count() const {
        return int(mPenDown) + std::count_if(mTouches.begin(), mTouches.end(),
                                            [](const Contact& p) { return p.device != 0; });
    }

private:
    // Mouse uses 0 and 1. Host point ids can overlap across devices.
    static constexpr int kFirstId = 16;
    struct Contact {
        quintptr device = 0;
        int point = 0;
        QPointF pos;
    };
    std::array<Contact, 10> mTouches{};
    bool mPenDown = false;
};
