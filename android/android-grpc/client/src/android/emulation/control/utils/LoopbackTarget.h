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
#pragma once

#include <string>

namespace android {
namespace emulation {
namespace control {

// The gRPC target for a server on |port| of this machine: "localhost:<port>",
// or "127.0.0.1:<port>" on Windows when that is where localhost would end up
// anyway, because something listens on the IPv4 loopback address and nothing
// on ::1.
//
// gRPC tries ::1 first and starts with 127.0.0.1 only 250 ms later, or when
// ::1 has failed. Windows does not report a closed loopback port at once, it
// keeps trying for longer than that. Elsewhere the refusal is immediate.
std::string loopbackTarget(const std::string& port);

}  // namespace control
}  // namespace emulation
}  // namespace android
