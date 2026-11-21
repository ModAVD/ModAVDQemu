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
#include "android/skin/qt/lean-rotate.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QString>
#include <QTimer>

#include <string>
#include <utility>

#include "android/base/system/System.h"
#include "android/emulation/control/adb/AdbInterface.h"
#include "android/lean-title-bar-logic.h"
#include "android/skin/qt/lean-title-bar.h"
#include "android/utils/debug.h"

namespace tb = android::lean_title_bar;
using android::emulation::AdbInterface;
using android::emulation::OptionalAdbCommandResult;

namespace {

constexpr int kAdbTimeoutMs = 5000;
// adbd comes up some seconds into the boot, the settings service later, and
// then the rest of the boot.
constexpr int kBootSyncTimeoutMs = 180000;
// After a boot sync that failed (adb lost, a boot slower than its limit).
constexpr int kBootSyncRetryMs = 5000;

// Runs |task| with |control| on the UI thread, if it is still there by then.
// adb's callbacks come on the AdbInterface's thread.
void postToUi(QPointer<LeanRotateControl> control,
              std::function<void(LeanRotateControl&)> task) {
    QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [control, task = std::move(task)] {
                if (control) {
                    task(*control);
                }
            },
            Qt::QueuedConnection);
}

}  // namespace

LeanRotateControl::LeanRotateControl(LeanTitleBar* titleBar,
                                     AdbGetter adb,
                                     TargetGetter target,
                                     WindowRotator rotateWindow,
                                     InitialRotation initialRotation)
    : QObject(titleBar),
      mTitleBar(titleBar),
      mAdb(std::move(adb)),
      mTarget(std::move(target)),
      mRotateWindow(std::move(rotateWindow)),
      mInitialRotation(std::move(initialRotation)) {
    connect(mTitleBar->rotateButton(), &QPushButton::clicked, this,
            &LeanRotateControl::rotate);

    const std::string port =
            android::base::System::get()->envGet("ANDROID_ADB_SERVER_PORT");
    if (!tb::adbServerPortUsable(port.empty() ? nullptr : port.c_str())) {
        mAdbUsable = false;
        mTitleBar->setRotateAvailable(
                false, QString::fromUtf8("旋转屏幕：没有可用的 adb 服务，转不了"));
        return;
    }
    mTitleBar->setRotateAvailable(
            false, QString::fromUtf8("旋转屏幕：等安卓开机完成"));
}

void LeanRotateControl::checkAvailable() {
    if (!mAdbUsable) {
        return;
    }
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || adb->detectedAdbPath().empty()) {
        mAdbUsable = false;
        mTitleBar->setRotateAvailable(
                false, QString::fromUtf8("旋转屏幕：没找到 adb，转不了"));
        return;
    }
    startBootSync();
}

// Android starts at the display rotation the button may have left in its
// settings last time; the window starts at hw.initialOrientation. Make
// Android's match the window's as early as it can be set, then wait for the
// boot to finish.
void LeanRotateControl::startBootSync() {
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || !mInitialRotation) {
        return;
    }
    QPointer<LeanRotateControl> self(this);
    auto command = adb->runAdbCommand(
            tb::bootUserRotationArgs(tb::guestUserRotation(mInitialRotation())),
            [self](const OptionalAdbCommandResult& result) {
                const bool success = result && result->exit_code == 0;
                postToUi(self, [success](LeanRotateControl& control) {
                    control.bootSyncDone(success);
                });
            },
            kBootSyncTimeoutMs, false);
    if (!command) {
        bootSyncDone(false);
    }
}

void LeanRotateControl::bootSyncDone(bool success) {
    if (success) {
        // The boot animation is over and Android is at the start's display
        // rotation: the window, booted in the screen's own shape, turns to
        // the start too (nothing to do for a landscape instance).
        if (mInitialRotation && mRotateWindow) {
            mRotateWindow(mInitialRotation());
        }
        mReady = true;
        mTitleBar->setRotateAvailable(true, QString());
        return;
    }
    dwarning("Rotate button: the guest's display rotation is not set yet; "
             "trying again");
    QTimer::singleShot(kBootSyncRetryMs, this,
                       &LeanRotateControl::startBootSync);
}

void LeanRotateControl::rotate() {
    if (!mReady || mRotating || !mTarget || !mRotateWindow) {
        return;
    }
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb) {
        return;
    }
    const int to = mTarget();
    if (to < 0) {
        return;
    }
    // The guest first: the window turns once the guest has taken the new
    // display rotation, so a guest that does not leaves both as they were.
    mRotating = true;
    QPointer<LeanRotateControl> self(this);
    auto command = adb->runAdbCommand(
            tb::setUserRotationArgs(tb::guestUserRotation(to)),
            [self, to](const OptionalAdbCommandResult& result) {
                const bool success = result && result->exit_code == 0;
                postToUi(self, [to, success](LeanRotateControl& control) {
                    control.guestRotated(to, success);
                });
            },
            kAdbTimeoutMs, false);
    if (!command) {
        guestRotated(to, false);
    }
}

void LeanRotateControl::guestRotated(int to, bool success) {
    mRotating = false;
    if (!success) {
        dwarning("Rotate button: the guest did not take the display rotation; "
                 "the window stays as it is");
        return;
    }
    mRotateWindow(to);
}