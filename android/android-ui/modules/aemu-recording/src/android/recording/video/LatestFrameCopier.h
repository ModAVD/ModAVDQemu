// Copyright (C) 2026 The Android Open Source Project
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

#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace android {
namespace recording {

// Runs the copy of a posted frame into the shared memory on a thread of its
// own, so that the renderer's post path only has to wake it up.
//
// notify() marks a frame as pending and wakes the thread. Frames notified
// while a copy is pending fold into that copy, and frames notified while a
// copy runs cause exactly one more copy afterwards, so the thread always ends
// on the newest frame and never queues up stale ones.
//
// In sync mode notify() runs the copy on the caller's thread instead, which
// is how frames were copied before this class existed.
//
// start() and stop() are meant to be called from one thread (the main loop).
// After stop() returns, no copy is running and frames notified later are
// dropped, in both modes, until start() is called again. That lets the owner
// stop the copier before whatever the copy function calls into goes away.
//
// With a log function, one line of statistics is logged after the first copy
// that ends a window (a minute by default), see formatWindow().
class LatestFrameCopier {
public:
    using Clock = std::chrono::steady_clock;
    using CopyFn = std::function<void()>;
    using LogFn = std::function<void(const std::string&)>;
    enum class Mode { Async, Sync };

    // Counters of one log window.
    struct Window {
        uint64_t frames = 0;     // notify() calls taken (not dropped)
        uint64_t coalesced = 0;  // frames folded into an already pending copy
        uint64_t dropped = 0;    // frames before start() or after stop()
        uint64_t copies = 0;
        // From the first frame of a pending copy to the start of the copy.
        uint64_t waitSumUs = 0, waitMaxUs = 0;
        // The copy function: the renderer's read-pixels call, which includes
        // waiting for its readback thread, mapping and the memcpy.
        uint64_t copySumUs = 0, copyMaxUs = 0;
        uint64_t copyOver[4] = {};  // copies over kOverUs[i]
    };
    static constexpr uint64_t kOverUs[4] = {5000, 20000, 50000, 100000};

    // "0" selects the copy thread; anything else, or unset, the synchronous
    // copy. The thread still let about 0.2 % torn frames through
    // (ModAVD/ModAVD#431), so it is only the way back.
    static Mode modeFromEnv(const char* value) {
        return value && value[0] == '0' && value[1] == '\0' ? Mode::Async
                                                            : Mode::Sync;
    }

    LatestFrameCopier(CopyFn copy,
                      Mode mode,
                      LogFn log = {},
                      Clock::duration logEvery = std::chrono::minutes(1))
        : mCopy(std::move(copy)),
          mMode(mode),
          mLog(std::move(log)),
          mLogEvery(logEvery),
          mWindowStart(Clock::now()) {}
    ~LatestFrameCopier() { stop(); }

    LatestFrameCopier(const LatestFrameCopier&) = delete;
    LatestFrameCopier& operator=(const LatestFrameCopier&) = delete;

    Mode mode() const { return mMode; }

    void start() {
        std::lock_guard<std::mutex> lock(mLock);
        mStopped = false;
        if (mMode == Mode::Sync || mThread.joinable()) {
            return;
        }
        mStopping = false;
        mPending = false;
        mThread = std::thread([this] { run(); });
    }

    void stop() {
        std::thread thread;
        {
            std::unique_lock<std::mutex> lock(mLock);
            mStopped = true;
            mStopping = true;
            mPending = false;
            thread = std::move(mThread);
            // A synchronous copy may be running on a renderer thread.
            mIdle.wait(lock, [this] { return mSyncCopies == 0; });
        }
        mWake.notify_all();
        if (thread.joinable()) {
            if (thread.get_id() == std::this_thread::get_id()) {
                thread.detach();  // Cannot join ourselves; not expected.
            } else {
                thread.join();
            }
        }
    }

    // Called by the renderer for each frame that reached the readback
    // pipeline, from a render thread or the main loop.
    void notify() {
        const auto now = Clock::now();
        if (mMode == Mode::Sync) {
            {
                std::lock_guard<std::mutex> lock(mLock);
                if (mStopped) {
                    ++mWindow.dropped;
                    return;
                }
                ++mWindow.frames;
                ++mSyncCopies;
            }
            runCopy(now);
            {
                std::lock_guard<std::mutex> lock(mLock);
                --mSyncCopies;
            }
            mIdle.notify_all();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mLock);
            if (mStopped || mStopping) {
                ++mWindow.dropped;
                return;
            }
            ++mWindow.frames;
            if (mPending) {
                ++mWindow.coalesced;
                return;
            }
            mPending = true;
            mPendingSince = now;
        }
        mWake.notify_one();
    }

    // Example (fields after the wall clock are counts and microseconds of the
    // window):
    // MAS: shm-copy wall=2026-11-29T18:09:17.042 mode=thread windowSec=60.0
    //   frames=1800 copies=1790 coalesced=10 dropped=0 totalCopies=53210
    //   waitAvgUs=45 waitMaxUs=900 copyAvgUs=780 copyMaxUs=61000
    //   over5ms=3 over20ms=1 over50ms=1 over100ms=0
    static std::string formatWindow(const Window& w,
                                    Mode mode,
                                    double windowSec,
                                    uint64_t totalCopies,
                                    const std::string& wall) {
        const auto avg = [](uint64_t sum, uint64_t n) -> unsigned long long {
            return n ? sum / n : 0;
        };
        char buf[512];
        snprintf(buf, sizeof(buf),
                 "MAS: shm-copy wall=%s mode=%s windowSec=%.1f frames=%llu "
                 "copies=%llu coalesced=%llu dropped=%llu totalCopies=%llu "
                 "waitAvgUs=%llu waitMaxUs=%llu copyAvgUs=%llu copyMaxUs=%llu "
                 "over5ms=%llu over20ms=%llu over50ms=%llu over100ms=%llu",
                 wall.c_str(), mode == Mode::Sync ? "sync" : "thread",
                 windowSec, (unsigned long long)w.frames,
                 (unsigned long long)w.copies, (unsigned long long)w.coalesced,
                 (unsigned long long)w.dropped,
                 (unsigned long long)totalCopies, avg(w.waitSumUs, w.copies),
                 (unsigned long long)w.waitMaxUs, avg(w.copySumUs, w.copies),
                 (unsigned long long)w.copyMaxUs,
                 (unsigned long long)w.copyOver[0],
                 (unsigned long long)w.copyOver[1],
                 (unsigned long long)w.copyOver[2],
                 (unsigned long long)w.copyOver[3]);
        return buf;
    }

    // Local wall clock time, e.g. 2026-11-29T18:09:17.042.
    static std::string wallClockNow() {
        const auto now = std::chrono::system_clock::now();
        const time_t t = std::chrono::system_clock::to_time_t(now);
        const int ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch())
                        .count() %
                1000);
        struct tm tm = {};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char buf[40];
        snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03d",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                 tm.tm_min, tm.tm_sec, ms);
        return buf;
    }

private:
    void run() {
        std::unique_lock<std::mutex> lock(mLock);
        for (;;) {
            mWake.wait(lock, [this] { return mPending || mStopping; });
            if (mStopping) {
                return;
            }
            mPending = false;
            const auto since = mPendingSince;
            lock.unlock();
            runCopy(since);
            lock.lock();
        }
    }

    // |since|: when the oldest frame this copy covers was notified.
    void runCopy(Clock::time_point since) {
        const auto start = Clock::now();
        mCopy();
        const auto end = Clock::now();
        const auto us = [](Clock::duration d) {
            return static_cast<uint64_t>(std::max<int64_t>(
                    0, std::chrono::duration_cast<std::chrono::microseconds>(d)
                               .count()));
        };
        const uint64_t waitUs = us(start - since);
        const uint64_t copyUs = us(end - start);
        std::string line;
        {
            std::lock_guard<std::mutex> lock(mLock);
            ++mTotalCopies;
            auto& w = mWindow;
            ++w.copies;
            w.waitSumUs += waitUs;
            w.waitMaxUs = std::max(w.waitMaxUs, waitUs);
            w.copySumUs += copyUs;
            w.copyMaxUs = std::max(w.copyMaxUs, copyUs);
            for (int i = 0; i < 4; ++i) {
                w.copyOver[i] += copyUs > kOverUs[i];
            }
            if (mLog && end - mWindowStart >= mLogEvery) {
                const double sec =
                        std::chrono::duration<double>(end - mWindowStart)
                                .count();
                line = formatWindow(w, mMode, sec, mTotalCopies,
                                    wallClockNow());
                w = Window();
                mWindowStart = end;
            }
        }
        if (!line.empty()) {
            mLog(line);
        }
    }

    const CopyFn mCopy;
    const Mode mMode;
    const LogFn mLog;
    const Clock::duration mLogEvery;

    std::mutex mLock;
    std::condition_variable mWake;  // mPending or mStopping changed.
    std::condition_variable mIdle;  // mSyncCopies dropped.
    std::thread mThread;
    bool mPending = false;    // A frame is waiting for the thread.
    bool mStopping = false;   // The thread is asked to exit.
    bool mStopped = true;     // Not started, or stopped: drop frames.
    int mSyncCopies = 0;      // Synchronous copies in progress.
    Clock::time_point mPendingSince;  // First frame of the pending copy.

    // Statistics, under mLock.
    Window mWindow;
    Clock::time_point mWindowStart;
    uint64_t mTotalCopies = 0;
};

}  // namespace recording
}  // namespace android
