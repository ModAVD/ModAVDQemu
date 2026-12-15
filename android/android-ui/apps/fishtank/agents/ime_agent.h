// Copyright 2026 qiyinxi
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <string>

#include "android/skin/qt/host-ime-transport.h"

namespace android::fishtank {

// 两个串号分别来自 -fishtank 和发现文件 port.serial，均为十进制控制台端口。
// 缺失、冲突或没有显式专用 adb 端口时返回空，不探测其他设备。
std::unique_ptr<HostImeTransport> createImeAgent(
        const std::string& requestedSerial,
        const std::string& discoveredSerial,
        const std::string& adbServerPort);

}  // namespace android::fishtank
