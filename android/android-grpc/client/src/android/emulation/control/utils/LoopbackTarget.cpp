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

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <cstdlib>
#include <cstring>
#include <vector>
#endif

namespace android {
namespace emulation {
namespace control {

#ifdef _WIN32
namespace {

// Reads the listening TCP sockets of one address family into |buffer|.
bool readListeners(ULONG family, std::vector<char>* buffer) {
    DWORD size = 0;
    DWORD result = ERROR_INSUFFICIENT_BUFFER;
    // The first call tells the size, and the table can grow between two calls.
    for (int i = 0; i < 5 && result == ERROR_INSUFFICIENT_BUFFER; ++i) {
        buffer->resize(size);
        result = GetExtendedTcpTable(size ? buffer->data() : nullptr, &size,
                                     FALSE, family,
                                     TCP_TABLE_OWNER_PID_LISTENER, 0);
    }
    return result == NO_ERROR && !buffer->empty();
}

bool listensOnlyOnIpv4(int port) {
    std::vector<char> buffer;
    if (!readListeners(AF_INET6, &buffer)) {
        return false;
    }
    const auto* v6 =
            reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(buffer.data());
    for (DWORD i = 0; i < v6->dwNumEntries; ++i) {
        const auto& row = v6->table[i];
        IN6_ADDR address;
        memcpy(&address, row.ucLocalAddr, sizeof(address));
        if (ntohs(static_cast<u_short>(row.dwLocalPort)) == port &&
            (IN6_IS_ADDR_LOOPBACK(&address) ||
             IN6_IS_ADDR_UNSPECIFIED(&address))) {
            return false;
        }
    }

    if (!readListeners(AF_INET, &buffer)) {
        return false;
    }
    const auto* v4 =
            reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buffer.data());
    for (DWORD i = 0; i < v4->dwNumEntries; ++i) {
        const auto& row = v4->table[i];
        if (ntohs(static_cast<u_short>(row.dwLocalPort)) == port &&
            (row.dwLocalAddr == htonl(INADDR_LOOPBACK) ||
             row.dwLocalAddr == htonl(INADDR_ANY))) {
            return true;
        }
    }
    return false;
}

}  // namespace
#endif

std::string loopbackTarget(const std::string& port) {
#ifdef _WIN32
    if (listensOnlyOnIpv4(atoi(port.c_str()))) {
        return "127.0.0.1:" + port;
    }
#endif
    return "localhost:" + port;
}

}  // namespace control
}  // namespace emulation
}  // namespace android
