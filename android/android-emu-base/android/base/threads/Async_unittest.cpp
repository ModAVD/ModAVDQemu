// Copyright (C) 2018 The Android Open Source Project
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

#include "aemu/base/threads/Async.h"

#include "aemu/base/async/Looper.h"

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <thread>
#include <vector>

namespace android {
namespace base {

TEST(AsyncTest, Simple) {
    for (int i = 0; i < 10; i++) {
        async([] { });
    }
}

// Tests that we can create and destroy the async thread with looper.
TEST(AsyncThreadWithLooper, Simple) {
    AsyncThreadWithLooper thread;
}

// Tests that we can send a few simple tasks to the async thread with looper.
TEST(AsyncThreadWithLooper, Tasks) {
    AsyncThreadWithLooper thread;
    auto looper = thread.getLooper();
    auto timer1 = looper->createTimer(
        [](void* opaque, Looper::Timer* timer) {
            fprintf(stderr, "%s: timer1\n", __func__);
        }, 0);
    timer1->startAbsolute(0);
    auto timer2 = looper->createTimer(
        [](void* opaque, Looper::Timer* timer) {
            fprintf(stderr, "%s: timer2\n", __func__);
        }, 0);
    timer2->startAbsolute(0);
}

// The thread sleeps when it has nothing to do. A callback has to wake it, and
// not wait until it looks by itself.
TEST(AsyncThreadWithLooper, CallbackWakesIdleThread) {
    AsyncThreadWithLooper thread;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; i++) {
        std::promise<void> ran;
        thread.getLooper()->scheduleCallback([&ran] { ran.set_value(); });
        ran.get_future().wait();
    }
    EXPECT_LT(std::chrono::steady_clock::now() - start,
              std::chrono::seconds(2));
}

TEST(AsyncThreadWithLooper, CallbacksRunInOrderOnOneThread) {
    AsyncThreadWithLooper thread;
    auto looper = thread.getLooper();
    std::promise<void> blocked;
    looper->scheduleCallback(
            [future = blocked.get_future().share()] { future.wait(); });

    // These pile up behind the first one.
    std::vector<int> order;
    std::vector<std::thread::id> threads;
    for (int i = 0; i < 100; i++) {
        looper->scheduleCallback([&order, &threads, i] {
            order.push_back(i);
            threads.push_back(std::this_thread::get_id());
        });
    }
    std::promise<void> done;
    looper->scheduleCallback([&done] { done.set_value(); });
    blocked.set_value();
    done.get_future().wait();

    ASSERT_EQ(100u, order.size());
    for (int i = 0; i < 100; i++) {
        EXPECT_EQ(i, order[i]);
        EXPECT_EQ(threads[0], threads[i]);
    }
    EXPECT_NE(std::this_thread::get_id(), threads[0]);
}

}  // namespace base
}  // namespace android
