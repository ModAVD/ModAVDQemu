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
#include "android/skin/qt/lean-volume.h"

#include <QPushButton>
#include <QString>

#include <string>
#include <utility>

#include "android/emulation/control/adb/AdbInterface.h"
#include "android/lean-title-bar-logic.h"
#include "android/skin/qt/lean-title-bar.h"
#ifdef _WIN32
#include "android/skin/qt/next-title-bar.h"
#include "android/skin/qt/next-volume.h"
#endif

namespace tb = android::lean_title_bar;
using android::emulation::AdbInterface;
using android::emulation::OptionalAdbCommandResult;

namespace {

constexpr int kAdbTimeoutMs = 5000;

}  // namespace

LeanVolumeControl::LeanVolumeControl(LeanTitleBar* titleBar,
                                     AdbGetter adb,
                                     std::string adbServerPort)
    : QObject(titleBar),
      mTitleBar(titleBar),
      mAdb(std::move(adb)),
      mAdbServerPort(tb::resolveAdbServerPort(
              adbServerPort.empty() ? nullptr : adbServerPort.c_str(),
              nullptr)) {
    if (mAdbServerPort.empty()) {
        mTitleBar->setVolumeAvailable(
                false, leanText("no adb server to use", "没有可用的 adb 服务"));
    }
}

void LeanVolumeControl::checkAvailable(std::optional<int> nextSerialPort) {
    if (!mTitleBar->volumeAvailable()) {
        return;
    }
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || adb->adbPath().empty()) {
        mTitleBar->setVolumeAvailable(
                false, leanText("adb was not found", "没找到 adb"));
        return;
    }
#ifdef _WIN32
    if (nextSerialPort) {
        const std::string serial = "emulator-" + std::to_string(*nextSerialPort);
        if (*nextSerialPort > 0 && *nextSerialPort <= 65535 && adb->serialString().empty()) {
            adb->setSerialNumberPort(*nextSerialPort);
        }
        if (*nextSerialPort <= 0 || *nextSerialPort > 65535 ||
            adb->serialString() != serial) {
            mTitleBar->setVolumeAvailable(
                    false, leanText("the instance is not known", "无法确认当前实例"));
            return;
        }
        if (auto* next = qobject_cast<NextTitleBar*>(mTitleBar)) {
            next->setMediaVolume(new MediaVolume(
                    QString::fromStdString(adb->adbPath()),
                    QString::fromStdString(mAdbServerPort),
                    QString::fromStdString(serial), [this] { showPanel(); },
                    next));
            return;
        }
    }
#endif
    connect(mTitleBar->volumeButton(), &QPushButton::clicked, this,
            &LeanVolumeControl::showPanel);
}

void LeanVolumeControl::showPanel() {
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || mAdbServerPort.empty()) {
        return;
    }
    // The panel is the answer; the command's own result says nothing more.
    adb->runAdbCommand(
            tb::withAdbServerPort(mAdbServerPort, tb::showVolumePanelArgs()),
            [](const OptionalAdbCommandResult&) {}, kAdbTimeoutMs, false);
}
