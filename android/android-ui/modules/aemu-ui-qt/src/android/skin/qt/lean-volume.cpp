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
    connect(mTitleBar->volumeButton(), &QPushButton::clicked, this,
            &LeanVolumeControl::showPanel);

    if (mAdbServerPort.empty()) {
        mTitleBar->setVolumeAvailable(
                false, QString::fromUtf8("音量：没有可用的 adb 服务，调不了"));
    }
}

void LeanVolumeControl::checkAvailable() {
    if (!mTitleBar->volumeAvailable()) {
        return;
    }
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || adb->adbPath().empty()) {
        mTitleBar->setVolumeAvailable(
                false, QString::fromUtf8("音量：没找到 adb，调不了"));
    }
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
