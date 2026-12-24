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

// A click requests landscape or portrait over the same private adb server
// as the volume button (#225). With no adb or private port, the button is
// disabled and says why.
//
// In the managed standalone window, Android's display may follow a foreground
// app. Only an accepted click changes the preference; only an observation
// changes the displayed rotation. Cold boot still primes Android's setting.
class LeanRotateControl : public QObject {
    Q_OBJECT

public:
    using AdbGetter = std::function<android::emulation::AdbInterface*()>;
    // The SkinRotation a click turns the window to, or -1 when it cannot.
    using TargetGetter = std::function<int()>;
    // Begins watching the display on boot, updates the preference on click.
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
                      Notice notice,
                      bool managed);

    ~LeanRotateControl() override;

    // Disables the button for good when there is no adb or no adb server of
    // the manager's to talk to; called once the window is up, as the volume
    // control's. Otherwise starts setting the guest's display rotation to the
    // start's, which enables the button once Android has booted.
    void checkAvailable(bool attached);

    // The guest's display has turned, by the button or on its own.
    void displayTurned(int skinRotation);
    bool targetPortrait() const;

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
    // Boot sync finished. The foreground app still owns the displayed angle.
    bool mReady = false;
    const bool mManaged;
    int mDisplayed = -1;
    // A notification can precede the command result or describe a different
    // app. Do not let either one finish another click.
    std::optional<int> mRequested;
    QTimer mTurnLimit;
};
