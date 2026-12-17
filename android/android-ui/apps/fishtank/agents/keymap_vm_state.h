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
    template <class Query, class Changed>
    void poll(Query query, Changed changed) {
        const auto result = mReply->exchange(Result::Pending);
        if (result == Result::Pending) {
            return;
        }
        const bool running = result == Result::Running;
        if (running != mRunning) {
            mRunning = running;
            changed(running);
        }
        query([reply = mReply](bool ok) {
            reply->store(ok ? Result::Running : Result::Stopped);
        });
    }

private:
    enum class Result { Pending, Stopped, Running };
    std::shared_ptr<std::atomic<Result>> mReply =
            std::make_shared<std::atomic<Result>>(Result::Stopped);
    bool mRunning = false;
};

}  // namespace android::fishtank
