// Copyright 2026 qiyinxi
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <chrono>
#include <deque>

#include "android/skin/event.h"

// The events that a window has for the thread that passes them on to the guest
// (the consumer). Not thread safe: the window locks around every call.
//
// A fast mouse sends 1000 moves a second and more, far beyond what the guest
// can show, and each one passed on by itself costs several threads a wake-up in
// the window, the engine and the guest. After paceMoves() the moves of a held
// mouse go out about once per interval, always with the newest position: one
// that comes too soon after the last is held back, and later ones are merged
// into it. The first move after a pause goes out at once. So does every other
// event, in the order of arrival, with a held back move before it.
class SkinEventQueue {
public:
    using Clock = std::chrono::steady_clock;

    // Only for a consumer that sleeps no longer than planNextPoll() says, to
    // the millisecond. Without this call nothing is merged or held back.
    void paceMoves(Clock::duration interval) { mMoveInterval = interval; }

    // Returns whether the consumer has to be woken.
    bool push(const SkinEvent& event) {
        // The consumer polls until there is nothing for it. So it can only be
        // asleep when the queue is empty or has just a held back move.
        const bool empty = mEvents.empty();
        const bool onlyMove = mEvents.size() == 1 && isPaced(mEvents.front());
        if (!empty && replaceQueued(event)) {
            return false;
        }
        mEvents.push_back(event);
        mMerged = false;
        if (empty && mPollPlanned && isPaced(event)) {
            return false;
        }
        return empty || onlyMove;
    }

    // Returns false when there is nothing to pass on for now.
    bool poll(SkinEvent* event, Clock::time_point now) {
        mPollPlanned = false;
        if (mEvents.empty()) {
            return false;
        }
        if (isPaced(mEvents.front())) {
            const bool last = mEvents.size() == 1;
            if (last && now < mNextMove) {
                return false;
            }
            mMovesKeepComing = last && mMerged;
            // A mouse with a rate of about one move per interval is never quite
            // even: do not hold back each move that comes a little early.
            mNextMove = now + (mMovesKeepComing ? mMoveInterval
                                                : mMoveInterval * 3 / 4);
        }
        *event = mEvents.front();
        mEvents.pop_front();
        return true;
    }

    // How long the consumer may sleep after poll() has returned false, unless
    // it is woken: |idle|, or less when a move is due before.
    Clock::duration planNextPoll(Clock::time_point now, Clock::duration idle) {
        // While moves come faster than they go out, the consumer looks for the
        // next one by itself: then none of them has to wake it.
        mPollPlanned =
                !mEvents.empty() || (mMovesKeepComing && now < mNextMove);
        return mPollPlanned ? std::max(mNextMove - now, Clock::duration::zero())
                            : idle;
    }

private:
    // A plain move of one finger, or of the mouse with the left button. Not one
    // of a pinch: its two fingers come as a pair, the first with skip_sync.
    // The window marks almost every move with send_relative_coordinates, that
    // says nothing here; merged moves add up their xrel and yrel.
    bool isPaced(const SkinEvent& event) const {
        const SkinEventMouseData& mouse = event.u.mouse;
        return mMoveInterval > Clock::duration::zero() &&
               event.type == kEventMouseMotion &&
               mouse.button == kMouseButtonLeft && !mouse.skip_sync;
    }

    // Returns whether |event| took the place of a queued one.
    bool replaceQueued(const SkinEvent& event) {
        switch (event.type) {
            // For the following events, only the "last" example of said event
            // matters, so ensure that there is only one of them in the queue at
            // a time. Additionaly the screen changed event processing is very
            // slow, so let's not generate too many of them.
            case kEventScrollBarChanged:
            case kEventZoomedWindowResized:
            case kEventScreenChanged: {
                const auto i = std::find_if(mEvents.begin(), mEvents.end(),
                                            [&event](const SkinEvent& ev) {
                                                return ev.type == event.type;
                                            });
                if (i == mEvents.end()) {
                    return false;
                }
                *i = event;
                return true;
            }

            // Only with the last one, or the move would pass other events.
            case kEventMouseMotion: {
                SkinEvent& last = mEvents.back();
                if (!isPaced(event) || !isPaced(last) ||
                    event.u.mouse.display_id != last.u.mouse.display_id) {
                    return false;
                }
                const int xrel = last.u.mouse.xrel + event.u.mouse.xrel;
                const int yrel = last.u.mouse.yrel + event.u.mouse.yrel;
                last = event;
                last.u.mouse.xrel = xrel;
                last.u.mouse.yrel = yrel;
                mMerged = true;
                return true;
            }

            default:
                return false;
        }
    }

    std::deque<SkinEvent> mEvents;
    Clock::duration mMoveInterval = Clock::duration::zero();
    Clock::time_point mNextMove;    // When a held back move goes out.
    bool mMerged = false;           // The last event stands for several moves.
    bool mMovesKeepComing = false;  // So did the move that went out last.
    bool mPollPlanned = false;      // The consumer comes without being woken.
};
