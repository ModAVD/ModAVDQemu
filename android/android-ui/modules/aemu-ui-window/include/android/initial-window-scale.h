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
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// The scale of the standalone window (fishtank) when it opens (ModAVD#576):
// one guest pixel on one screen pixel, as long as the window fits.
//
// The skin window's size is the layout's size times a scale, in logical
// pixels; a screen pixel is 1 / |device_pixel_ratio| of a logical pixel. So
// the 1:1 scale is 1 / |device_pixel_ratio|: at 100 % it is 1.0, at 150 % it
// is 2/3 and the window is still 1280 screen pixels wide for a 1280 pixel
// guest.
//
// A window that would take more than 80 % of the screen in either direction
// is scaled down until it takes 80 %, the same limit the classic window
// uses. Unlike the classic window, a small guest is not scaled up to 30 % of
// the screen.
//
// |layout_w| x |layout_h| is the layout's size, |monitor_w| x |monitor_h| the
// screen's size in screen (device) pixels, |device_pixel_ratio| the screen's
// device pixels per logical pixel (1.0 when HiDPI scaling is off; a value
// that is not positive counts as 1.0). Returns the scale for the window.
double fishtank_initial_window_scale(int layout_w,
                                     int layout_h,
                                     int monitor_w,
                                     int monitor_h,
                                     double device_pixel_ratio);

#ifdef __cplusplus
}
#endif