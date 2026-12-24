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
// How long the display may take to turn once Android has taken the rotation.
constexpr int kTurnLimitMs = 3000;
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
                                     InitialRotation initialRotation,
                                     Notice notice,
                                     bool managed)
    : QObject(titleBar),
      mTitleBar(titleBar),
      mAdb(std::move(adb)),
      mAdbServerPort(tb::resolveAdbServerPort(
              adbServerPort.empty() ? nullptr : adbServerPort.c_str(),
              nullptr)),
      mTarget(std::move(target)),
      mRotateWindow(std::move(rotateWindow)),
      mInitialRotation(std::move(initialRotation)),
      mNotice(std::move(notice)),
      mManaged(managed) {
    connect(mTitleBar->rotateButton(), &QPushButton::clicked, this,
            &LeanRotateControl::rotate);
    mTurnLimit.setSingleShot(true);
    connect(&mTurnLimit, &QTimer::timeout, this, [this] {
        // Android has the rotation, but the app in front decides whether its
        // picture follows.
        rotationOver(leanText("The picture did not turn, the app may have only "
                              "one orientation",
                              "画面没有转，当前应用可能只有一个方向"));
    });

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
                false, leanText("no adb server to use", "没有可用的 adb 服务"));
        return;
    }
    mTitleBar->setRotateAvailable(
            false, leanText("Android is starting", "等安卓开机完成"));
}

LeanRotateControl::~LeanRotateControl() {
    // The title bar can already be deleting its buttons.
    disconnect(&mSave, nullptr, this, nullptr);
    waitForSave();
}

void LeanRotateControl::waitForSave() {
    // The CLI waits up to 10 s for config.ini's lock and retries replacing
    // the file for up to 3 s. Allow it to exit before Qt destroys QProcess.
    // Finishing one may start the next.
    while (mSave.state() != QProcess::NotRunning) {
        if (!mSave.waitForFinished(15000) ||
            mSave.exitStatus() != QProcess::NormalExit || mSave.exitCode() != 0) {
            dwarning("Rotate button: saving the instance orientation failed at shutdown");
            return;
        }
    }
}

void LeanRotateControl::checkAvailable(bool attached) {
    if (!mAdbUsable) {
        return;
    }
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || adb->adbPath().empty()) {
        mAdbUsable = false;
        mTitleBar->setRotateAvailable(
                false, leanText("adb was not found", "没找到 adb"));
        return;
    }
    if (attached) {
        bootSyncDone(true);
    } else {
        startBootSync();
    }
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
    const int rotation = tb::guestUserRotation(mInitialRotation());
    auto args = tb::bootUserRotationArgs(rotation);
    if (mManaged) {
        // adbd can come up after boot_completed but before the manager
        // restores the launch preference. Don't act on the previous boot's
        // lock then, or overwrite a more recent choice on late attach.
        // Wait for the user lock, never the foreground app's orientation.
        // Bound the wait in case the manager's setup failed.
        args.back() = "if [ x$(getprop sys.boot_completed) != x1 ]; then " +
                      args.back() + "; fi; "
                      "i=0; until [ \"$(wm user-rotation)\" = 'lock " +
                      std::to_string(rotation) +
                      "' ]; do i=$((i+1)); [ $i -lt 15 ] || break; sleep 0.2; done";
    }
    auto command = adb->runAdbCommand(
            tb::withAdbServerPort(mAdbServerPort, std::move(args)),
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
        // Start watching display 0. The foreground app may already have
        // requested another orientation.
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

bool LeanRotateControl::targetPortrait() const {
    return EmulatorSkin::getInstance()->isPortrait() != bool(mTarget() & 1);
}

void LeanRotateControl::rotate() {
    if (!mReady || mRequested || !mTarget || !mRotateWindow) {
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
    mRequested = to;
    mTitleBar->setRotating(true);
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
    if (mRequested != to) return;
    if (!success) {
        dwarning("Rotate button: the guest did not take the display rotation; "
                 "the window stays as it is");
        rotationOver(leanText("Could not set the screen orientation",
                              "设置屏幕方向失败"));
        return;
    }
    mRotateWindow(to);
    if (mDisplayed == to) {
        rotationOver({});
    } else {
        mTurnLimit.start(kTurnLimitMs);
    }
    // Older launchers support rotation for this boot only.
    if (!qEnvironmentVariableIsEmpty("MODAVD_CLI")) {
        save({portrait, tb::guestUserRotation(to)});
    }
}

void LeanRotateControl::displayTurned(int skinRotation) {
    mDisplayed = skinRotation;
    if (mTurnLimit.isActive() && mRequested == mDisplayed) {
        rotationOver({});
    }
}

void LeanRotateControl::rotationOver(const QString& problem) {
    mTurnLimit.stop();
    mRequested.reset();
    mTitleBar->setRotating(false);
    if (!problem.isEmpty() && mNotice) {
        mNotice(problem);
    }
}

// In the background: the next click need not wait for it.
void LeanRotateControl::save(const Orientation& orientation) {
    if (mSave.state() != QProcess::NotRunning) {
        mUnsaved = orientation;
        return;
    }
    const QString cli = qEnvironmentVariable("MODAVD_CLI");
    const QString root = qEnvironmentVariable("MODAVD_ROOT");
    const QString index = qEnvironmentVariable("MODAVD_INSTANCE_INDEX");
    if (!QDir::isAbsolutePath(cli) || !QDir::isAbsolutePath(root) ||
        index.isEmpty()) {
        saveFinished(false);
        return;
    }
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("MODAVD_USER_ROTATION"),
               QString::number(orientation.userRotation));
    mSave.setProcessEnvironment(env);
    mSave.start(cli, {QStringLiteral("__save-user-orientation"), root, index,
                      orientation.portrait ? QStringLiteral("portrait")
                                           : QStringLiteral("landscape")});
}

void LeanRotateControl::saveFinished(bool success) {
    if (const auto next = std::exchange(mUnsaved, std::nullopt)) {
        save(*next);
        return;
    }
    if (!success) {
        dwarning("Rotate button: could not save the instance orientation");
        if (mNotice) {
            mNotice(leanText("Could not save the screen orientation",
                             "实例方向保存失败"));
        }
    }
}
