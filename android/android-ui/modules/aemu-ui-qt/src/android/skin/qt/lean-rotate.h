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
#include <QProcess>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>
#include <string>

class LeanTitleBar;

namespace android {
namespace emulation {
class AdbCommand;
class AdbInterface;
}  // namespace emulation
}  // namespace android

// The rotate button's control (ModAVD#225): a click turns the window between
// landscape and portrait the way the full toolbar's rotate does, and the
// guest's display rotation with it over adb (`settings put system
// user_rotation`), since the manager fixes the display to the user rotation
// and the guest does not follow the sensors. adb runs on the AdbInterface's own
// thread and talks only to the adb server that -adb-server-port or
// ANDROID_ADB_SERVER_PORT names, as the volume button's: without one, or
// without adb, the button is disabled and says why.
//
// The button turns between the orientation the window started at
// (hw.initialOrientation) and the other one. As the guest boots the control
// sets the display rotation to the start's, which a turn left in Android's
// settings may have changed (see bootUserRotationArgs()). The window boots in
// the screen's own shape, upright for the boot animation, and turns to the
// start once that is over; until then the button is disabled and says so. A click turns
// the guest first and the window only once the guest has taken it, so the
// two never part.
class LeanRotateControl : public QObject {
    Q_OBJECT

public:
    using AdbGetter = std::function<android::emulation::AdbInterface*()>;
    // The SkinRotation a click turns the window to, or -1 when it cannot.
    using TargetGetter = std::function<int()>;
    // Turns the window to the SkinRotation given.
    using WindowRotator = std::function<void(int)>;
    // The SkinRotation the window started at.
    using InitialRotation = std::function<int()>;
    // Tells the user what went wrong.
    using Notice = std::function<void(const QString&)>;

    LeanRotateControl(LeanTitleBar* titleBar,
                      AdbGetter adb,
                      std::string adbServerPort,
                      TargetGetter target,
                      WindowRotator rotateWindow,
                      InitialRotation initialRotation,
                      Notice notice);

    ~LeanRotateControl() override;

    // Disables the button for good when there is no adb or no adb server of
    // the manager's to talk to; called once the window is up, as the volume
    // control's. Otherwise starts setting the guest's display rotation to the
    // start's, which enables the button once Android has booted.
    void checkAvailable();

    // The guest's display has turned, by the button or on its own.
    void displayTurned();

private:
    void startBootSync();
    void bootSyncDone(bool success);
    void rotate();
    void guestRotated(int to, bool portrait, bool success);
    // The click is dealt with; |problem| is what to tell the user, if any.
    void rotationOver(const QString& problem);

    // The orientation the instance starts in next time.
    struct Orientation {
        bool portrait;
        int userRotation;
    };
    void save(const Orientation& orientation);
    void waitForSave();
    void saveFinished(bool success);

    QProcess mSave;
    // Taken on while another one was being saved.
    std::optional<Orientation> mUnsaved;
    LeanTitleBar* mTitleBar;
    AdbGetter mAdb;
    std::string mAdbServerPort;
    TargetGetter mTarget;
    WindowRotator mRotateWindow;
    InitialRotation mInitialRotation;
    Notice mNotice;
    // There is an adb server of the manager's to talk to.
    bool mAdbUsable = true;
    // The guest is at the start's display rotation and has booted.
    bool mReady = false;
    // From a click until the picture has turned.
    bool mRotating = false;
    QTimer mTurnLimit;
};