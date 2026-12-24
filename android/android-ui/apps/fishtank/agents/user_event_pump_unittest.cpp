// Copyright 2026 qiyinxi
// SPDX-License-Identifier: Apache-2.0

// How the window's events get to the message pump: SkinEventQueue, which paces
// the moves of a held mouse, and UserEventSignal, which wakes the pump.

#include "agents/user_event_signal.h"
#include "android/skin/event-queue.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <thread>
#include <vector>

namespace android::fishtank {
namespace {

using namespace std::chrono_literals;
using Time = SkinEventQueue::Clock::time_point;
using Duration = SkinEventQueue::Clock::duration;

constexpr Duration kInterval = 4ms;
constexpr Duration kIdle = 1s;

SkinEvent mouse(SkinEventType type, int x, uint32_t display = 0) {
    SkinEvent event = {};
    event.type = type;
    event.u.mouse.button = kMouseButtonLeft;
    event.u.mouse.x = x;
    event.u.mouse.y = 2 * x;
    event.u.mouse.xrel = 1;
    event.u.mouse.yrel = 2;
    event.u.mouse.display_id = display;
    // As EmulatorQtWindow::handleMouseEvent() does by default.
    event.u.mouse.send_relative_coordinates = true;
    return event;
}

SkinEvent move(int x, uint32_t display = 0) {
    return mouse(kEventMouseMotion, x, display);
}

SkinEvent press(int x) {
    return mouse(kEventMouseButtonDown, x);
}

SkinEvent release(int x) {
    return mouse(kEventMouseButtonUp, x);
}

SkinEvent other(SkinEventType type, uint32_t keycode = 0) {
    SkinEvent event = {};
    event.type = type;
    event.u.key.keycode = keycode;
    return event;
}

// The queue and messagePump() of main.cpp on a clock of their own.
class Pump {
public:
    struct Sent {
        Duration at;
        SkinEvent event;
    };

    explicit Pump(Duration interval = kInterval, Duration cost = 0ms)
        : mCost(cost) {
        mQueue.paceMoves(interval);
        run(0ms);
    }

    // |event| comes from the window at |at|, which never goes back.
    void queue(Duration at, const SkinEvent& event) {
        run(at);
        if (!mQueue.push(event)) {
            return;
        }
        ++wakes;
        mSignaled = true;
        if (mAsleep) {
            mNext = at;
        }
    }

    // Lets the pump do all that it does up to |until|.
    void run(Duration until) {
        while (mNext <= until) {
            const Duration now = mNext;
            if (mAsleep) {
                mAsleep = false;
                mSignaled = false;
                ++rounds;
            }
            SkinEvent event;
            if (mQueue.poll(&event, Time(now + kStart))) {
                sent.push_back({now, event});
                mNext = now + mCost;
                continue;
            }
            const Duration sleep =
                    mQueue.planNextPoll(Time(now + kStart), kIdle);
            mAsleep = true;
            mNext = mSignaled ? now : now + sleep;
        }
    }

    std::vector<int> sentX() const {
        std::vector<int> x;
        for (const Sent& s : sent) {
            x.push_back(s.event.u.mouse.x);
        }
        return x;
    }

    std::vector<SkinEventType> sentTypes() const {
        std::vector<SkinEventType> types;
        for (const Sent& s : sent) {
            types.push_back(s.event.type);
        }
        return types;
    }

    std::vector<Sent> sent;
    int wakes = 0;
    int rounds = 0;

private:
    static constexpr Duration kStart = 1h;

    SkinEventQueue mQueue;
    const Duration mCost;  // of each event that the pump passes on
    Duration mNext = 0ms;
    bool mAsleep = false;
    bool mSignaled = false;
};

TEST(SkinEventQueueTest, DragGoesOutOncePerInterval) {
    Pump pump;
    pump.queue(10ms, press(0));
    // 1000 moves a second.
    for (int i = 1; i <= 100; ++i) {
        pump.queue(10ms + i * 1ms, move(i));
    }
    pump.queue(110ms + 500us, release(100));
    pump.run(200ms);

    ASSERT_GE(pump.sent.size(), 3u);
    EXPECT_EQ(kEventMouseButtonDown, pump.sent.front().event.type);
    EXPECT_EQ(Duration(10ms), pump.sent.front().at);
    // The first move does not wait.
    EXPECT_EQ(1, pump.sent[1].event.u.mouse.x);
    EXPECT_EQ(Duration(11ms), pump.sent[1].at);
    EXPECT_EQ(kEventMouseButtonUp, pump.sent.back().event.type);
    EXPECT_EQ(Duration(110ms + 500us), pump.sent.back().at);

    int xrel = 0;
    int yrel = 0;
    for (size_t i = 1; i + 1 < pump.sent.size(); ++i) {
        const auto& [at, event] = pump.sent[i];
        ASSERT_EQ(kEventMouseMotion, event.type);
        // Always the newest position. Those of the same instant may be late.
        EXPECT_GE(event.u.mouse.x, (at - 10ms) / 1ms - 1);
        EXPECT_EQ(2 * event.u.mouse.x, event.u.mouse.y);
        if (i > 1 && i + 2 < pump.sent.size()) {
            EXPECT_EQ(i == 2 ? kInterval * 3 / 4 : kInterval,
                      at - pump.sent[i - 1].at);
        }
        xrel += event.u.mouse.xrel;
        yrel += event.u.mouse.yrel;
    }
    EXPECT_EQ(100, pump.sent[pump.sent.size() - 2].event.u.mouse.x);
    // The way it went is all there.
    EXPECT_EQ(100, xrel);
    EXPECT_EQ(200, yrel);
    EXPECT_LE(pump.sent.size(), 2u + 27u);
}

TEST(SkinEventQueueTest, SlowMouseNeverWaits) {
    Pump pump;
    pump.queue(10ms, press(0));
    // 250 moves a second, not quite evenly, then 125.
    const Duration jitter[] = {0us, 500us, -400us, 100us, -500us, 300us, 500us};
    for (int i = 1; i <= 50; ++i) {
        const Duration at = i <= 25 ? 10ms + i * 4ms + jitter[i % 7]
                                    : 110ms + (i - 25) * 8ms;
        pump.queue(at, move(i));
        pump.run(at);
        ASSERT_EQ(size_t(i + 1), pump.sent.size());
        EXPECT_EQ(at, pump.sent.back().at);
        EXPECT_EQ(i, pump.sent.back().event.u.mouse.x);
    }
    // Nor does the pump get up for anything else.
    EXPECT_EQ(51, pump.wakes);
    EXPECT_EQ(51, pump.rounds);
}

TEST(SkinEventQueueTest, OneLateMoveDoesNotDelayAllTheNext) {
    Pump pump;
    // 250 moves a second, the fifth of them late.
    for (int i = 1; i <= 20; ++i) {
        const Duration at = 10ms + i * 4ms;
        pump.queue(i == 5 ? at + 3ms : at, move(i));
        pump.run(at + 3ms);
        ASSERT_EQ(size_t(i), pump.sent.size());
        if (i > 7) {
            EXPECT_EQ(at, pump.sent.back().at);
        }
    }
}

TEST(SkinEventQueueTest, LastPositionArrivesWhenTheMouseStops) {
    // Stops at any point of the interval.
    for (Duration step : {125us, 300us, 1000us, 1700us, 3900us}) {
        for (int count = 1; count <= 40; ++count) {
            Pump pump;
            pump.queue(10ms, press(0));
            Duration at = 10ms;
            for (int i = 1; i <= count; ++i) {
                at += step;
                pump.queue(at, move(i));
            }
            pump.run(at + kInterval);
            ASSERT_EQ(count, pump.sent.back().event.u.mouse.x);
            const int rounds = pump.rounds;
            // Then the pump sleeps, and the next move goes out at once.
            pump.run(at + 900ms);
            EXPECT_LE(pump.rounds, rounds + 1);
            pump.queue(at + 900ms, move(1000));
            pump.run(at + 900ms);
            EXPECT_EQ(1000, pump.sent.back().event.u.mouse.x);
        }
    }
}

TEST(SkinEventQueueTest, OtherEventsGoOutAtOnceAndInOrder) {
    // None of them may be merged, held back or pass a held back move.
    for (SkinEventType type :
         {kEventKeyDown, kEventKeyUp, kEventTextInput, kEventMouseButtonDown,
          kEventMouseButtonUp, kEventMouseWheel, kEventTouchBegin,
          kEventTouchUpdate, kEventTouchEnd, kEventPenPress, kEventPenMove,
          kEventPenRelease, kEventKeymapModifierDown, kEventKeymapGuestKeyUp,
          kEventLayoutRotate, kEventScreenChanged, kEventSetScale,
          kEventQuit}) {
        Pump pump;
        pump.queue(10ms, press(0));
        pump.queue(11ms, move(1));
        pump.queue(12ms, move(2));
        pump.queue(13ms, move(3));
        pump.run(13ms);
        EXPECT_EQ(2u, pump.sent.size());
        pump.queue(13ms, other(type));
        pump.run(13ms);
        EXPECT_EQ((std::vector<SkinEventType>{kEventMouseButtonDown,
                                              kEventMouseMotion,
                                              kEventMouseMotion, type}),
                  pump.sentTypes());
        EXPECT_EQ(3, pump.sent[2].event.u.mouse.x);
        // Two in a row both go.
        pump.queue(13ms, other(type));
        pump.run(13ms);
        EXPECT_EQ(5u, pump.sent.size());
    }
}

TEST(SkinEventQueueTest, KeysBetweenMovesKeepTheirPlace) {
    Pump pump;
    pump.queue(10ms, press(0));
    for (int i = 1; i <= 200; ++i) {
        const Duration at = 10ms + i * 500us;
        pump.queue(at, move(i));
        if (i % 7 == 0) {
            pump.queue(at, other(i % 2 ? kEventKeyDown : kEventKeyUp, i));
            pump.run(at);
            // Out at once, with the position from before it.
            const size_t n = pump.sent.size();
            EXPECT_EQ(at, pump.sent[n - 1].at);
            EXPECT_EQ(uint32_t(i), pump.sent[n - 1].event.u.key.keycode);
            EXPECT_EQ(kEventMouseMotion, pump.sent[n - 2].event.type);
            EXPECT_EQ(i, pump.sent[n - 2].event.u.mouse.x);
        }
    }
    pump.queue(110ms, release(200));
    pump.run(110ms);
    EXPECT_EQ(kEventMouseButtonUp, pump.sent.back().event.type);
    EXPECT_EQ(200, pump.sent[pump.sent.size() - 2].event.u.mouse.x);
}

TEST(SkinEventQueueTest, DisplaysAreNotMixedUp) {
    Pump pump;
    pump.queue(10ms, move(1, /*display=*/0));
    pump.queue(11ms, move(2, 0));
    pump.queue(12ms, move(3, 0));
    // Another display's move does not take the place of this one's last.
    pump.queue(12ms, move(50, 6));
    pump.queue(13ms, move(51, 6));
    pump.run(12ms);
    EXPECT_EQ((std::vector<int>{1, 3}), pump.sentX());
    pump.run(30ms);
    EXPECT_EQ((std::vector<int>{1, 3, 51}), pump.sentX());
    EXPECT_EQ(0u, pump.sent[1].event.u.mouse.display_id);
    EXPECT_EQ(6u, pump.sent[2].event.u.mouse.display_id);
}

TEST(SkinEventQueueTest, PinchMovesAreLeftAlone) {
    Pump pump;
    std::vector<int> expected;
    for (int i = 0; i < 20; ++i) {
        // The overlay's two fingers, as in generateTouchEvents().
        SkinEvent first = move(2 * i);
        first.u.mouse.skip_sync = true;
        SkinEvent second = move(2 * i + 1);
        second.u.mouse.button = kMouseButtonSecondaryTouch;
        pump.queue(10ms + i * 1ms, first);
        pump.queue(10ms + i * 1ms, second);
        pump.run(10ms + i * 1ms);
        expected.push_back(2 * i);
        expected.push_back(2 * i + 1);
        EXPECT_EQ(expected, pump.sentX());
    }
}

TEST(SkinEventQueueTest, VeryFastMouseCostsNoMoreThanAFastOne) {
    Pump pump;
    pump.queue(1s, press(0));
    // 8000 moves a second, for a second.
    for (int i = 1; i <= 8000; ++i) {
        pump.queue(1s + i * 125us, move(i));
    }
    pump.queue(2s, release(8000));
    pump.run(2s);
    EXPECT_EQ(8000, pump.sent[pump.sent.size() - 2].event.u.mouse.x);
    EXPECT_GE(pump.sent.size(), 250u);
    EXPECT_LE(pump.sent.size(), 254u);
    // One round for each that goes out, and next to none wakes the pump.
    EXPECT_LE(pump.rounds, 256);
    EXPECT_LE(pump.wakes, 5);
}

TEST(SkinEventQueueTest, SlowPumpCatchesUpWithoutLosingAnything) {
    // Each event keeps the pump busy for longer than an interval.
    Pump pump(kInterval, /*cost=*/25ms);
    pump.queue(10ms, press(0));
    for (int i = 1; i <= 300; ++i) {
        const Duration at = 10ms + i * 1ms;
        pump.queue(at, move(i));
        if (i % 100 == 50) {
            pump.queue(at, other(kEventKeyDown, i));
        }
    }
    pump.queue(310ms, release(300));
    pump.run(900ms);
    const std::vector<SkinEventType> types = pump.sentTypes();
    EXPECT_EQ(3, std::count(types.begin(), types.end(), kEventKeyDown));
    int x = 0;
    for (size_t i = 1; i + 1 < pump.sent.size(); ++i) {
        const SkinEvent& event = pump.sent[i].event;
        if (event.type == kEventKeyDown) {
            EXPECT_EQ(uint32_t(x), event.u.key.keycode);
        } else {
            EXPECT_GT(event.u.mouse.x, x);
            x = event.u.mouse.x;
        }
    }
    EXPECT_EQ(300, x);
    EXPECT_EQ(kEventMouseButtonUp, types.back());
    // What waits is merged, so the pump is never far behind.
    EXPECT_LE(pump.sent.back().at, Duration(310ms + 4 * 25ms));
}

TEST(SkinEventQueueTest, WithoutPacingEachEventGoesOutByItself) {
    Pump pump(/*interval=*/0ms);
    std::vector<int> expected;
    for (int i = 0; i < 20; ++i) {
        pump.queue(10ms + i * 100us, move(i));
        pump.run(10ms + i * 100us);
        expected.push_back(i);
        EXPECT_EQ(expected, pump.sentX());
    }
    EXPECT_EQ(20, pump.rounds);

    SkinEventQueue queue;
    EXPECT_TRUE(queue.push(move(1)));
    EXPECT_FALSE(queue.push(move(2)));
    SkinEvent event;
    ASSERT_TRUE(queue.poll(&event, Time()));
    EXPECT_EQ(1, event.u.mouse.x);
    ASSERT_TRUE(queue.poll(&event, Time()));
    EXPECT_EQ(2, event.u.mouse.x);
    EXPECT_FALSE(queue.poll(&event, Time()));
}

TEST(SkinEventQueueTest, OnlyTheLastScreenChangeCounts) {
    SkinEventQueue queue;
    SkinEvent change = other(kEventScreenChanged);
    change.u.screen.w = 1;
    EXPECT_TRUE(queue.push(change));
    EXPECT_FALSE(queue.push(other(kEventKeyDown, 7)));
    change.u.screen.w = 2;
    EXPECT_FALSE(queue.push(change));
    SkinEvent event;
    ASSERT_TRUE(queue.poll(&event, Time()));
    EXPECT_EQ(kEventScreenChanged, event.type);
    EXPECT_EQ(2, event.u.screen.w);
    ASSERT_TRUE(queue.poll(&event, Time()));
    EXPECT_EQ(kEventKeyDown, event.type);
    EXPECT_FALSE(queue.poll(&event, Time()));
}

TEST(UserEventSignalTest, KeepsASignalForTheNextWait) {
    UserEventSignal signal;
    signal.notify();
    signal.notify();
    EXPECT_TRUE(signal.waitFor(10s));
    EXPECT_FALSE(signal.waitFor(1ms));
    signal.notify();
    EXPECT_TRUE(signal.waitFor(1ms));
    // The rest of a wait that a signal has cut short is over with it.
    signal.notify();
    EXPECT_TRUE(signal.waitFor(20ms));
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(signal.waitFor(60ms));
    EXPECT_GE(std::chrono::steady_clock::now() - start, 40ms);
}

TEST(UserEventSignalTest, WakesTheWaitingThread) {
    UserEventSignal signal;
    // A long wait, and short ones, which work in another way on Windows.
    for (Duration timeout : {Duration(10s), Duration(40ms)}) {
        std::thread waker([&signal] {
            std::this_thread::sleep_for(5ms);
            signal.notify();
        });
        bool woken = false;
        for (Duration waited = 0ms; !woken && waited < 10s; waited += timeout) {
            woken = signal.waitFor(timeout);
        }
        EXPECT_TRUE(woken);
        waker.join();
    }
}

TEST(UserEventSignalTest, ShortTimeoutsEndOnTime) {
    UserEventSignal signal;
    if (!signal.isPrecise()) {
        GTEST_SKIP() << "no precise timer here, so moves are not paced";
    }
    std::vector<Duration> waits;
    for (int i = 0; i < 25; ++i) {
        const auto start = std::chrono::steady_clock::now();
        EXPECT_FALSE(signal.waitFor(kInterval));
        waits.push_back(std::chrono::steady_clock::now() - start);
    }
    // Most of them: this computer may be busy with other things.
    std::sort(waits.begin(), waits.end());
    EXPECT_GE(waits.front(), 3ms);
    EXPECT_LT(waits[waits.size() / 2], 8ms);
}

}  // namespace
}  // namespace android::fishtank
