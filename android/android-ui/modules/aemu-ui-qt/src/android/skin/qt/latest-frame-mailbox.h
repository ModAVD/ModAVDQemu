// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 wess09
#pragma once
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

namespace android::skin {
// A producer offers owned immutable frames. The GUI consumer receives only
// the latest value. offer() returns true to request a single queued drain.
// take() clears that notification slot before consuming. Producers can then
// post at most one new drain while the old GUI callback is executing.
template <class T>
class LatestFrameMailbox {
public:
    bool offer(T frame) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mClosed) return false;
        if (mLatest) ++mDropped;
        mLatest = std::move(frame);
        if (mPosted) return false;
        mPosted = true;
        return true;
    }
    std::optional<T> take() {
        std::lock_guard<std::mutex> lock(mMutex);
        mPosted = false;
        auto value = std::move(mLatest);
        mLatest.reset();
        return value;
    }
    void cancel() {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mLatest) ++mDropped;
        mLatest.reset();
        mPosted = false;
    }
    uint64_t takeDrops() {
        std::lock_guard<std::mutex> lock(mMutex);
        const auto drops = mDropped;
        mDropped = 0;
        return drops;
    }
    void close() {
        std::lock_guard<std::mutex> lock(mMutex);
        mClosed = true;
        mPosted = false;
        mLatest.reset();
    }
private:
    std::mutex mMutex;
    std::optional<T> mLatest;
    uint64_t mDropped = 0;
    bool mPosted = false, mClosed = false;
};
}  // namespace android::skin
