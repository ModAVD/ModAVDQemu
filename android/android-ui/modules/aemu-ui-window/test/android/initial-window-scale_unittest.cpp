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
#include "android/initial-window-scale.h"

#include <gtest/gtest.h>

namespace {

TEST(FishtankInitialWindowScale, FitsAtOneToOne) {
    // 1280x720 and 1920x1080 guests on a 2560x1440 screen, 100 %.
    EXPECT_DOUBLE_EQ(1.0, fishtank_initial_window_scale(1280, 720, 2560, 1440, 1.0));
    EXPECT_DOUBLE_EQ(1.0, fishtank_initial_window_scale(1920, 1080, 2560, 1440, 1.0));
}

TEST(FishtankInitialWindowScale, OneToOneInScreenPixelsOnHiDpi) {
    // 150 %: the window is layout * (1 / 1.5) logical pixels, which is
    // layout screen pixels.
    const double s = fishtank_initial_window_scale(1280, 720, 2560, 1440, 1.5);
    EXPECT_DOUBLE_EQ(1.0 / 1.5, s);
    EXPECT_NEAR(1280.0, 1280 * s * 1.5, 1e-9);
    // 125 %.
    EXPECT_DOUBLE_EQ(1.0 / 1.25, fishtank_initial_window_scale(1280, 720, 2560, 1440, 1.25));
    // 200 % on a 4K screen.
    EXPECT_DOUBLE_EQ(0.5, fishtank_initial_window_scale(1920, 1080, 3840, 2160, 2.0));
}

TEST(FishtankInitialWindowScale, ShrinksToEightyPercentWhenItDoesNotFit) {
    // 1920x1080 on a 1920x1080 screen: 80 % of the height is 864.
    const double s = fishtank_initial_window_scale(1920, 1080, 1920, 1080, 1.0);
    EXPECT_DOUBLE_EQ(0.8, s);
    // 1280x720 on a 1280x720 screen.
    EXPECT_DOUBLE_EQ(0.8, fishtank_initial_window_scale(1280, 720, 1280, 720, 1.0));
    // 1920x1080 on 1366x768: the height decides (0.8 * 768 / 1080).
    EXPECT_DOUBLE_EQ(0.8 * 768 / 1080,
                     fishtank_initial_window_scale(1920, 1080, 1366, 768, 1.0));
}

TEST(FishtankInitialWindowScale, ShrinksInScreenPixelsOnHiDpi) {
    // 1920x1080 guest, 1920x1080 screen at 150 %: 1:1 is 1920 screen pixels,
    // too much; 80 % of the height is 864 screen pixels, 576 logical.
    const double s = fishtank_initial_window_scale(1920, 1080, 1920, 1080, 1.5);
    EXPECT_NEAR(864.0, 1080 * s * 1.5, 1e-9);
    EXPECT_NEAR(576.0, 1080 * s, 1e-9);
}

TEST(FishtankInitialWindowScale, PortraitGuest) {
    // 720x1280 on 2560x1440: the height is 1280 > 1152 (80 % of 1440).
    EXPECT_DOUBLE_EQ(0.9, fishtank_initial_window_scale(720, 1280, 2560, 1440, 1.0));
}

TEST(FishtankInitialWindowScale, SmallGuestIsNotScaledUp) {
    EXPECT_DOUBLE_EQ(1.0, fishtank_initial_window_scale(320, 240, 2560, 1440, 1.0));
}

TEST(FishtankInitialWindowScale, BadInputs) {
    // No (or a nonsense) pixel ratio counts as 1.0; no monitor size, or a
    // degenerate layout, does not shrink anything.
    EXPECT_DOUBLE_EQ(1.0, fishtank_initial_window_scale(1280, 720, 2560, 1440, 0.0));
    EXPECT_DOUBLE_EQ(1.0, fishtank_initial_window_scale(1280, 720, 2560, 1440, -2.0));
    EXPECT_DOUBLE_EQ(1.0, fishtank_initial_window_scale(1280, 720, 0, 0, 1.0));
    EXPECT_DOUBLE_EQ(1.0, fishtank_initial_window_scale(0, 0, 2560, 1440, 1.0));
    EXPECT_DOUBLE_EQ(1.0, fishtank_initial_window_scale(1, 1, 1, 1, 1.0));
}

}  // namespace