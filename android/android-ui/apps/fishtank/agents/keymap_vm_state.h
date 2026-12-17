// Copyright 2026 qiyinxi
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <memory>

namespace android::fishtank {

// poll() and the consumer run on the UI thread. Only the reply slot crosses
// threads: a late RPC completion must not reference a destroyed Qt window.
class KeymapVmState {
public:
    enum class Result { Pending, Stopped, Running, Failed };

    template <class Query, class Changed>
    void poll(Query query, Changed changed) {
        const auto result = mReply->exchange(Result::Pending);
        if (result == Result::Pending) {
            return;
        }
        // A real stopped reply takes effect immediately. One failed RPC
        // gives no information about run state; preserve the last good value.
        bool running = mRunning;
        if (result == Result::Failed) {
            if (mFailures < kFailuresToStop) ++mFailures;
            if (mFailures == kFailuresToStop) running = false;
        } else {
            mFailures = 0;
            running = result == Result::Running;
        }
        if (running != mRunning) {
            mRunning = running;
            changed(running);
        }
        query([reply = mReply](Result result) { reply->store(result); });
    }

private:
    static constexpr int kFailuresToStop = 2;
    int mFailures = 0;
    std::shared_ptr<std::atomic<Result>> mReply =
            std::make_shared<std::atomic<Result>>(Result::Stopped);
    bool mRunning = false;
};

}  // namespace android::fishtank
