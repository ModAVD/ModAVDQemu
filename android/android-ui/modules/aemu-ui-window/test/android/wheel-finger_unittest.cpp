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
#include "android/wheel-finger.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

using android::WheelFinger;
using Do = WheelFinger::Do;

namespace {

constexpr double kSlop = 18;
// The last little move before the finger is lifted.
constexpr double kNear = 2.5;
constexpr WheelFinger::Screen kScreen = {50, 770, kSlop};

// An app that follows the finger as Android's do: not for the first pixels of a
// drag, with a click if there were no more than those, and on by itself if the
// finger was moving when it was lifted. On a busy computer it notices the finger
// |late| ms after it came down, and where it is by then.
struct Page {
    WheelFinger finger;
    WheelFinger::Screen screen = kScreen;
    double now = 1000;
    double late = 0;
    double scrolled = 0;
    double y = 0;
    double ignored = 0;
    double lastMove = 0;
    double downAt = 0;
    double from = 0;
    double farthest = 0;
    bool stopped = false;  // Before the last move.
    double fastest = 0;    // In one step.
    bool down = false;
    int drags = 0;
    int moves = 0;  // Of the last one.
    int lost = 0;
    int clicks = 0;
    int flights = 0;
    std::vector<double> starts;

    void take(const WheelFinger::Events& events) {
        double moved = 0;
        for (const auto& event : events) {
            EXPECT_GE(event.y, screen.top);
            EXPECT_LE(event.y, screen.bottom);
            switch (event.what) {
                case Do::Down:
                    EXPECT_FALSE(down);
                    down = true;
                    y = from = event.y;
                    downAt = now;
                    ignored = farthest = 0;
                    moves = 0;
                    ++drags;
                    starts.push_back(y);
                    break;
                case Do::Move: {
                    EXPECT_TRUE(down);
                    // Android would lose this one. Only lift() without halt().
                    lost += now <= downAt;
                    stopped = now - lastMove >= 40;
                    lastMove = now;
                    ++moves;
                    double by = event.y - y;
                    y = event.y;
                    if (now - downAt < late) {
                        from = y;
                        break;
                    }
                    farthest = std::max(farthest, std::abs(y - from));
                    const double eaten = std::copysign(
                            std::min(std::abs(by), screen.slop - ignored), by);
                    ignored += std::abs(eaten);
                    scrolled += by - eaten;
                    moved += by - eaten;
                    break;
                }
                case Do::Up:
                    EXPECT_TRUE(down);
                    down = false;
                    clicks += farthest <= screen.slop && moves > 0;
                    flights += !stopped;
                    break;
            }
        }
        fastest = std::max(fastest, std::abs(moved));
    }
    void turn(double distance, double at = 400) {
        finger.turn(distance, at, screen, now);
        take(finger.step(now));
    }
    void run(double ms, double every = 8) {
        for (const double end = now + ms; now < end;) {
            now += every;
            take(finger.step(now));
        }
    }
    void finish() {
        run(3000);
        EXPECT_FALSE(finger.inUse());
        EXPECT_FALSE(down);
        EXPECT_EQ(lost, 0);
    }
};

TEST(WheelFinger, OneClickScrollsItsDistanceEverywhereAndBothWays) {
    for (double way : {-1.0, 1.0}) {
        for (double at = 50; at <= 770; at += 40) {
            Page page;
            page.turn(way * 144, at);
            EXPECT_TRUE(page.down);
            page.finish();
            EXPECT_NEAR(page.scrolled, way * 144, kNear) << at;
            EXPECT_EQ(page.drags, 1) << at;
            EXPECT_EQ(page.clicks + page.flights, 0) << at;
        }
    }
}

TEST(WheelFinger, StartsAtThePointerIfThereIsRoom) {
    for (double way : {-1.0, 1.0}) {
        Page page;
        page.turn(way * 100, 410);
        EXPECT_DOUBLE_EQ(page.starts.at(0), 410);
    }
    Page low;
    low.turn(-100, 769);  // Not from the edge itself, that is Android's.
    EXPECT_LT(low.starts.at(0), 710);
    EXPECT_GT(low.starts.at(0), 690);
}

TEST(WheelFinger, GoesToThePointerWhenItIsPutDownAgain) {
    Page page;
    for (int i = 0; i < 12; ++i) {
        page.turn(-144, i < 3 ? 650 : 450);
        page.run(48);
    }
    ASSERT_GT(page.starts.size(), 2u);
    EXPECT_DOUBLE_EQ(page.starts.front(), 650);
    EXPECT_DOUBLE_EQ(page.starts.back(), 450);
}

TEST(WheelFinger, KeepsTheFingerDownWhileTheWheelTurns) {
    Page page;
    for (int i = 0; i < 3; ++i) {
        page.turn(-90, 700);
        page.run(90);
    }
    EXPECT_EQ(page.drags, 1);
    page.finish();
    EXPECT_NEAR(page.scrolled, -270, kNear);
    EXPECT_EQ(page.flights, 0);
}

TEST(WheelFinger, FollowsSoonAndEvenly) {
    Page page;
    page.turn(-144);
    page.run(48);
    EXPECT_LT(page.scrolled, -144 * 0.5);
    page.run(200);
    EXPECT_NEAR(page.scrolled, -144, 1);
    EXPECT_LT(page.fastest, 144 * 0.33);
}

TEST(WheelFinger, LongWaysTakeSeveralDragsAndLoseNothing) {
    for (double way : {-1.0, 1.0}) {
        Page page;
        for (int i = 0; i < 15; ++i) {
            page.turn(way * 144);
            page.run(24);
        }
        page.finish();
        EXPECT_NEAR(page.scrolled, way * 144 * 15, kNear);
        EXPECT_GT(page.drags, 3);
        EXPECT_LT(page.drags, 10);
        EXPECT_EQ(page.clicks, 0);
    }
}

TEST(WheelFinger, TouchpadsScrollByTheSameMeasure) {
    Page page;
    for (int i = 0; i < 60; ++i) {
        page.turn(-7.2);
        page.run(8);
    }
    page.finish();
    EXPECT_NEAR(page.scrolled, -7.2 * 60, kNear);
    EXPECT_LE(page.drags, 2);
}

TEST(WheelFinger, TooLittleForADragIsNothingAtAll) {
    Page page;
    for (int i = 0; i < 5; ++i) {
        page.turn(-10);
        page.run(16);
    }
    page.finish();
    EXPECT_EQ(page.drags, 0);
    EXPECT_EQ(page.scrolled, 0);
}

// The finger itself does not click what is under the pointer, neither if the app
// notices it late, up to three frames, nor hardly ever if it is far later still.
TEST(WheelFinger, DoesNotClickIfTheAppIsLate) {
    int clicks = 0, drags = 0;
    std::mt19937 random(11);
    for (int round = 0; round < 6000; ++round) {
        Page page;
        page.late = random() % 101;
        const double size = random() % 3 ? 144 : 1 + random() % 200;
        const double way = random() % 2 ? 1 : -1;
        const double at = 50 + random() % 720;
        double from = way;
        for (int i = 1 + random() % 8; i > 0; --i) {
            const double to = random() % 9 ? way : -way;
            page.run(to == from ? random() % 200 : 100, 8 + random() % 3);
            page.turn(to * size, at);
            from = to;
        }
        page.finish();
        drags += page.drags;
        clicks += page.clicks;
        if (page.late <= 50) {
            ASSERT_EQ(page.clicks, 0) << round;
        }
    }
    EXPECT_LT(clicks, drags / 500);
}

TEST(WheelFinger, TurnsBackAtOnce) {
    Page page;
    for (int i = 0; i < 4; ++i) {
        page.turn(-144);
    }
    page.run(40);
    const double before = page.scrolled;
    page.turn(144);
    page.run(16);
    EXPECT_GT(page.scrolled, before);
    page.finish();
    EXPECT_NEAR(page.scrolled, before + 144, kSlop + 1);
}

TEST(WheelFinger, LetsGoForAPress) {
    Page page;
    page.turn(-144);
    page.run(24);
    page.take(page.finger.lift(page.now));
    EXPECT_FALSE(page.down);
    EXPECT_FALSE(page.finger.inUse());
    EXPECT_TRUE(page.finger.lift(page.now).empty());
    EXPECT_TRUE(page.finger.step(page.now + 8).empty());
    page.turn(-144);
    page.finish();
    EXPECT_EQ(page.drags, 2);
}

TEST(WheelFinger, RestsBeforeAClickWhateverItWasDoing) {
    for (int turns = 1; turns < 9; ++turns) {
        for (int ms = 0; ms < 420; ms += 7) {
            Page page;
            for (int i = 0; i < turns; ++i) {
                page.turn(i % 5 == 3 ? 144 : -144);
                page.run(16);
            }
            page.run(ms, 7);
            // What goes on when the finger changes its place while it scrolls.
            page.flights = 0;
            const double rest = page.finger.halt(page.now);
            EXPECT_LE(rest, 100);
            const double before = page.scrolled;
            page.run(rest, 7.9);
            // The timer may be a little early.
            page.now -= 1;
            page.take(page.finger.lift(page.now));
            EXPECT_EQ(page.clicks + page.flights, 0) << turns << " " << ms;
            EXPECT_NEAR(page.scrolled, before, 2 * kSlop);
            EXPECT_FALSE(page.down);
        }
    }
    WheelFinger idle;
    EXPECT_EQ(idle.halt(5), 0);
}

TEST(WheelFinger, WaitsForMoreBeforeItLifts) {
    Page page;
    page.turn(-60);
    page.run(140);
    EXPECT_TRUE(page.down);
    page.turn(-60);
    page.run(140);
    EXPECT_EQ(page.drags, 1);
    page.finish();
    EXPECT_NEAR(page.scrolled, -120, kNear);
}

TEST(WheelFinger, SmallOrEmptyScreensAndNothingToDo) {
    WheelFinger finger;
    finger.turn(100, 10, {0, 100, 18}, 0);
    EXPECT_FALSE(finger.inUse());
    finger.turn(0, 400, kScreen, 0);
    EXPECT_FALSE(finger.inUse());
    EXPECT_TRUE(finger.step(10).empty());
}

TEST(WheelFinger, SurvivesAnything) {
    std::mt19937 random(7);
    for (int round = 0; round < 400; ++round) {
        Page page;
        for (int i = 0; i < 60; ++i) {
            switch (random() % 6) {
                case 0:
                    page.run(page.finger.halt(page.now));
                    page.take(page.finger.lift(page.now));
                    break;
                case 1:
                    page.run(random() % 400, 1 + random() % 60);
                    break;
                case 2:
                    page.now += random() % 3000;  // the window was busy
                    break;
                default:
                    page.turn((int(random() % 4001) - 2000) / 3.0, random() % 820);
            }
        }
        page.finish();
        ASSERT_EQ(page.clicks, 0);
    }
}

// Sizes as they are in windows, where nothing comes out even.
TEST(WheelFinger, AlwaysComesToAnEnd) {
    Page known;
    known.screen = {0, 366, 10.684722222222222};
    known.turn(73.4, 220.2);
    known.run(40);
    known.turn(73.4, 220.2);
    known.finish();
    std::mt19937 random(23);
    for (int round = 0; round < 4000; ++round) {
        Page page;
        const double height = 240 + random() % 1700;
        const double slop = height / (22 + random() % 40 + 0.37);
        page.screen = {double(random() % 60), 0, slop};
        page.screen.bottom = page.screen.top + height;
        page.late = random() % 40;
        const double size = random() % 2 ? height / 5 : height / (6 + random() % 60);
        const double at = page.screen.top + random() % int(height);
        for (int i = 1 + random() % 9; i > 0; --i) {
            page.turn(random() % 7 ? size : -size, at);
            page.run(110 + random() % 90, 8);
        }
        page.finish();
        ASSERT_EQ(page.clicks, 0) << round;
    }
}

TEST(WheelFinger, SlowSmallStepsAddUp) {
    Page page;
    for (int i = 0; i < 40; ++i) {
        page.turn(-36);
        page.run(200);
    }
    page.finish();
    EXPECT_NEAR(page.scrolled, -36 * 40, 60);
}

}  // namespace
