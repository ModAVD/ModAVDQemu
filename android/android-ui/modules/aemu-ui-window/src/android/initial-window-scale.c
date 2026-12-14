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

// How much of the screen the initial window may take, in each direction.
#define MAX_SCREEN_FRACTION 0.80

double fishtank_initial_window_scale(int layout_w,
                                     int layout_h,
                                     int monitor_w,
                                     int monitor_h,
                                     double device_pixel_ratio) {
    const double px = device_pixel_ratio > 0.0 ? device_pixel_ratio : 1.0;
    double scale_w = 1.0 / px;
    double scale_h = 1.0 / px;

    // The window's size in screen pixels is layout * scale * px.
    if (layout_w > 1 && monitor_w > 0 &&
        MAX_SCREEN_FRACTION * monitor_w < layout_w * scale_w * px) {
        scale_w = MAX_SCREEN_FRACTION * monitor_w / (layout_w * px);
    }
    if (layout_h > 1 && monitor_h > 0 &&
        MAX_SCREEN_FRACTION * monitor_h < layout_h * scale_h * px) {
        scale_h = MAX_SCREEN_FRACTION * monitor_h / (layout_h * px);
    }
    return scale_w <= scale_h ? scale_w : scale_h;
}