// Copyright 2026 qiyinxi
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace android::fishtank {

// Wakes the message pump when the window queues an event. A signal that comes
// while the pump is busy is kept and ends its next wait at once, so an event
// queued just after the queue was found empty is not left there.
class UserEventSignal {
public:
    void notify() {
        {
            const std::lock_guard<std::mutex> lock(mMutex);
            mSignaled = true;
        }
        mCondition.notify_one();
    }

    // Returns whether a signal, rather than |timeout|, ended the wait.
    bool waitFor(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mMutex);
        const bool signaled = mCondition.wait_for(lock, timeout,
                                                  [this] { return mSignaled; });
        mSignaled = false;
        return signaled;
    }

private:
    std::mutex mMutex;
    std::condition_variable mCondition;
    bool mSignaled = false;
};

inline UserEventSignal gUserEventSignal;

}  // namespace android::fishtank
