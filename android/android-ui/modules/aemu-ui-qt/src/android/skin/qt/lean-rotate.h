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

#include <QObject>

#include <functional>
#include <memory>

class LeanTitleBar;

namespace android {
namespace emulation {
class AdbCommand;
class AdbInterface;
}  // namespace emulation
}  // namespace android

// The rotate button's control (ModAVD#225): a click turns the window between
// landscape and portrait the way the full toolbar's rotate does, and sets the
// guest's display rotation to match over adb (`settings put system
// user_rotation`), since the manager fixes the display to the user rotation
// and the guest does not follow the sensors. adb runs on the AdbInterface's own
// thread and talks only to the adb server that ANDROID_ADB_SERVER_PORT names,
// as the volume button's: without one, or without adb, the button is disabled
// and says why.
//
// The button turns between the orientation the window started at
// (hw.initialOrientation) and the other one. As the guest boots it also sets
// the display rotation to the start's, which a turn left in Android's settings
// may have changed (see bootUserRotationArgs()).
class LeanRotateControl : public QObject {
    Q_OBJECT

public:
    using AdbGetter = std::function<android::emulation::AdbInterface*()>;
    // Turns the window and gives the SkinRotation it turns to, or -1 when it
    // does not turn.
    using WindowRotator = std::function<int()>;
    // The SkinRotation the window started at.
    using InitialRotation = std::function<int()>;

    LeanRotateControl(LeanTitleBar* titleBar,
                      AdbGetter adb,
                      WindowRotator rotateWindow,
                      InitialRotation initialRotation);

    // Disables the button when there is no adb or no adb server of the
    // manager's to talk to; called once the window is up, as the volume
    // control's. When the button can be used, it starts setting the guest's
    // display rotation to the start's.
    void checkAvailable();

private:
    void rotate();

    LeanTitleBar* mTitleBar;
    AdbGetter mAdb;
    WindowRotator mRotateWindow;
    InitialRotation mInitialRotation;
    // The boot's setting of the display rotation, while it may run.
    std::shared_ptr<android::emulation::AdbCommand> mBootSync;
};
