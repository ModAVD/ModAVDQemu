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
#include "android/window-seen.h"

#include <gtest/gtest.h>

using android::WindowSeen;

namespace {

WindowSeen shownWindow() {
    WindowSeen w;
    w.newWindow();
    w.windowIs(true);
    return w;
}

}  // namespace

TEST(WindowSeen, CountsAsSeenUntilItIsShown) {
    WindowSeen w;
    EXPECT_TRUE(w.seen());
    w.newWindow();
    EXPECT_TRUE(w.seen());
    w.windowIs(false);
    EXPECT_TRUE(w.seen());
    w.windowIs(true);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, HiddenFromOutside) {
    WindowSeen w = shownWindow();
    w.windowIs(false);
    EXPECT_FALSE(w.seen());
    w.windowIs(true);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, ANewNativeWindowStartsOver) {
    WindowSeen w = shownWindow();
    w.windowIs(false);
    EXPECT_FALSE(w.seen());
    w.newWindow();
    EXPECT_TRUE(w.seen());
    w.windowIs(false);
    EXPECT_TRUE(w.seen());
}
