// Copyright 2026 jinghero
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#pragma once

#include <intrin.h>

#include <cstdint>
#include <cstring>
#include <string_view>

namespace fishtank {

// x-modavd-rgb-slots-v1 (Windows, one named mapping per stream). Two aligned
// int64s precede two tightly packed RGB888 slots. Image.image carries the
// positive ticket for this write; its low bit selects the slot. Unlike
// Image.seq, the ticket also changes when the same frame is turned again.
class RgbSlots {
public:
    static constexpr size_t kHeader = 2 * sizeof(int64_t);
    static constexpr size_t kMaxCapacity = 8192ULL * 8192 * 3;

    RgbSlots(void* mapping, size_t capacity)
        : mTags(static_cast<int64_t*>(mapping)), mCapacity(capacity) {}

    static int64_t ticketOf(std::string_view image) {
        int64_t ticket = 0;
        if (image.size() == sizeof(ticket)) std::memcpy(&ticket, image.data(), sizeof(ticket));
        return ticket;
    }

    // Claim on the painting thread, not when a notification is queued.
    // Convert directly from this slot while the producer uses the other.
    template <class Consume>
    bool read(int width, int height, int64_t ticket, Consume consume) const {
        if (ticket <= 0 || width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
            size_t(width) * height * 3 > mCapacity) return false;
        const int index = ticket & 1;
        auto* tag = mTags + index;
        const char* data = reinterpret_cast<const char*>(mTags + 2) + index * mCapacity;
        // The producer never writes a slot while its tag is -1.
        if (_InterlockedCompareExchange64(tag, -1, ticket) != ticket) return false;
        struct Release {
            int64_t* tag;
            ~Release() { _InterlockedExchange64(tag, 0); }
        } release{tag};
        consume(data);
        return true;
    }

private:
    int64_t* mTags;
    size_t mCapacity;
};

}  // namespace fishtank
