// Copyright 2018 The Android Open Source Project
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

#include "android/crashreport/HangDetector.h"

#include <assert.h>       // for assert
#include <gtest/gtest.h>  // for SuiteApiR...
#include <stdio.h>        // for printf

#include "aemu/base/Debug.h"  // for IsDebugge...
#include "aemu/base/Log.h"    // for base

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "aemu/base/async/ThreadLooper.h"                   // for ThreadLooper
#include "android/emulation/control/AndroidAgentFactory.h"  // for injectCon...
#include "android/emulation/control/globals_agent.h"        // for QAndroidG...
#include "android/utils/debug.h"                            // for dinfo
#include "gtest/gtest_pred_impl.h"                          // for Assertion...

struct AvdInfo;

using namespace android::base;
using namespace android::crashreport;

class HangDetectorTest : public ::testing::Test {
public:
    HangDetectorTest()
        : mHangDetector(
                  [this](std::string_view msg) {
                      std::unique_lock<std::mutex> l(mLock);
                      mHangDetected = true;
                      mHangCondition.notify_one();
                  },
                  {
                          .hangLoopIterationTimeout = std::chrono::milliseconds(100),
                          .hangCheckTimeout = std::chrono::milliseconds(10),
                  }) {}

    void TearDown() override { mHangDetector.stop(); }

    void waitUntilUnlocked() {
        std::unique_lock<std::mutex> l(mLock);
        auto waitUntil = std::chrono::high_resolution_clock::now() +
                kMaxBlockingTime;
        while (!mHangDetected &&
               std::chrono::high_resolution_clock::now() < waitUntil) {
            mHangCondition.wait_until(l, waitUntil);
        }
        EXPECT_TRUE(mHangDetected);
    }

protected:
    const std::chrono::seconds kMaxBlockingTime = std::chrono::seconds(30);
    std::mutex mLock;
    std::condition_variable mHangCondition;
    bool mHangDetected{false};
    HangDetector mHangDetector;
};

TEST_F(HangDetectorTest, PredicateTriggersHang) {
    if (android::base::IsDebuggerAttached()) {
        printf("This test cannot be run under a debugger.");
        return;
    }
    mHangDetector.addPredicateCheck([] { return true; }, "Always dead");
    waitUntilUnlocked();
}

// Flaky failure to detect hang on Mac.
TEST_F(HangDetectorTest, DISABLED_BlockedLooperTriggersHang) {
    // Note that the looper is not running!
    auto looper = ThreadLooper::get();
    mHangDetector.addWatchedLooper(looper);
    waitUntilUnlocked();
}

// MAS (ModAVD#352): a looper that hangs and comes back, with
// OnHang::kKeepWatching (the emulator's default) and OnHang::kStop
// (ANDROID_EMU_HANG_CRASH=1). Nothing here waits for an exact time: the
// detector checks every 10 ms, a hang takes 500 ms to count, and every wait
// for something that should happen is bounded by kWait. Both are generous
// for a loaded build machine.
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::high_resolution_clock;
using Event = HangDetector::Event;

// Only reached when something is wrong.
constexpr std::chrono::milliseconds kWait = 60s;
// A heartbeat unanswered this long is a hang.
constexpr std::chrono::milliseconds kTimeout = 500ms;
constexpr std::chrono::milliseconds kIteration = 10ms;

constexpr char kLooperName[] = "fake looper";
// What ModAVD's manager looks for in the log (ModAVDManager
// internal/emu/hostwatch_windows.go): only the hang line may contain them.
constexpr char kHangMark1[] = "detected a hanging thread";
constexpr char kHangMark2[] = "No response for";

// A looper whose heartbeat runs only when the test says so: a vCPU or the
// main loop that stops responding, then responds again.
class FakeLooper : public Looper {
public:
    std::string_view name() const override { return kLooperName; }
    bool onLooperThread() const override { return false; }
    Duration nowMs(ClockType) override { return 0; }
    DurationNs nowNs(ClockType) override { return 0; }
    int runWithDeadlineMs(Duration) override { return 0; }
    void forceQuit() override {}
    Timer* createTimer(Timer::Callback, void*, ClockType) override {
        return nullptr;
    }
    FdWatch* createFdWatch(int, FdWatch::Callback, void*) override {
        return nullptr;
    }
    TaskPtr createTask(TaskCallback&& callback) override {
        {
            std::lock_guard<std::mutex> l(mState->lock);
            mState->callback = callback;
        }
        return TaskPtr(new FakeTask(this, std::move(callback), mState));
    }
    void scheduleCallback(TaskCallback&&) override {}

    // Heartbeats posted so far.
    int schedules() const {
        std::lock_guard<std::mutex> l(mState->lock);
        return mState->schedules;
    }

    bool pending() const {
        std::lock_guard<std::mutex> l(mState->lock);
        return mState->pending;
    }

    bool waitForSchedules(int n) {
        std::unique_lock<std::mutex> l(mState->lock);
        return mState->cv.wait_for(l, kWait,
                                   [&] { return mState->schedules >= n; });
    }

    // Runs the posted heartbeat on the calling thread, as the looper does
    // once it responds again. False if none is posted.
    bool runPending() {
        TaskCallback callback;
        {
            std::lock_guard<std::mutex> l(mState->lock);
            if (!mState->pending) {
                return false;
            }
            mState->pending = false;
            callback = mState->callback;
        }
        callback();
        return true;
    }

private:
    struct State {
        mutable std::mutex lock;
        std::condition_variable cv;
        TaskCallback callback;
        int schedules = 0;
        bool pending = false;
    };

    // Outlives the looper: the watcher cancels its task from the looper's
    // exit listener, after this class is gone.
    class FakeTask : public Looper::Task {
    public:
        FakeTask(Looper* looper,
                 TaskCallback&& callback,
                 std::shared_ptr<State> state)
            : Task(looper, std::move(callback)), mState(std::move(state)) {}

        void schedule() override {
            std::lock_guard<std::mutex> l(mState->lock);
            ++mState->schedules;
            mState->pending = true;
            mState->cv.notify_all();
        }

        void cancel() override {
            std::lock_guard<std::mutex> l(mState->lock);
            mState->pending = false;
        }

    private:
        const std::shared_ptr<State> mState;
    };

    const std::shared_ptr<State> mState = std::make_shared<State>();
};

struct Logged {
    Event event;
    std::chrono::milliseconds duration;
    std::string message;
    Clock::time_point at;
};

class HangDetectorLooperTest : public ::testing::Test {
protected:
    void TearDown() override {
        if (!mDetector) {
            mLooper.reset();
            return;
        }
        // Stop the detector even after a failed wait, so that nothing calls
        // back into this fixture once it is gone. stop() never returns when
        // a watcher lock was left broken (the double unlock): the detector's
        // thread is then blocked on a lock for good and calls nothing back.
        HangDetector* detector = mDetector.get();
        auto stopped = std::make_shared<std::promise<void>>();
        auto done = stopped->get_future();
        std::thread([detector, stopped] {
            detector->stop();
            stopped->set_value();
        }).detach();
        const bool detectorStuck =
                done.wait_for(kWait) != std::future_status::ready;
        EXPECT_FALSE(detectorStuck) << "stop() did not return";
        if (detectorStuck || mLooperStuck) {
            // A thread still waits on the detector's or the watcher's
            // locks: leave both behind rather than destroy them under it.
            mDetector.release();
            mLooper.release();
            return;
        }
        // The looper goes first: its exit listener uses the watcher.
        mLooper.reset();
        mDetector.reset();
    }

    void start(HangDetector::OnHang onHang,
               std::chrono::milliseconds stillHangingLogInterval = 1h) {
        mDetector = std::make_unique<HangDetector>(
                [this](std::string_view message) {
                    std::lock_guard<std::mutex> l(mLock);
                    if (mReports == 0) {
                        mHangsAtFirstReport = countLocked(Event::kHang);
                    }
                    ++mReports;
                    mCv.notify_all();
                },
                HangDetector::Timing{
                        .hangLoopIterationTimeout = kIteration,
                        .hangCheckTimeout = 2 * kIteration,
                        .stillHangingLogInterval = stillHangingLogInterval},
                onHang);
        mDetector->setEventListenerForTesting(
                [this](Event event, std::chrono::milliseconds duration,
                       std::string_view message) {
                    std::lock_guard<std::mutex> l(mLock);
                    mLogged.push_back({event, duration, std::string(message),
                                       Clock::now()});
                    mCv.notify_all();
                });
    }

    void watch() { mDetector->addWatchedLooper(mLooper.get(), kTimeout); }

    int countLocked(Event event) const {
        int n = 0;
        for (const auto& logged : mLogged) {
            n += logged.event == event;
        }
        return n;
    }

    int count(Event event) {
        std::lock_guard<std::mutex> l(mLock);
        return countLocked(event);
    }

    std::vector<Logged> logged(Event event) {
        std::lock_guard<std::mutex> l(mLock);
        std::vector<Logged> result;
        for (const auto& logged : mLogged) {
            if (logged.event == event) {
                result.push_back(logged);
            }
        }
        return result;
    }

    int reports() {
        std::lock_guard<std::mutex> l(mLock);
        return mReports;
    }

    // Waits for |pred| (called with mLock held).
    template <class Pred>
    bool waitFor(Pred pred) {
        std::unique_lock<std::mutex> l(mLock);
        return mCv.wait_for(l, kWait, pred);
    }

    // Runs the heartbeat on a thread of its own, so a watcher lock left
    // broken blocks that thread for good and not the test.
    bool runPendingOnLooperThread() {
        auto done = std::make_shared<std::promise<bool>>();
        auto result = done->get_future();
        FakeLooper* looper = mLooper.get();
        std::thread([looper, done] { done->set_value(looper->runPending()); })
                .detach();
        if (result.wait_for(kWait) != std::future_status::ready) {
            // Blocked on the watcher's lock: TearDown() must not destroy it.
            mLooperStuck = true;
            return false;
        }
        return result.get();
    }

    static bool contains(const std::string& s, const char* part) {
        return s.find(part) != std::string::npos;
    }

    std::unique_ptr<HangDetector> mDetector;
    std::unique_ptr<FakeLooper> mLooper = std::make_unique<FakeLooper>();
    bool mLooperStuck = false;

    std::mutex mLock;
    std::condition_variable mCv;
    std::vector<Logged> mLogged;
    int mReports = 0;
    int mHangsAtFirstReport = -1;
};

#define SKIP_UNDER_DEBUGGER()                                   \
    do {                                                        \
        if (android::base::IsDebuggerAttached()) {              \
            printf("This test cannot be run under a debugger."); \
            return;                                             \
        }                                                       \
    } while (0)

}  // namespace

TEST_F(HangDetectorLooperTest, KeepWatchingReportsAHangOnce) {
    SKIP_UNDER_DEBUGGER();
    start(HangDetector::OnHang::kKeepWatching);
    watch();
    ASSERT_TRUE(waitFor([&] { return mReports >= 1; }));

    // The same hang goes on: no second report, no more hang lines and no
    // more heartbeats piling up on the looper.
    std::this_thread::sleep_for(4 * kTimeout);
    EXPECT_EQ(1, reports());
    {
        std::lock_guard<std::mutex> l(mLock);
        EXPECT_EQ(2, mHangsAtFirstReport);
    }
    EXPECT_EQ(2, count(Event::kHang));
    EXPECT_EQ(0, count(Event::kRecovered));
    EXPECT_EQ(2, mLooper->schedules());
    for (const auto& hang : logged(Event::kHang)) {
        EXPECT_TRUE(contains(hang.message, kHangMark1)) << hang.message;
        EXPECT_TRUE(contains(hang.message, kHangMark2)) << hang.message;
        EXPECT_TRUE(contains(hang.message, kLooperName)) << hang.message;
    }
}

TEST_F(HangDetectorLooperTest, KeepWatchingLogsRecoveryAndTheNextHang) {
    SKIP_UNDER_DEBUGGER();
    start(HangDetector::OnHang::kKeepWatching);
    watch();
    ASSERT_TRUE(waitFor([&] { return mReports >= 1; }));

    ASSERT_TRUE(runPendingOnLooperThread());
    ASSERT_TRUE(waitFor([&] { return countLocked(Event::kRecovered) >= 1; }));
    const auto recovered = logged(Event::kRecovered);
    ASSERT_EQ(1u, recovered.size());
    // Two checks went unanswered before the report.
    EXPECT_GE(recovered[0].duration, 2 * kTimeout);
    EXPECT_TRUE(contains(recovered[0].message, kLooperName));
    EXPECT_FALSE(contains(recovered[0].message, kHangMark1));
    EXPECT_FALSE(contains(recovered[0].message, kHangMark2));

    // Checks start over: a new heartbeat, and its hang is reported again.
    ASSERT_TRUE(mLooper->waitForSchedules(3));
    ASSERT_TRUE(waitFor([&] { return mReports >= 2; }));
    EXPECT_EQ(4, count(Event::kHang));
    EXPECT_EQ(1, count(Event::kRecovered));
}

// Upstream unlocked the watcher's mutex twice after the first hang line.
// With the MSVC runtime the next thread to lock it never releases it: here
// the looper running its heartbeat, then the detector's thread wanting the
// lock for its next check.
TEST_F(HangDetectorLooperTest, RespondingAfterTheFirstHangLineDoesNotWedge) {
    SKIP_UNDER_DEBUGGER();
    start(HangDetector::OnHang::kKeepWatching);
    watch();
    ASSERT_TRUE(waitFor([&] { return countLocked(Event::kHang) >= 1; }));
    // The detector posts a second heartbeat after the first hang line.
    ASSERT_TRUE(mLooper->waitForSchedules(2));

    ASSERT_TRUE(runPendingOnLooperThread());
    ASSERT_TRUE(waitFor([&] { return countLocked(Event::kRecovered) >= 1; }));
    EXPECT_EQ(0, reports());

    // And the detector's thread keeps checking.
    ASSERT_TRUE(mLooper->waitForSchedules(3));
    ASSERT_TRUE(waitFor([&] { return countLocked(Event::kHang) >= 2; }));
}

TEST_F(HangDetectorLooperTest, StopCallsBackOnTheSecondHangLine) {
    SKIP_UNDER_DEBUGGER();
    start(HangDetector::OnHang::kStop);
    watch();
    ASSERT_TRUE(waitFor([&] { return mReports >= 1; }));
    {
        std::lock_guard<std::mutex> l(mLock);
        EXPECT_EQ(2, mHangsAtFirstReport);
    }

    // Upstream behaviour otherwise: no new lines.
    ASSERT_TRUE(runPendingOnLooperThread());
    std::this_thread::sleep_for(4 * kTimeout);
    EXPECT_EQ(0, count(Event::kRecovered));
    EXPECT_EQ(0, count(Event::kStillHanging));
}

TEST_F(HangDetectorLooperTest, KeepWatchingSaysAHangGoesOnAtMostOncePerInterval) {
    SKIP_UNDER_DEBUGGER();
    constexpr std::chrono::milliseconds kInterval = 500ms;
    // Clock reads around the logging: allow a little.
    constexpr std::chrono::milliseconds kSlack = 50ms;
    start(HangDetector::OnHang::kKeepWatching, kInterval);
    watch();
    ASSERT_TRUE(waitFor([&] { return countLocked(Event::kStillHanging) >= 2; }));

    const auto hangs = logged(Event::kHang);
    const auto still = logged(Event::kStillHanging);
    ASSERT_EQ(2u, hangs.size());
    EXPECT_EQ(1, reports());
    EXPECT_GE(still[0].at - hangs[1].at, kInterval - kSlack);
    EXPECT_GE(still[1].at - still[0].at, kInterval - kSlack);
    EXPECT_GT(still[1].duration, still[0].duration);
    EXPECT_GE(still[0].duration, 2 * kTimeout + kInterval - kSlack);
    for (const auto& line : still) {
        EXPECT_TRUE(contains(line.message, kLooperName)) << line.message;
        EXPECT_FALSE(contains(line.message, kHangMark1)) << line.message;
        EXPECT_FALSE(contains(line.message, kHangMark2)) << line.message;
    }
}

TEST_F(HangDetectorLooperTest, KeepWatchingReportsAPredicateOnce) {
    SKIP_UNDER_DEBUGGER();
    start(HangDetector::OnHang::kKeepWatching);
    mDetector->addPredicateCheck([] { return true; }, "Always dead");
    ASSERT_TRUE(waitFor([&] { return mReports >= 1; }));
    std::this_thread::sleep_for(50 * kIteration);
    EXPECT_EQ(1, reports());
}

TEST_F(HangDetectorLooperTest, StopReportsAPredicateEachTime) {
    SKIP_UNDER_DEBUGGER();
    start(HangDetector::OnHang::kStop);
    mDetector->addPredicateCheck([] { return true; }, "Always dead");
    ASSERT_TRUE(waitFor([&] { return mReports >= 3; }));
}

// A detector thread that runs late by more than twice the timeout (the host
// slept) does not count the time as a hang, upstream behaviour.
TEST_F(HangDetectorLooperTest, KeepWatchingIgnoresAHostSleep) {
    SKIP_UNDER_DEBUGGER();
    start(HangDetector::OnHang::kKeepWatching);
    // Holds up the detector's thread right after the heartbeat is posted.
    auto sleepOnce = std::make_shared<std::atomic<bool>>(true);
    FakeLooper* looper = mLooper.get();
    mDetector->addPredicateCheck(
            [sleepOnce, looper] {
                if (looper->pending() && sleepOnce->exchange(false)) {
                    std::this_thread::sleep_for(3 * kTimeout);
                }
                return false;
            },
            "Host sleep");
    watch();

    std::this_thread::sleep_for(5 * kTimeout);
    EXPECT_FALSE(sleepOnce->load());
    EXPECT_EQ(0, count(Event::kHang));
    EXPECT_EQ(0, reports());

    // It responds: nothing was logged, so no recovery line either. The
    // next heartbeat that goes unanswered is a hang again.
    ASSERT_TRUE(runPendingOnLooperThread());
    ASSERT_TRUE(mLooper->waitForSchedules(2));
    ASSERT_TRUE(waitFor([&] { return countLocked(Event::kHang) >= 1; }));
    EXPECT_EQ(0, count(Event::kRecovered));
}
