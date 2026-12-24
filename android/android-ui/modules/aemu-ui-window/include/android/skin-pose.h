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

#include <cmath>

namespace android {

// The SkinRotation (0, 1, 2, 3 for 0, 90, 180 and 270 degrees clockwise) that
// goes with the acceleration a device at rest measures. It is |current| while
// the device lies flat or is held more than 25 degrees off all four, and when
// nothing was measured. The axes of a |car| differ:
// https://source.android.com/docs/core/interaction/sensors/sensor-types#auto_axes
inline int skinRotationForPose(float x, float y, float z, bool car, int current) {
    const float enough = 0.9f * std::sqrt(x * x + y * y + z * z);
    const float up = car ? z : y;
    if (!(enough > 0)) {
        return current;
    }
    return up > enough    ? 0
           : x < -enough  ? 1
           : up < -enough ? 2
           : x > enough   ? 3
                          : current;
}

}  // namespace android
