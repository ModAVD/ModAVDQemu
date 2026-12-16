// Copyright 2026 qiyinxi
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <string>

#include "android/skin/qt/host-ime-transport.h"

namespace android::fishtank {

struct PeerVerificationResult {
    bool ok = false;
    std::string reason;
};

// 校验客体探针输出，确认抽象套接字 @modavd_ime 的所有已连接与监听套接字均由
// org.modavd.ime 持有。
PeerVerificationResult verifyModavdImePeerOutput(const std::string& output);

// 两个串号分别来自 -fishtank 和发现文件 port.serial，均为十进制控制台端口。
// 缺失、冲突或没有显式专用 adb 端口时返回空，不探测其他设备。
std::unique_ptr<HostImeTransport> createImeAgent(
        const std::string& requestedSerial,
        const std::string& discoveredSerial,
        const std::string& adbServerPort);

}  // namespace android::fishtank
