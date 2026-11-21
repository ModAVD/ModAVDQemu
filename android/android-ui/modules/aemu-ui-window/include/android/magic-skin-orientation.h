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

#include <stdbool.h>

// A "magic" skin, "<width>x<height>", has no layout file. Upstream
// (b/307180733) sets hw.initialOrientation to the magic skin's own shape, so
// that `-skin 1080x1920` on a landscape AVD starts upright. An AVD without
// skin.name gets a magic skin made from its own hw.lcd.width / height
// (avdInfo), and then that override throws away the orientation config.ini
// asks for: ModAVD keeps a 1280x720 or 1920x1080 screen and sets
// hw.initialOrientation=portrait for a portrait instance (ModAVD#225).
//
// The window still boots in the skin's shape: Android draws its boot
// animation in the screen's own shape (SurfaceFlinger's install orientation,
// whatever the display rotation), so it is upright only there. The
// orientation config.ini asked for is kept aside, and the lean window turns to
// it once the boot animation is over.
//
// Whether to keep it: when the magic skin is the AVD's own screen and
// config.ini gives an orientation. A -skin of another shape replaces it, as
// upstream.
static inline bool magic_skin_keeps_configured_orientation(
        int skinWidth,
        int skinHeight,
        int lcdWidth,
        int lcdHeight,
        bool orientationGiven) {
    const bool ownScreen = skinWidth == lcdWidth && skinHeight == lcdHeight;
    return ownScreen && orientationGiven;
}
