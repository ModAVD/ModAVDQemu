// Copyright 2026 qiyinxi
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <chrono>
#ifdef _WIN32
#include <windows.h>
#else
#include <condition_variable>
#include <mutex>
#endif

namespace android::fishtank {

// Wakes the message pump when the window queues an event. A signal that comes
// while the pump is busy is kept and ends its next wait at once, so an event
// queued just after the queue was found empty is not left there.
#ifdef _WIN32
class UserEventSignal {
public:
    // The handles are never closed: the only signal is global, and the pump may
    // still wait on them when the program ends in the middle.
    UserEventSignal()
        : mEvent(CreateEventW(nullptr, /*manual*/ FALSE, FALSE, nullptr)),
          mTimer(CreateWaitableTimerExW(
                  nullptr, nullptr,
                  CREATE_WAITABLE_TIMER_MANUAL_RESET | kHighResolution,
                  SYNCHRONIZE | TIMER_MODIFY_STATE)) {}

    void notify() { SetEvent(mEvent); }

    // Whether short time-outs end on time. Ordinary ones, that of a condition
    // variable too, end with a tick of the system clock: up to 15.6 ms late.
    bool isPrecise() const { return mTimer != nullptr; }

    // Returns whether a signal, rather than |timeout|, ended the wait.
    bool waitFor(std::chrono::nanoseconds timeout) {
        using namespace std::chrono;
        if (mTimer && timeout < milliseconds(50)) {
            // Negative: from now on, in units of 100 ns.
            LARGE_INTEGER due;
            due.QuadPart = -std::max<LONGLONG>(timeout.count() / 100, 1);
            if (SetWaitableTimer(mTimer, &due, 0, nullptr, nullptr, FALSE)) {
                const HANDLE handles[] = {mEvent, mTimer};
                return WaitForMultipleObjects(2, handles, FALSE, INFINITE) ==
                       WAIT_OBJECT_0;
            }
        }
        const auto ms = ceil<milliseconds>(timeout).count();
        return WaitForSingleObject(mEvent, static_cast<DWORD>(ms)) ==
               WAIT_OBJECT_0;
    }

private:
    // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, which the headers leave out for
    // the Windows version this is built for. Windows 10 before 1803 refuses it.
    static constexpr DWORD kHighResolution = 0x2;

    const HANDLE mEvent;
    const HANDLE mTimer;
};
#else
class UserEventSignal {
public:
    void notify() {
        {
            const std::lock_guard<std::mutex> lock(mMutex);
            mSignaled = true;
        }
        mCondition.notify_one();
    }

    // Moves are only paced on Windows, see messagePump().
    bool isPrecise() const { return false; }

    // Returns whether a signal, rather than |timeout|, ended the wait.
    bool waitFor(std::chrono::nanoseconds timeout) {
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
#endif

inline UserEventSignal gUserEventSignal;

}  // namespace android::fishtank
