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

#include <QPushButton>
#include <QString>

#include <string>
#include <utility>

#include "android/base/system/System.h"
#include "android/emulation/control/adb/AdbInterface.h"
#include "android/lean-title-bar-logic.h"
#include "android/skin/qt/lean-title-bar.h"

namespace tb = android::lean_title_bar;
using android::emulation::AdbInterface;
using android::emulation::OptionalAdbCommandResult;

namespace {

constexpr int kAdbTimeoutMs = 5000;
// adbd comes up some seconds into the boot, the settings service later; the
// script itself gives up a minute after adbd.
constexpr int kBootSyncTimeoutMs = 180000;

}  // namespace

LeanRotateControl::LeanRotateControl(LeanTitleBar* titleBar,
                                     AdbGetter adb,
                                     WindowRotator rotateWindow,
                                     InitialRotation initialRotation)
    : QObject(titleBar),
      mTitleBar(titleBar),
      mAdb(std::move(adb)),
      mRotateWindow(std::move(rotateWindow)),
      mInitialRotation(std::move(initialRotation)) {
    connect(mTitleBar->rotateButton(), &QPushButton::clicked, this,
            &LeanRotateControl::rotate);

    const std::string port =
            android::base::System::get()->envGet("ANDROID_ADB_SERVER_PORT");
    if (!tb::adbServerPortUsable(port.empty() ? nullptr : port.c_str())) {
        mTitleBar->setRotateAvailable(
                false, QString::fromUtf8("旋转屏幕：没有可用的 adb 服务，转不了"));
    }
}

void LeanRotateControl::checkAvailable() {
    if (!mTitleBar->rotateAvailable()) {
        return;
    }
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || adb->detectedAdbPath().empty()) {
        mTitleBar->setRotateAvailable(
                false, QString::fromUtf8("旋转屏幕：没找到 adb，转不了"));
        return;
    }
    // Android starts at the display rotation the button may have left in its
    // settings last time; the window starts at hw.initialOrientation. Make
    // Android's match the window's as early as it can be set.
    if (mInitialRotation) {
        mBootSync = adb->runAdbCommand(
                tb::bootUserRotationArgs(
                        tb::guestUserRotation(mInitialRotation())),
                [](const OptionalAdbCommandResult&) {}, kBootSyncTimeoutMs,
                false);
    }
}

void LeanRotateControl::rotate() {
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || !mRotateWindow) {
        return;
    }
    const int to = mRotateWindow();
    if (to < 0) {
        return;
    }
    // A click during the boot wins over the boot's setting.
    if (mBootSync && mBootSync->inFlight()) {
        mBootSync->cancel();
    }
    mBootSync.reset();
    // The picture turns with the window: the guest draws it at the user
    // rotation, the only one it follows.
    adb->runAdbCommand(tb::setUserRotationArgs(tb::guestUserRotation(to)),
                       [](const OptionalAdbCommandResult&) {}, kAdbTimeoutMs,
                       false);
}