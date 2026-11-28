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

#include <condition_variable>
#include <functional>
#include <mutex>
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
class LatestFrameCopier {
public:
    using CopyFn = std::function<void()>;
    enum class Mode { Async, Sync };

    // "1" selects the synchronous copy; anything else, or unset, the thread.
    static Mode modeFromEnv(const char* value) {
        return value && value[0] == '1' && value[1] == '\0' ? Mode::Sync
                                                            : Mode::Async;
    }

    LatestFrameCopier(CopyFn copy, Mode mode)
        : mCopy(std::move(copy)), mMode(mode) {}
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
        if (mMode == Mode::Sync) {
            {
                std::lock_guard<std::mutex> lock(mLock);
                if (mStopped) {
                    return;
                }
                ++mSyncCopies;
            }
            mCopy();
            {
                std::lock_guard<std::mutex> lock(mLock);
                --mSyncCopies;
            }
            mIdle.notify_all();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mLock);
            if (mStopped || mStopping || mPending) {
                return;
            }
            mPending = true;
        }
        mWake.notify_one();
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
            lock.unlock();
            mCopy();
            lock.lock();
        }
    }

    const CopyFn mCopy;
    const Mode mMode;

    std::mutex mLock;
    std::condition_variable mWake;  // mPending or mStopping changed.
    std::condition_variable mIdle;  // mSyncCopies dropped.
    std::thread mThread;
    bool mPending = false;    // A frame is waiting for the thread.
    bool mStopping = false;   // The thread is asked to exit.
    bool mStopped = true;     // Not started, or stopped: drop frames.
    int mSyncCopies = 0;      // Synchronous copies in progress.
};

}  // namespace recording
}  // namespace android
