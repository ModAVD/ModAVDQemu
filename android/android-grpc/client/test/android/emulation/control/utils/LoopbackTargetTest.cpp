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
#include "android/emulation/control/utils/LoopbackTarget.h"

#include <gtest/gtest.h>

#include <string>

#include "aemu/base/sockets/ScopedSocket.h"
#include "aemu/base/sockets/SocketUtils.h"

using android::base::ScopedSocket;
using android::base::socketGetPort;
using android::base::socketTcp4LoopbackServer;
using android::base::socketTcp6LoopbackServer;
using android::emulation::control::loopbackTarget;

#ifdef _WIN32
constexpr char kIpv4Host[] = "127.0.0.1:";
#else
constexpr char kIpv4Host[] = "localhost:";
#endif

TEST(LoopbackTarget, namesTheIpv4AddressWhenOnlyThatListens) {
    ScopedSocket v4(socketTcp4LoopbackServer(0));
    ASSERT_TRUE(v4.valid());
    const std::string port = std::to_string(socketGetPort(v4.get()));
    EXPECT_EQ(kIpv4Host + port, loopbackTarget(port));
}

TEST(LoopbackTarget, keepsLocalhostWhenIpv6ListensToo) {
    ScopedSocket v4(socketTcp4LoopbackServer(0));
    ASSERT_TRUE(v4.valid());
    const int number = socketGetPort(v4.get());
    ScopedSocket v6(socketTcp6LoopbackServer(number));
    if (!v6.valid()) {
        GTEST_SKIP() << "no IPv6 loopback address, or its port is taken";
    }
    // localhost reaches ::1 first today; that server stays the one it meets.
    const std::string port = std::to_string(number);
    EXPECT_EQ("localhost:" + port, loopbackTarget(port));
}

TEST(LoopbackTarget, keepsLocalhostWhenNobodyListens) {
    std::string port;
    {
        ScopedSocket v4(socketTcp4LoopbackServer(0));
        ASSERT_TRUE(v4.valid());
        port = std::to_string(socketGetPort(v4.get()));
    }
    EXPECT_EQ("localhost:" + port, loopbackTarget(port));
}

TEST(LoopbackTarget, keepsWhatIsNotAPort) {
    EXPECT_EQ("localhost:", loopbackTarget(""));
    EXPECT_EQ("localhost:none", loopbackTarget("none"));
}
