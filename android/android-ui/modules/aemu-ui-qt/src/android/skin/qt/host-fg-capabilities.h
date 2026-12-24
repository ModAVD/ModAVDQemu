// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <string>
namespace modavd {
struct HostFgCapabilities {
    bool available=false;
    unsigned maxMultiplier=0;
    std::string adapterLuid,adapterName;
    bool dynamicSupported=false;
};
// XeSS SDK 3.x supports up to three generated frames, not four.
// Convert SDK interpolation count to total output multiplier without overflow.
constexpr unsigned xessMaxMultiplier(unsigned interpolations) noexcept {
    return interpolations ? (interpolations > 3 ? 3 : interpolations) + 1 : 0;
}
constexpr bool xessMultiplierSupported(unsigned requested,unsigned maxMultiplier) noexcept {
    return requested >= 2 && requested <= maxMultiplier && requested <= 4;
}
static_assert(xessMaxMultiplier(0)==0 && xessMaxMultiplier(1)==2 &&
              xessMaxMultiplier(2)==3 && xessMaxMultiplier(3)==4 &&
              xessMaxMultiplier(~0u)==4);
static_assert(!xessMultiplierSupported(1,4) && xessMultiplierSupported(2,2) &&
              !xessMultiplierSupported(3,2) && xessMultiplierSupported(3,4) &&
              xessMultiplierSupported(4,4) && !xessMultiplierSupported(5,4));
}
