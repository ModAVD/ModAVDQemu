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
#include "android/guest-control-request.h"

#ifdef _WIN32
// clang-format off
#include <winsock2.h>
#include <afunix.h>
// clang-format on

#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#endif

namespace android {

#ifdef _WIN32

namespace {

bool talk(SOCKET s, const std::string& verb, int timeoutMs) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    std::random_device random;
    char id[17];
    snprintf(id, sizeof(id), "%08x%08x", random(), random());
    // The line break in front ends what a client that went away may have left
    // half written.
    const std::string request = "\n" + verb + " " + id + "\n";
    if (send(s, request.data(), static_cast<int>(request.size()), 0) !=
        static_cast<int>(request.size())) {
        return false;
    }
    const std::string accepted = std::string("OK ") + id;
    const std::string refused = std::string("ERR ") + id;
    std::string pending;
    while (true) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  deadline - Clock::now())
                                  .count();
        if (left <= 0) {
            return false;
        }
        const DWORD limit = static_cast<DWORD>(left);
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&limit), sizeof(limit));
        char buffer[256];
        const int received = recv(s, buffer, sizeof(buffer), 0);
        if (received <= 0) {
            return false;
        }
        pending.append(buffer, received);
        // Other lines are answers to someone else.
        for (size_t end; (end = pending.find('\n')) != std::string::npos;) {
            const std::string line = pending.substr(0, end);
            pending.erase(0, end + 1);
            if (line.compare(0, accepted.size(), accepted) == 0) {
                return true;
            }
            if (line.compare(0, refused.size(), refused) == 0) {
                return false;
            }
        }
        if (pending.size() > 1024) {
            pending.clear();
        }
    }
}

}  // namespace

bool requestFromGuest(const std::string& socketPath,
                      const std::string& verb,
                      int timeoutMs) {
    sockaddr_un address = {};
    address.sun_family = AF_UNIX;
    if (socketPath.empty() || socketPath.size() >= sizeof(address.sun_path)) {
        return false;
    }
    memcpy(address.sun_path, socketPath.data(), socketPath.size());
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        return false;
    }
    bool done = false;
    const SOCKET s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s != INVALID_SOCKET) {
        done = connect(s, reinterpret_cast<const sockaddr*>(&address),
                       sizeof(address)) == 0 &&
               talk(s, verb, timeoutMs);
        closesocket(s);
    }
    WSACleanup();
    return done;
}

#else

bool requestFromGuest(const std::string&, const std::string&, int) {
    return false;
}

#endif

}  // namespace android
