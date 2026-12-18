// Copyright 2026 ModAVD contributors.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <optional>
#include <string_view>

namespace guest_present_fps_wire {

inline constexpr int kUnknownRate = -1;
inline constexpr std::string_view kMetadata = "x-modavd-guest-present-fps";
inline constexpr std::string_view kVersion = "1";
inline constexpr std::string_view kPrefix = "modavd.guest-present-fps.v1:";

// Normal screenshot frames always retain their original decoding. Control
// records never have an ImageFormat and must carry the exact negotiated magic.
inline std::optional<int> decode(bool hasImageFormat, std::string_view record) {
    if (hasImageFormat || record.substr(0, kPrefix.size()) != kPrefix) return {};
    record.remove_prefix(kPrefix.size());
    if (record.empty() || record.size() > 4) return {};
    int measured = 0;
    for (char c : record) {
        if (c < '0' || c > '9') return {};
        measured = measured * 10 + (c - '0');
    }
    return measured;
}

}  // namespace guest_present_fps_wire
