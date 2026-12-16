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
#include <QDir>
#include <QMetaObject>
#include <QPointer>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QString>
#include <QTimer>
#include <QToolTip>

#include <string>
#include <utility>

#include "android/emulation/control/adb/AdbInterface.h"
#include "android/lean-title-bar-logic.h"
#include "android/skin/EmulatorSkin.h"
#include "android/skin/qt/lean-display-rotation.h"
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
                                     std::string adbServerPort,
                                     TargetGetter target,
                                     WindowRotator rotateWindow,
                                     InitialRotation initialRotation)
    : QObject(titleBar),
      mTitleBar(titleBar),
      mAdb(std::move(adb)),
      mAdbServerPort(tb::resolveAdbServerPort(
              adbServerPort.empty() ? nullptr : adbServerPort.c_str(),
              nullptr)),
      mTarget(std::move(target)),
      mRotateWindow(std::move(rotateWindow)),
      mInitialRotation(std::move(initialRotation)) {
    connect(mTitleBar->rotateButton(), &QPushButton::clicked, this,
            &LeanRotateControl::rotate);

    limitToStandardHandles(&mSave);
    connect(&mSave, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart) {
                    saveFinished(false);
                }
            });
    connect(&mSave, &QProcess::finished, this,
            [this](int code, QProcess::ExitStatus status) {
                saveFinished(status == QProcess::NormalExit && code == 0);
            });
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
            this, &LeanRotateControl::waitForSave);

    if (mAdbServerPort.empty()) {
        mAdbUsable = false;
        mTitleBar->setRotateAvailable(
                false, QString::fromUtf8("旋转屏幕：没有可用的 adb 服务，转不了"));
        return;
    }
    mTitleBar->setRotateAvailable(
            false, QString::fromUtf8("旋转屏幕：等安卓开机完成"));
}

LeanRotateControl::~LeanRotateControl() {
    // The title bar can already be deleting its buttons.
    disconnect(&mSave, nullptr, this, nullptr);
    waitForSave();
}

void LeanRotateControl::waitForSave() {
    // The CLI waits up to 10 s for config.ini's lock and retries replacing
    // the file for up to 3 s. Allow it to exit before Qt destroys QProcess.
    if (mSave.state() != QProcess::NotRunning &&
        (!mSave.waitForFinished(15000) ||
         mSave.exitStatus() != QProcess::NormalExit || mSave.exitCode() != 0)) {
        dwarning("Rotate button: saving the instance orientation failed at shutdown");
    }
}

void LeanRotateControl::checkAvailable() {
    if (!mAdbUsable) {
        return;
    }
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || adb->adbPath().empty()) {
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
            tb::withAdbServerPort(
                    mAdbServerPort,
                    tb::bootUserRotationArgs(
                            tb::guestUserRotation(mInitialRotation()))),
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
    const bool sideways = (to % 2) != 0;
    const bool portrait = EmulatorSkin::getInstance()->isPortrait() != sideways;
    const int rotation = tb::guestUserRotation(to);
    auto args = tb::setUserRotationArgs(rotation);
    if (!qEnvironmentVariableIsEmpty("MODAVD_CLI")) {
        args = {"shell", "wm user-rotation lock " + std::to_string(rotation) +
                         " && wm fixed-to-user-rotation " +
                         (portrait ? "disabled" : "enabled")};
    }
    args = tb::withAdbServerPort(mAdbServerPort, std::move(args));
    mRotating = true;
    QPointer<LeanRotateControl> self(this);
    auto command = adb->runAdbCommand(
            args,
            [self, to, portrait](const OptionalAdbCommandResult& result) {
                const bool success = result && result->exit_code == 0;
                postToUi(self, [to, portrait, success](LeanRotateControl& control) {
                    control.guestRotated(to, portrait, success);
                });
            },
            kAdbTimeoutMs, false);
    if (!command) {
        guestRotated(to, portrait, false);
    }
}

void LeanRotateControl::guestRotated(int to, bool portrait, bool success) {
    if (!success) {
        mRotating = false;
        dwarning("Rotate button: the guest did not take the display rotation; "
                 "the window stays as it is");
        return;
    }
    mRotateWindow(to);
    const QString cli = qEnvironmentVariable("MODAVD_CLI");
    if (cli.isEmpty()) {
        // Older launchers support rotation for this boot only.
        mRotating = false;
        return;
    }
    const QString root = qEnvironmentVariable("MODAVD_ROOT");
    const QString index = qEnvironmentVariable("MODAVD_INSTANCE_INDEX");
    if (!QDir::isAbsolutePath(cli) || !QDir::isAbsolutePath(root) ||
        index.isEmpty()) {
        saveFinished(false);
        return;
    }
    mTitleBar->setRotateAvailable(false, QString::fromUtf8("正在保存实例方向"));
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("MODAVD_USER_ROTATION"),
               QString::number(tb::guestUserRotation(to)));
    mSave.setProcessEnvironment(env);
    mSave.start(cli, {QStringLiteral("__save-user-orientation"), root, index,
                      portrait ? QStringLiteral("portrait")
                               : QStringLiteral("landscape")});
}

void LeanRotateControl::saveFinished(bool success) {
    mRotating = false;
    mTitleBar->setRotateAvailable(true, QString());
    if (!success) {
        dwarning("Rotate button: could not save the instance orientation");
        auto* button = mTitleBar->rotateButton();
        QToolTip::showText(button->mapToGlobal(QPoint(0, button->height())),
                           QString::fromUtf8("屏幕已旋转，实例方向保存失败"), button);
    }
}